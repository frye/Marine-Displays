"""Loopback-only management, firmware HTTP forwarding and NMEA socket bridge."""
import argparse
import asyncio
import ipaddress
import json
import logging
import socket
import struct
import tempfile
from pathlib import Path

from aiohttp import WSMsgType, web

from images import FLASH_SIZE, create_sd, load_knob_firmware, load_knob_stock, partitions, prepare_flash

ROOT = Path(__file__).resolve().parent
LOG = logging.getLogger("marine-simulator")
MAX_QUEUE = 256 * 1024
MAX_TCP_INPUT = 16 * 1024 * 1024
MAX_KNOB_SD_SIZE = 512 * 1024 * 1024
UI_PORT = web.AppKey("ui_port", int)


def dns_reply(query, allowed_host):
    if not 12 <= len(query) <= 512:
        raise ValueError("Invalid DNS query size")
    transaction, flags, questions, _, _, _ = struct.unpack_from("!6H", query)
    if flags & 0xF800 or questions != 1:
        raise ValueError("Expected one standard DNS question")
    labels = []
    end = 12
    while True:
        if end >= len(query):
            raise ValueError("Truncated DNS name")
        length = query[end]
        end += 1
        if length == 0:
            break
        if length > 63 or end + length > len(query):
            raise ValueError("Invalid DNS label")
        labels.append(query[end:end + length].decode("ascii"))
        end += length
    if end + 4 > len(query):
        raise ValueError("Truncated DNS question")
    kind, category = struct.unpack_from("!HH", query, end)
    end += 4
    name = ".".join(labels).casefold()
    refused = name != allowed_host.rstrip(".").casefold()
    code = 5 if refused else (0 if category == 1 and kind in (1, 28) else 4)
    address = not code and kind == 1
    reply = struct.pack("!6H", transaction, 0x8080 | (flags & 0x0100) | code,
                        1, int(address), 0, 0) + query[12:end]
    if address:
        # Resolve the selected host to the bridge, which opens the real endpoint.
        reply += b"\xc0\x0c" + struct.pack("!HHIH", 1, 1, 60, 4) + bytes([192, 168, 4, 1])
    return reply


class Bridge:
    def __init__(self, args):
        self.args = args
        self.ws = None
        self.ws_owner = None
        self.flows = {}
        self.connecting = set()
        self.connection_tasks = {}
        self.guest_done = {}
        self.credits = {}
        self.readers = {}
        self.credit_changed = asyncio.Condition()
        self.next_id = 1
        self.tasks = set()
        self.udp = None
        self.stats = {"tcpOpened": 0, "fromHost": 0, "fromFirmware": 0, "udpPackets": 0}

    async def send(self, message):
        if self.ws is None or self.ws.closed:
            raise ConnectionError("Simulator browser is not connected")
        async with asyncio.timeout(5):
            await self.ws.send_json(message)

    def spawn(self, coroutine):
        task = asyncio.create_task(coroutine)
        self.tasks.add(task)
        def finished(done):
            self.tasks.discard(done)
            if not done.cancelled() and (error := done.exception()) is not None:
                LOG.error("Network bridge task failed: %s", error, exc_info=error)
        task.add_done_callback(finished)
        return task

    async def guest_connection(self, reader, writer):
        if len(self.flows) + len(self.connecting) >= 16:
            LOG.warning("Firmware HTTP forward rejected: too many TCP flows")
            writer.close()
            return
        flow = 0x80000000 + self.next_id
        self.next_id += 1
        task = asyncio.current_task()
        self.tasks.add(task)
        try:
            self.flows[flow] = writer
            self.guest_done[flow] = asyncio.Event()
            self.credits[flow] = MAX_QUEUE
            await self.send({"type": "accept", "id": flow, "port": 80})
            await self.copy_from_host(flow, reader)
            await self.guest_done[flow].wait()
        except (ConnectionError, TimeoutError, OSError) as error:
            LOG.warning("Firmware HTTP forward: %s", error)
            if self.ws and not self.ws.closed:
                await self.send({"type": "close", "id": flow, "abort": True})
                await self.send({"type": "error", "message": f"Firmware HTTP forward: {error}"})
        finally:
            self.flows.pop(flow, None)
            self.guest_done.pop(flow, None)
            self.credits.pop(flow, None)
            self.readers.pop(flow, None)
            self.tasks.discard(task)
            writer.close()

    async def copy_from_host(self, flow, reader):
        self.readers[flow] = asyncio.current_task()
        received = 0
        while True:
            async with self.credit_changed:
                await self.credit_changed.wait_for(lambda: self.credits.get(flow, 0) > 0)
                count = min(16384, self.credits[flow])
            data = await reader.read(count)
            if not data:
                break
            received += len(data)
            if received > MAX_TCP_INPUT:
                raise ConnectionError("TCP flow reached the 16 MiB input safety limit; reconnect required")
            self.credits[flow] -= len(data)
            self.stats["fromHost"] += len(data)
            await self.send({"type": "data", "id": flow, "data": list(data)})
        await self.send({"type": "close", "id": flow, "abort": False})

    async def allowed_target(self, ip, port):
        if ip == "192.168.4.1" and port in (10110, self.args.gateway_port):
            return True
        if port != self.args.gateway_port:
            return False
        ipaddress.IPv4Address(ip)
        if ip == self.args.gateway_host:
            return True
        async with asyncio.timeout(5):
            addresses = await asyncio.get_running_loop().getaddrinfo(
                self.args.gateway_host, self.args.gateway_port, family=socket.AF_INET,
                type=socket.SOCK_STREAM)
        return any(ip == address[4][0] for address in addresses)

    async def connect(self, message):
        flow = message["id"]
        if len(self.flows) + len(self.connecting) >= 16:
            await self.send({"type": "opened", "id": flow, "ok": False})
            await self.send({"type": "error", "message": "Too many open TCP flows"})
            return
        writer = None
        opened = False
        self.connecting.add(flow)
        try:
            if not await self.allowed_target(message.get("ip"), message.get("port")):
                await self.send({"type": "opened", "id": flow, "ok": False})
                await self.send({"type": "error", "message": "Only the configured NMEA endpoint is allowed"})
                return
            async with asyncio.timeout(5):
                reader, writer = await asyncio.open_connection(self.args.gateway_host, self.args.gateway_port)
            self.flows[flow] = writer
            self.connecting.discard(flow)
            self.guest_done[flow] = asyncio.Event()
            self.credits[flow] = MAX_QUEUE
            self.stats["tcpOpened"] += 1
            await self.send({"type": "opened", "id": flow, "ok": True})
            opened = True
            await self.copy_from_host(flow, reader)
            await self.guest_done[flow].wait()
        except (OSError, TimeoutError, ConnectionError) as error:
            LOG.warning("Gateway: %s", error)
            if self.ws and not self.ws.closed:
                await self.send({"type": "close" if opened else "opened", "id": flow,
                                 "abort": True, "ok": False})
                await self.send({"type": "error", "message": f"Gateway: {error}"})
        finally:
            if writer:
                writer.close()
            self.flows.pop(flow, None)
            self.connecting.discard(flow)
            self.guest_done.pop(flow, None)
            self.credits.pop(flow, None)
            self.readers.pop(flow, None)

    async def websocket(self, request):
        require_origin(request, self.args.port)
        if self.ws_owner is not None:
            raise web.HTTPConflict(text="Only one simulator may own the network bridge")
        ws = web.WebSocketResponse(max_msg_size=MAX_QUEUE, heartbeat=20)
        self.ws_owner = ws
        try:
            await ws.prepare(request)
            self.ws = ws
            return await self.serve_websocket(ws)
        finally:
            self.ws_owner = None

    async def serve_websocket(self, ws):
        try:
            async for event in ws:
                if event.type != WSMsgType.TEXT:
                    if event.type == WSMsgType.ERROR:
                        raise ConnectionError(str(ws.exception()))
                    continue
                message = json.loads(event.data)
                kind = message["type"]
                flow = message.get("id")
                if flow is not None and (not isinstance(flow, int) or not 0 <= flow <= 0xFFFFFFFF):
                    raise ValueError("Invalid flow identifier")
                if kind == "open":
                    if flow in self.connection_tasks or flow in self.flows:
                        raise ValueError("TCP flow identifier already in use")
                    task = self.spawn(self.connect(message))
                    self.connection_tasks[flow] = task
                    def forget_connection(done, flow=flow):
                        if self.connection_tasks.get(flow) is done:
                            self.connection_tasks.pop(flow)
                    task.add_done_callback(forget_connection)
                elif kind == "data":
                    data = bytes(message["data"])
                    if len(data) > 16384:
                        raise ValueError("TCP chunk too large")
                    writer = self.flows.get(flow)
                    if writer:
                        self.stats["fromFirmware"] += len(data)
                        writer.write(data)
                        async with asyncio.timeout(5):
                            await writer.drain()
                elif kind == "close":
                    writer = self.flows.get(flow)
                    if message.get("abort") and (task := self.connection_tasks.get(flow)):
                        task.cancel()
                        await asyncio.gather(task, return_exceptions=True)
                    elif writer:
                        if done := self.guest_done.get(flow):
                            done.set()
                        if message.get("abort"):
                            writer.close()
                            if task := self.readers.get(flow):
                                task.cancel()
                        elif writer.can_write_eof():
                            writer.write_eof()
                elif kind == "credit":
                    count = message.get("bytes")
                    if not isinstance(count, int) or not 0 < count <= 16384:
                        raise ValueError("Invalid TCP byte credit")
                    if flow in self.credits:
                        async with self.credit_changed:
                            if self.credits[flow] + count > MAX_QUEUE:
                                raise ValueError("Excess TCP byte credit")
                            self.credits[flow] += count
                            self.credit_changed.notify_all()
                elif kind == "udp-credit":
                    if self.udp is None or self.udp.pending <= 0:
                        raise ValueError("Unexpected UDP credit")
                    self.udp.pending -= 1
                elif kind == "dns":
                    reply = dns_reply(bytes(message["data"]), self.args.gateway_host)
                    if reply[3] & 15:
                        LOG.warning("DNS query refused or unsupported: only the configured NMEA hostname is available")
                    await self.send({"type": "dns-result", "port": message["port"],
                                     "ip": message["ip"], "data": list(reply)})
                else:
                    raise ValueError(f"Unknown network event: {kind}")
        except (ValueError, KeyError, TypeError, ConnectionError, OSError, TimeoutError) as error:
            LOG.warning("Bridge rejected or lost connection: %s", error)
            await ws.close(code=1008, message=str(error).encode()[:120])
        finally:
            for task in tuple(self.tasks):
                task.cancel()
            await asyncio.gather(*tuple(self.tasks), return_exceptions=True)
            for writer in self.flows.values():
                writer.close()
            self.flows.clear()
            if self.udp:
                self.udp.pending = 0
            self.ws = None
        return ws


class UdpInput(asyncio.DatagramProtocol):
    def __init__(self, bridge):
        self.bridge = bridge
        bridge.udp = self
        self.pending = 0

    def datagram_received(self, data, address):
        if not self.bridge.ws or self.bridge.ws.closed:
            LOG.warning("Dropping UDP packet: simulator is not connected")
            return
        if len(data) > 1472 or self.pending >= 32:
            LOG.warning("Dropping UDP packet: payload over 1472 bytes or receive queue full")
            return
        self.pending += 1
        self.bridge.stats["udpPackets"] += 1

        async def deliver():
            delivered = False
            try:
                await self.bridge.send({"type": "udp", "port": self.bridge.args.guest_udp_port,
                                        "ip": address[0], "sourcePort": address[1], "data": list(data)})
                delivered = True
            except (ConnectionError, TimeoutError) as error:
                LOG.warning("UDP bridge: %s", error)
            finally:
                if not delivered:
                    self.pending -= 1
        self.bridge.spawn(deliver())

    def error_received(self, error):
        LOG.error("UDP socket: %s", error)


def require_origin(request, port):
    allowed = {f"http://127.0.0.1:{port}", f"http://localhost:{port}"}
    if request.headers.get("Origin") not in allowed:
        raise web.HTTPForbidden(text="Simulator origin required")


def atomic_write(path, data):
    pending = path.with_suffix(path.suffix + ".tmp")
    pending.write_bytes(data)
    pending.replace(path)


@web.middleware
async def local_only(request, handler):
    port = request.app[UI_PORT]
    if request.host not in {f"127.0.0.1:{port}", f"localhost:{port}"}:
        raise web.HTTPForbidden(text="Invalid local Host header")
    response = await handler(request)
    response.headers["Cache-Control"] = "no-store"
    response.headers["X-Content-Type-Options"] = "nosniff"
    return response


def local_app(port, page):
    app = web.Application(client_max_size=FLASH_SIZE + 1, middlewares=[local_only])
    app[UI_PORT] = port

    async def index(request):
        return web.FileResponse(ROOT / "web" / page)

    app.router.add_get("/", index)
    app.router.add_static("/runtime", ROOT / ".runtime", show_index=False)
    app.router.add_static("/web", ROOT / "web", show_index=False)
    return app


def make_knob_app(image, port, sd_path=None):
    if sd_path is None:
        with tempfile.TemporaryDirectory() as directory:
            blank = Path(directory) / "sd.img"
            create_sd(blank)
            sd_image = blank.read_bytes()
    else:
        size = sd_path.stat().st_size
        if not sd_path.is_file() or not 512 * 1024 <= size <= MAX_KNOB_SD_SIZE or size % 512:
            raise ValueError("Knob SD image must be a file of whole 512-byte sectors, 512 KiB to 512 MiB")
    app = local_app(port, "knob.html")

    async def config(request):
        return web.json_response({"profile": "knob"})

    async def firmware(request):
        return web.Response(body=image, content_type="application/octet-stream",
                            headers={"Cross-Origin-Resource-Policy": "same-origin"})

    async def card(request):
        headers = {"Cross-Origin-Resource-Policy": "same-origin"}
        if sd_path is not None:
            return web.FileResponse(sd_path, headers=headers)
        return web.Response(body=sd_image, content_type="application/octet-stream", headers=headers)

    app.router.add_get("/api/config", config)
    app.router.add_get("/state/flash.bin", firmware)
    app.router.add_get("/state/sd.img", card)
    return app


def make_app(args):
    state = ROOT / ".state"
    state.mkdir(exist_ok=True)
    flash_path, sd_path = state / "flash.bin", state / "sd.img"
    if args.firmware:
        previous = flash_path.read_bytes() if flash_path.exists() else None
        flash, digest = prepare_flash(args.firmware.read_bytes(), previous, args.board, args.reset)
        atomic_write(flash_path, flash)
        LOG.info("Normal application partition SHA256: %s", digest)
    if not flash_path.exists():
        raise ValueError("First start requires --firmware pointing to a merged NMEA image")
    if not sd_path.exists():
        create_sd(sd_path)
    bridge = Bridge(args)
    app = local_app(args.port, "index.html")

    async def config(request):
        return web.json_response({"board": args.board, "httpPort": args.http_port,
                                  "gateway": f"{args.gateway_host}:{args.gateway_port}",
                                  "udp": f"{args.udp_bind}:{args.udp_port}", "guestUdpPort": args.guest_udp_port})

    async def status(request):
        return web.json_response({**bridge.stats, "connected": bridge.ws is not None,
                                  "flows": list(bridge.flows)})

    async def state_file(request):
        name = request.match_info["name"]
        if name not in ("flash.bin", "sd.img"):
            raise web.HTTPNotFound()
        path = state / name
        if request.method == "GET":
            return web.FileResponse(path)
        require_origin(request, args.port)
        data = await request.read()
        if name == "flash.bin" and len(data) != FLASH_SIZE:
            raise web.HTTPBadRequest(text="Saved flash must be exactly 16 MiB")
        if name == "flash.bin":
            try:
                partitions(data)
            except ValueError as error:
                raise web.HTTPBadRequest(text=str(error)) from error
        if name == "sd.img" and (len(data) < 512 * 1024 or len(data) % 512):
            raise web.HTTPBadRequest(text="SD image must be whole 512-byte sectors, at least 512 KiB")
        atomic_write(path, data)
        return web.json_response({"saved": True})

    async def firmware(request):
        require_origin(request, args.port)
        try:
            data, digest = prepare_flash(await request.read(), flash_path.read_bytes(), args.board,
                                         request.query.get("reset") == "true")
        except ValueError as error:
            raise web.HTTPBadRequest(text=str(error)) from error
        atomic_write(flash_path, data)
        return web.json_response({"applicationSha256": digest})

    async def start(application):
        application["forward"] = await asyncio.start_server(bridge.guest_connection, "127.0.0.1", args.http_port,
                                                            limit=MAX_QUEUE)
        transport, _ = await asyncio.get_running_loop().create_datagram_endpoint(
            lambda: UdpInput(bridge), local_addr=(args.udp_bind, args.udp_port))
        application["udp"] = transport

    async def cleanup(application):
        if bridge.ws:
            await bridge.ws.close()
        if "udp" in application:
            application["udp"].close()
        if "forward" in application:
            application["forward"].close()
            await application["forward"].wait_closed()
        for task in tuple(bridge.tasks):
            task.cancel()
        await asyncio.gather(*tuple(bridge.tasks), return_exceptions=True)

    app.router.add_get("/api/config", config)
    app.router.add_get("/api/status", status)
    app.router.add_get("/bridge", bridge.websocket)
    app.router.add_get("/state/{name}", state_file)
    app.router.add_put("/state/{name}", state_file)
    app.router.add_post("/api/firmware", firmware)
    app.on_startup.append(start)
    app.on_cleanup.append(cleanup)
    return app


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--firmware", type=Path)
    source.add_argument("--knob-stock", type=Path, help="Run the ESP32-S3 image from the Waveshare knob firmware ZIP")
    source.add_argument("--knob-firmware", type=Path, help="Run a local offset-zero ESP32-S3 knob flash image")
    parser.add_argument("--knob-sd", type=Path, help="Attach a local FAT image to the knob profile")
    parser.add_argument("--reset", action="store_true", help="Explicitly reset simulator settings, not the input binary")
    parser.add_argument("--board", choices=(3, 4), type=int, default=3)
    parser.add_argument("--port", type=int, help="Local UI port (18745 for square, 18747 for knob)")
    parser.add_argument("--http-port", type=int, default=18746)
    parser.add_argument("--gateway-host", default="127.0.0.1", help="Allowed NMEA TCP hostname or IPv4 address")
    parser.add_argument("--gateway-port", type=int, default=10110, help="Allowed NMEA TCP server port")
    parser.add_argument("--udp-bind", default="127.0.0.1")
    parser.add_argument("--udp-port", type=int, default=10110)
    parser.add_argument("--guest-udp-port", type=int, default=10110)
    args = parser.parse_args()
    knob = args.knob_stock or args.knob_firmware
    if args.port is None:
        args.port = 18747 if knob else 18745
    logging.basicConfig(level=logging.INFO, format="%(levelname)s: %(message)s")
    for name in ("port", "http_port", "gateway_port", "udp_port", "guest_udp_port"):
        if not 1 <= getattr(args, name) <= 65535:
            parser.error(f"{name} must be between 1 and 65535")
    if args.reset and not args.firmware:
        parser.error("--reset requires --firmware")
    if args.knob_sd and not knob:
        parser.error("--knob-sd requires --knob-stock or --knob-firmware")
    try:
        if knob:
            load = load_knob_stock if args.knob_stock else load_knob_firmware
            app = make_knob_app(load(knob), args.port, args.knob_sd)
        else:
            ipaddress.IPv4Address(args.udp_bind)
            app = make_app(args)
        web.run_app(app, host="127.0.0.1", port=args.port, access_log=None)
    except (ValueError, OSError) as error:
        parser.exit(1, f"Simulator could not start: {error}\n")


if __name__ == "__main__":
    main()
