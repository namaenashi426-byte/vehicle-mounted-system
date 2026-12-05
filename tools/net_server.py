#!/usr/bin/env python3
"""Length-prefixed TCP test server for the board-side net_client probe."""

import argparse
import asyncio
import struct


async def handle(reader, writer):
    peer = writer.get_extra_info("peername")
    print(f"[accept] {peer}", flush=True)
    try:
        while True:
            header = await reader.readexactly(4)
            (length,) = struct.unpack("!I", header)
            if length == 0 or length > 65535:
                print(f"[drop] invalid length={length}", flush=True)
                return
            payload = await reader.readexactly(length)
            print(f"[recv {length}] {payload!r}", flush=True)
            if payload.startswith(b"PING"):
                response = b"PONG " + payload[5:]
                writer.write(struct.pack("!I", len(response)) + response)
                await writer.drain()
                print(f"[send] {response!r}", flush=True)
    except (asyncio.IncompleteReadError, ConnectionResetError):
        pass
    finally:
        print("[close]", flush=True)
        writer.close()
        await writer.wait_closed()


async def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=19000)
    args = parser.parse_args()

    server = await asyncio.start_server(handle, args.host, args.port)
    print(f"listening on {args.host}:{args.port}", flush=True)
    async with server:
        await server.serve_forever()


if __name__ == "__main__":
    asyncio.run(main())
