"""Send deterministic engine RPM data through the firmware's network gateway."""
import argparse
import asyncio
import socket

RPM = 1500


def packet(format_name, rpm=RPM):
    payload = bytes([0]) + (rpm * 4).to_bytes(2, "little") + b"\xff\xff\x7f\xff\xff"
    if format_name == "ydraw":
        return ("17:33:21.107 R 09F20001 " + payload.hex(" ").upper() + "\r\n").encode("ascii")
    if format_name in ("seasmart", "nmea0183"):
        text = (f"PCDIN,01F200,00000000,01,{payload.hex().upper()}" if format_name == "seasmart"
                else f"ECRPM,E,1,{rpm},,A")
        checksum = 0
        for value in text.encode("ascii"):
            checksum ^= value
        return f"${text}*{checksum:02X}\r\n".encode("ascii")
    if format_name == "actisense":
        # NGT N2K receive: command, length, priority, PGN, destination, source,
        # millisecond timestamp, payload length and payload; additive checksum.
        data = bytes([0x93, 11 + len(payload), 2, 0x00, 0xf2, 0x01, 255, 1, 0, 0, 0, 0, len(payload)]) + payload
        data += bytes([(-sum(data)) & 255])
        return b"\x10\x02" + data.replace(b"\x10", b"\x10\x10") + b"\x10\x03"
    raise ValueError(f"Unknown fixture format: {format_name}")


async def tcp_client(reader, writer, format_name):
    try:
        while True:
            data = packet(format_name)
            # Deliberately split a message across TCP writes.
            writer.write(data[:7])
            await writer.drain()
            await asyncio.sleep(0.02)
            writer.write(data[7:])
            await writer.drain()
            await asyncio.sleep(0.5)
    except (OSError, ConnectionError) as error:
        print(f"Gateway client disconnected: {error}", flush=True)
    finally:
        writer.close()


async def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--format", choices=("ydraw", "actisense", "seasmart", "nmea0183"), default="ydraw")
    parser.add_argument("--transport", choices=("tcp", "udp"), default="tcp")
    parser.add_argument("--port", type=int, default=10110)
    args = parser.parse_args()
    print(f"Sending {RPM} RPM as {args.format} over {args.transport}, port {args.port}", flush=True)
    if args.transport == "tcp":
        server = await asyncio.start_server(
            lambda reader, writer: tcp_client(reader, writer, args.format), "127.0.0.1", args.port)
        async with server:
            await server.serve_forever()
    else:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
            while True:
                sender.sendto(packet(args.format), ("127.0.0.1", args.port))
                await asyncio.sleep(0.5)


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
