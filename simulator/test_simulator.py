import argparse
import asyncio
import struct
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

from aiohttp import WSServerHandshakeError
from aiohttp.test_utils import TestClient, TestServer

import images
import server
from fixtures import packet


def image():
    data = bytearray(b"\xff" * 0x120000)
    data[0] = 0xe9
    struct.pack_into("<H", data, 12, 9)
    data[0x100000] = 0xe9
    for index, (name, kind, subtype, offset, size) in enumerate((
        ("nvs", 1, 2, 0x9000, 0x20000),
        ("app0", 0, 0x10, 0x100000, 0x640000),
        ("spiffs", 1, 0x82, 0xd80000, 0x25e000),
    )):
        struct.pack_into("<HBBII16sI", data, 0x8000 + 32 * index, 0x50aa, kind, subtype,
                         offset, size, name.encode(), 0)
    return bytes(data)


class ImageTests(unittest.TestCase):
    def test_knob_raw_image_passes_through_and_rejects_app_only(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "knob.bin"
            expected = image()
            path.write_bytes(expected)
            self.assertEqual(images.load_knob_firmware(path), expected)
            app = bytearray(expected[0x100000:])
            struct.pack_into("<H", app, 12, 9)
            path.write_bytes(app)
            with self.assertRaisesRegex(ValueError, "nvs and app0"):
                images.load_knob_firmware(path)

    def test_knob_bundle_passes_through_only_the_stock_s3_image(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "stock.zip"
            member = "Waveshare/WX-ESP32S3-KNOB_V1.2.bin"
            expected = image()
            with zipfile.ZipFile(path, "w") as archive:
                archive.writestr("Waveshare/ESP32-KNOB_ESP32_0.bin", b"secondary chip")
                archive.writestr(member, expected)
            self.assertEqual(images.load_knob_stock(path), expected)
            self.assertEqual(list(Path(directory).iterdir()), [path])
            with zipfile.ZipFile(path, "w") as archive:
                archive.writestr("Waveshare/ESP32-KNOB_ESP32_0.bin", expected)
            with self.assertRaisesRegex(ValueError, "WX-ESP32S3"):
                images.load_knob_stock(path)

    def test_seed_only_changes_data_not_application_or_input(self):
        original = image()
        prepared, _ = images.prepare_flash(original)
        self.assertEqual(prepared[:0x9000], original[:0x9000])
        self.assertEqual(prepared[0x100000:len(original)], original[0x100000:])
        self.assertEqual(len(prepared), images.FLASH_SIZE)
        self.assertIn(b"n2kgw", prepared[0x9000:0x29000])
        self.assertEqual(original, image())

    def test_update_preserves_settings_and_files_but_reset_is_explicit(self):
        original = image()
        saved, _ = images.prepare_flash(original)
        saved = bytearray(saved)
        saved[0x29000 - 1] = 17
        saved[0xd80000] = 42
        changed = bytearray(original)
        changed[0x100001] = 42
        updated, _ = images.prepare_flash(changed, saved)
        self.assertEqual(updated[0x100001], 42)
        self.assertEqual(updated[0x29000 - 1], 17)
        self.assertEqual(updated[0xd80000], 42)
        reset, _ = images.prepare_flash(original, saved, reset=True)
        self.assertNotEqual(reset[0x29000 - 1], 17)

    def test_rejects_ota_oversize_and_changed_layout(self):
        with self.assertRaises(ValueError):
            images.prepare_flash(b"\xe9" + bytes(500))
        with self.assertRaises(ValueError):
            images.prepare_flash(bytes(images.FLASH_SIZE + 1))
        saved, _ = images.prepare_flash(image())
        changed = bytearray(image())
        struct.pack_into("<I", changed, 0x8000 + 8, 0x21000)
        with self.assertRaisesRegex(ValueError, "layout changed"):
            images.prepare_flash(changed, saved)

    def test_rejects_wrong_chip_and_unusable_nvs(self):
        wrong_chip = bytearray(image())
        struct.pack_into("<H", wrong_chip, 12, 0)
        with self.assertRaisesRegex(ValueError, "ESP32-S3"):
            images.prepare_flash(wrong_chip)
        invalid_nvs = bytearray(image())
        struct.pack_into("<I", invalid_nvs, 0x8000 + 8, 0x1101)
        with self.assertRaisesRegex(ValueError, "NVS"):
            images.prepare_flash(invalid_nvs)

    def test_sd_image_has_valid_fat_volume(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "sd.img"
            images.create_sd(path)
            data = path.read_bytes()
            self.assertEqual(data[510:512], b"\x55\xaa")
            self.assertEqual(data[54:62], b"FAT16   ")


class NetworkTests(unittest.IsolatedAsyncioTestCase):
    async def test_knob_serves_supplied_card_without_modifying_it(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "sd.img"
            card = b"\x7a" * (512 * 1024)
            path.write_bytes(card)
            app = server.make_knob_app(image(), 18747, path)
            async with TestClient(TestServer(app)) as client:
                headers = {"Host": "127.0.0.1:18747"}
                response = await client.get("/state/sd.img", headers=headers)
                self.assertEqual(await response.read(), card)
                self.assertEqual(response.headers["Cross-Origin-Resource-Policy"], "same-origin")
            self.assertEqual(path.read_bytes(), card)
            path.write_bytes(card + b"\x00")
            with self.assertRaisesRegex(ValueError, "whole 512-byte sectors"):
                server.make_knob_app(image(), 18747, path)

    async def test_websocket_reserves_bridge_during_handshake(self):
        bridge = server.Bridge(argparse.Namespace(port=18745))
        app = server.web.Application()
        app.router.add_get("/bridge", bridge.websocket)
        prepare = server.web.WebSocketResponse.prepare
        entered = asyncio.Event()
        release = asyncio.Event()

        async def delayed_prepare(ws, request):
            if not entered.is_set():
                entered.set()
                await release.wait()
            return await prepare(ws, request)

        async with TestClient(TestServer(app)) as client:
            with patch.object(server.web.WebSocketResponse, "prepare", delayed_prepare):
                owner = asyncio.ensure_future(client.ws_connect(
                    "/bridge", headers={"Origin": "http://127.0.0.1:18745"}))
                second = None
                try:
                    await asyncio.wait_for(entered.wait(), 2)
                    with self.assertRaises(ConnectionError):
                        await bridge.send({"type": "probe"})
                    with self.assertRaises(WSServerHandshakeError) as error:
                        second = await client.ws_connect(
                            "/bridge", headers={"Origin": "http://127.0.0.1:18745"})
                    self.assertEqual(error.exception.status, 409)
                finally:
                    release.set()
                    if second:
                        await second.close()
                    first = await asyncio.wait_for(owner, 2)
                    try:
                        if second is None:
                            await bridge.send({"type": "probe"})
                            self.assertEqual(await asyncio.wait_for(first.receive_json(), 2), {"type": "probe"})
                    finally:
                        await first.close()

    async def test_failed_websocket_handshake_releases_reservation(self):
        bridge = server.Bridge(argparse.Namespace(port=18745))
        app = server.web.Application()
        app.router.add_get("/bridge", bridge.websocket)

        async def fail_prepare(ws, request):
            raise RuntimeError("handshake failed")

        task = bridge.spawn(asyncio.Event().wait())
        try:
            with patch.object(server, "require_origin"), \
                    patch.object(server.web.WebSocketResponse, "prepare", fail_prepare):
                with self.assertRaisesRegex(RuntimeError, "handshake failed"):
                    await bridge.websocket(None)
            self.assertFalse(task.done())
            async with TestClient(TestServer(app)) as client:
                async with client.ws_connect("/bridge", headers={"Origin": "http://127.0.0.1:18745"}):
                    self.assertIsNotNone(bridge.ws)
        finally:
            task.cancel()
            await asyncio.gather(task, return_exceptions=True)

    async def test_configured_hostname_ipv4_and_port_work_without_opening_other_endpoints(self):
        payload = packet("nmea0183")

        async def gateway(reader, writer):
            writer.write(payload)
            await writer.drain()
            writer.close()

        endpoint = await asyncio.start_server(gateway, "127.0.0.1", 0)
        port = endpoint.sockets[0].getsockname()[1]
        bridge = server.Bridge(argparse.Namespace(gateway_host="localhost", gateway_port=port))
        messages = []
        async def send(message):
            messages.append(message)
            if message["type"] == "close":
                bridge.guest_done[message["id"]].set()
        bridge.send = send
        try:
            await bridge.connect({"id": 1, "ip": "127.0.0.1", "port": port})
            self.assertTrue(messages[0]["ok"])
            self.assertEqual(bytes(messages[1]["data"]), payload)
            self.assertTrue(await bridge.allowed_target("192.168.4.1", port))
            self.assertFalse(await bridge.allowed_target("203.0.113.1", port))
            self.assertFalse(await bridge.allowed_target("127.0.0.1", 80))
        finally:
            endpoint.close()
            await endpoint.wait_closed()

    async def test_dns_bridge_answers_only_the_configured_hostname(self):
        bridge = server.Bridge(argparse.Namespace(
            port=18745, gateway_host="remote.example.test", gateway_port=12345))
        app = server.web.Application()
        app.router.add_get("/bridge", bridge.websocket)
        name = b"\x06remote\x07example\x04test\0"
        question = struct.pack("!6H", 123, 0x0100, 1, 0, 0, 0) + name + struct.pack("!HH", 1, 1)
        async with TestClient(TestServer(app)) as client:
            async with client.ws_connect("/bridge", headers={"Origin": "http://127.0.0.1:18745"}) as ws:
                await ws.send_json({"type": "dns", "port": 53910, "ip": "192.168.4.1", "data": list(question)})
                message = await asyncio.wait_for(ws.receive_json(), 2)
                self.assertEqual((message["type"], message["port"], message["ip"]),
                                 ("dns-result", 53910, "192.168.4.1"))
                answer = bytes(message["data"])
                self.assertEqual(struct.unpack_from("!6H", answer), (123, 0x8180, 1, 1, 0, 0))
                self.assertEqual(answer[12:len(question)], question[12:])
                self.assertEqual(answer[-4:], bytes([192, 168, 4, 1]))
        refused = server.dns_reply(question, "other.example.test")
        self.assertEqual(refused[3] & 15, 5)
        ipv6 = server.dns_reply(question[:-4] + struct.pack("!HH", 28, 1), "REMOTE.EXAMPLE.TEST.")
        self.assertEqual(struct.unpack_from("!6H", ipv6)[1:4], (0x8180, 1, 0))
        for malformed in (b"", question[:15], question[:12] + b"\xc0\x0c", question[:-1]):
            with self.assertRaises(ValueError):
                server.dns_reply(malformed, "remote.example.test")

    async def test_host_input_waits_for_credit_and_rejects_unbounded_nat_input(self):
        bridge = server.Bridge(argparse.Namespace())
        reader = asyncio.StreamReader()
        reader.feed_data(b"abcdefgh")
        reader.feed_eof()
        bridge.credits[1] = 4
        messages = []
        async def send(message):
            messages.append(message)
        bridge.send = send
        task = asyncio.create_task(bridge.copy_from_host(1, reader))
        await asyncio.sleep(.01)
        self.assertEqual(bytes(messages[0]["data"]), b"abcd")
        self.assertEqual(len(messages), 1)
        async with bridge.credit_changed:
            bridge.credits[1] = 4
            bridge.credit_changed.notify_all()
        with patch.object(server, "MAX_TCP_INPUT", 6):
            with self.assertRaisesRegex(ConnectionError, "safety limit"):
                await asyncio.wait_for(task, 2)

    async def test_firmware_http_forward_round_trip_and_half_close(self):
        bridge = server.Bridge(argparse.Namespace(port=18745))
        app = server.web.Application()
        app.router.add_get("/bridge", bridge.websocket)
        endpoint = await asyncio.start_server(bridge.guest_connection, "127.0.0.1", 0)
        try:
            async with TestClient(TestServer(app)) as client:
                async with client.ws_connect("/bridge", headers={"Origin": "http://127.0.0.1:18745"}) as ws:
                    reader, writer = await asyncio.open_connection("127.0.0.1", endpoint.sockets[0].getsockname()[1])
                    accepted = await asyncio.wait_for(ws.receive_json(), 2)
                    flow = accepted["id"]
                    self.assertEqual(accepted["port"], 80)
                    self.assertIn(flow, bridge.flows)
                    writer.write(b"GET /n2k-stats HTTP/1.0\r\n\r\n")
                    await writer.drain()
                    request = await asyncio.wait_for(ws.receive_json(), 2)
                    self.assertEqual(bytes(request["data"]), b"GET /n2k-stats HTTP/1.0\r\n\r\n")
                    writer.write_eof()
                    fin = await asyncio.wait_for(ws.receive_json(), 2)
                    self.assertEqual(fin, {"type": "close", "id": flow, "abort": False})
                    self.assertIn(flow, bridge.flows)
                    reply = b"HTTP/1.0 200 OK\r\n\r\n1500"
                    await ws.send_json({"type": "data", "id": flow, "data": list(reply)})
                    await ws.send_json({"type": "close", "id": flow, "abort": False})
                    self.assertEqual(await asyncio.wait_for(reader.read(), 2), reply)
                    self.assertEqual(bridge.stats["fromFirmware"], len(reply))
                    writer.close()
                    await writer.wait_closed()
        finally:
            endpoint.close()
            await endpoint.wait_closed()

    async def test_gateway_host_half_close_preserves_firmware_response(self):
        response = asyncio.get_running_loop().create_future()

        async def gateway(reader, writer):
            try:
                writer.write(b"request")
                await writer.drain()
                writer.write_eof()
                response.set_result(await reader.read())
            finally:
                writer.close()

        endpoint = await asyncio.start_server(gateway, "127.0.0.1", 0)
        port = endpoint.sockets[0].getsockname()[1]
        bridge = server.Bridge(argparse.Namespace(port=18745, gateway_host="127.0.0.1", gateway_port=port))
        app = server.web.Application()
        app.router.add_get("/bridge", bridge.websocket)
        try:
            async with TestClient(TestServer(app)) as client:
                async with client.ws_connect("/bridge", headers={"Origin": "http://127.0.0.1:18745"}) as ws:
                    await ws.send_json({"type": "open", "id": 7, "ip": "192.168.4.1", "port": port})
                    self.assertTrue((await asyncio.wait_for(ws.receive_json(), 2))["ok"])
                    self.assertEqual(bytes((await asyncio.wait_for(ws.receive_json(), 2))["data"]), b"request")
                    self.assertEqual(await asyncio.wait_for(ws.receive_json(), 2),
                                     {"type": "close", "id": 7, "abort": False})
                    self.assertIn(7, bridge.flows)
                    await ws.send_json({"type": "data", "id": 7, "data": list(b"firmware-response")})
                    await ws.send_json({"type": "close", "id": 7, "abort": False})
                    self.assertEqual(await asyncio.wait_for(response, 2), b"firmware-response")
        finally:
            endpoint.close()
            await endpoint.wait_closed()

    async def test_gateway_guest_half_close_still_receives_host_response(self):
        async def gateway(reader, writer):
            try:
                request = await reader.read()
                writer.write(b"reply:" + request)
                await writer.drain()
                writer.write_eof()
            finally:
                writer.close()

        endpoint = await asyncio.start_server(gateway, "127.0.0.1", 0)
        port = endpoint.sockets[0].getsockname()[1]
        bridge = server.Bridge(argparse.Namespace(port=18745, gateway_host="127.0.0.1", gateway_port=port))
        app = server.web.Application()
        app.router.add_get("/bridge", bridge.websocket)
        try:
            async with TestClient(TestServer(app)) as client:
                async with client.ws_connect("/bridge", headers={"Origin": "http://127.0.0.1:18745"}) as ws:
                    await ws.send_json({"type": "open", "id": 7, "ip": "192.168.4.1", "port": port})
                    self.assertTrue((await asyncio.wait_for(ws.receive_json(), 2))["ok"])
                    await ws.send_json({"type": "data", "id": 7, "data": list(b"request")})
                    await ws.send_json({"type": "close", "id": 7, "abort": False})
                    self.assertEqual(bytes((await asyncio.wait_for(ws.receive_json(), 2))["data"]), b"reply:request")
                    self.assertEqual(await asyncio.wait_for(ws.receive_json(), 2),
                                     {"type": "close", "id": 7, "abort": False})
        finally:
            endpoint.close()
            await endpoint.wait_closed()

    async def test_gateway_abort_cancels_pending_connection_and_allows_id_reuse(self):
        async def gateway(reader, writer):
            try:
                await reader.read()
            finally:
                writer.close()

        endpoint = await asyncio.start_server(gateway, "127.0.0.1", 0)
        port = endpoint.sockets[0].getsockname()[1]
        try:
            for phase in ("dns", "socket"):
                with self.subTest(phase=phase):
                    bridge = server.Bridge(argparse.Namespace(
                        port=18745, gateway_host="127.0.0.1", gateway_port=port))
                    app = server.web.Application()
                    app.router.add_get("/bridge", bridge.websocket)
                    started = asyncio.Event()
                    cancelled = asyncio.Event()
                    attempts = 0
                    open_connection = asyncio.open_connection

                    async def pause_first_attempt():
                        nonlocal attempts
                        attempts += 1
                        if attempts == 1:
                            started.set()
                            try:
                                await asyncio.Event().wait()
                            finally:
                                cancelled.set()

                    async def allowed_target(ip, target_port):
                        if phase == "dns":
                            await pause_first_attempt()
                        return True

                    async def connect_socket(host, target_port):
                        if phase == "socket":
                            await pause_first_attempt()
                        return await open_connection(host, target_port)

                    async with TestClient(TestServer(app)) as client:
                        async with client.ws_connect(
                                "/bridge", headers={"Origin": "http://127.0.0.1:18745"}) as ws:
                            with patch.object(bridge, "allowed_target", allowed_target), \
                                    patch.object(server.asyncio, "open_connection", connect_socket):
                                request = {"type": "open", "id": 7, "ip": "192.168.4.1", "port": port}
                                await ws.send_json(request)
                                await asyncio.wait_for(started.wait(), 2)
                                await ws.send_json({"type": "close", "id": 7, "abort": True})
                                await asyncio.wait_for(cancelled.wait(), 2)
                                await ws.send_json(request)
                                opened = await asyncio.wait_for(ws.receive_json(), 2)
                                self.assertEqual(opened, {"type": "opened", "id": 7, "ok": True})
                                self.assertEqual(bridge.stats["tcpOpened"], 1)
                                await ws.send_json({"type": "close", "id": 7, "abort": True})
        finally:
            endpoint.close()
            await endpoint.wait_closed()

    async def test_gateway_abort_before_connection_task_starts(self):
        bridge = server.Bridge(argparse.Namespace(port=18745))
        started = asyncio.Event()

        async def allowed_target(ip, port):
            started.set()
            await asyncio.Event().wait()

        class BufferedWebSocket:
            closed = False

            def __init__(self):
                self.events = iter([
                    argparse.Namespace(type=server.WSMsgType.TEXT,
                                       data='{"type":"open","id":7,"ip":"192.168.4.1","port":10110}'),
                    argparse.Namespace(type=server.WSMsgType.TEXT,
                                       data='{"type":"close","id":7,"abort":true}'),
                ])
                self.started_after_abort = None

            async def prepare(self, request):
                pass

            def __aiter__(self):
                return self

            async def __anext__(self):
                event = next(self.events, None)
                if event is not None:
                    return event
                await asyncio.sleep(0)
                self.started_after_abort = started.is_set()
                raise StopAsyncIteration

        ws = BufferedWebSocket()
        with patch.object(server, "require_origin"), \
                patch.object(server.web, "WebSocketResponse", return_value=ws), \
                patch.object(bridge, "allowed_target", allowed_target):
            await bridge.websocket(None)
        self.assertFalse(ws.started_after_abort)
        self.assertFalse(bridge.connection_tasks)

    async def test_gateway_bridge_moves_real_tcp_bytes_and_rejects_other_targets(self):
        received = []

        async def gateway(reader, writer):
            writer.write(b"gateway-data")
            await writer.drain()
            received.append(await reader.read(20))
            writer.close()

        endpoint = await asyncio.start_server(gateway, "127.0.0.1", 0)
        port = endpoint.sockets[0].getsockname()[1]
        bridge = server.Bridge(argparse.Namespace(gateway_host="127.0.0.1", gateway_port=port))
        messages = asyncio.Queue()

        async def send(data):
            await messages.put(data)
            if data["type"] == "close":
                bridge.guest_done[data["id"]].set()
        bridge.send = send
        task = asyncio.create_task(bridge.connect({"id": 7, "ip": "192.168.4.1", "port": 10110}))
        opened = await asyncio.wait_for(messages.get(), 2)
        self.assertTrue(opened["ok"])
        message = await asyncio.wait_for(messages.get(), 2)
        self.assertEqual(bytes(message["data"]), b"gateway-data")
        bridge.flows[7].write(b"firmware-data")
        await bridge.flows[7].drain()
        await asyncio.wait_for(task, 2)
        self.assertEqual(received, [b"firmware-data"])
        await bridge.connect({"id": 8, "ip": "8.8.8.8", "port": 80})
        await messages.get()  # TCP FIN for the completed first flow.
        self.assertFalse((await messages.get())["ok"])
        endpoint.close()
        await endpoint.wait_closed()

    async def test_udp_preserves_boundaries_and_source_endpoint(self):
        bridge = server.Bridge(argparse.Namespace(guest_udp_port=10110))
        bridge.ws = argparse.Namespace(closed=False)
        messages = []

        async def send(data):
            messages.append(data)
        bridge.send = send
        receiver = server.UdpInput(bridge)
        receiver.datagram_received(b"one", ("192.168.1.2", 1234))
        receiver.datagram_received(b"two", ("192.168.1.3", 5678))
        with self.assertLogs("marine-simulator", level="WARNING"):
            receiver.datagram_received(bytes(1473), ("127.0.0.1", 1))
        receiver.pending = 32
        with self.assertLogs("marine-simulator", level="WARNING"):
            receiver.datagram_received(b"overflow", ("127.0.0.1", 1))
        await asyncio.gather(*tuple(bridge.tasks))
        self.assertEqual([bytes(m["data"]) for m in messages], [b"one", b"two"])
        self.assertEqual([(m["ip"], m["sourcePort"]) for m in messages],
                         [("192.168.1.2", 1234), ("192.168.1.3", 5678)])

    async def test_origin_guard_rejects_foreign_websocket(self):
        bridge = server.Bridge(argparse.Namespace(port=18745))
        app = server.web.Application()
        app.router.add_get("/bridge", bridge.websocket)
        async with TestClient(TestServer(app)) as client:
            response = await client.get("/bridge", headers={"Origin": "https://unrelated.example"})
            self.assertEqual(response.status, 403)


if __name__ == "__main__":
    unittest.main()
