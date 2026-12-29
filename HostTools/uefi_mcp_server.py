#!/usr/bin/env python3
"""
Host-side standard MCP (Model Context Protocol) stdio server & CLI client
for UefiMcpDxe (headless resident UEFI driver exposing TCP JSON-RPC 2.0).

Pure Python 3 standard library -- zero third-party dependencies.
"""

import argparse
import base64
import json
import os
import socket
import struct
import sys
import zlib


def decode_rle_rgb565_to_png(rle_b64: str, width: int, height: int) -> bytes:
    raw = base64.b64decode(rle_b64)
    total = width * height
    rgb = bytearray(total * 3)
    in_pos = 0
    out_px = 0
    raw_len = len(raw)

    while in_pos < raw_len and out_px < total:
        hdr = raw[in_pos]
        in_pos += 1
        if hdr & 0x80:
            run = (hdr & 0x7F) + 1
            if in_pos + 2 > raw_len:
                break
            v = raw[in_pos] | (raw[in_pos + 1] << 8)
            in_pos += 2
            r = ((v >> 11) & 0x1F) * 255 // 31
            g = ((v >> 5) & 0x3F) * 255 // 63
            b = (v & 0x1F) * 255 // 31
            end_px = min(out_px + run, total)
            chunk = bytes((r, g, b)) * (end_px - out_px)
            rgb[out_px * 3:end_px * 3] = chunk
            out_px = end_px
        else:
            lit = (hdr & 0x7F) + 1
            for _ in range(lit):
                if in_pos + 2 > raw_len or out_px >= total:
                    break
                v = raw[in_pos] | (raw[in_pos + 1] << 8)
                in_pos += 2
                base = out_px * 3
                rgb[base] = ((v >> 11) & 0x1F) * 255 // 31
                rgb[base + 1] = ((v >> 5) & 0x3F) * 255 // 63
                rgb[base + 2] = (v & 0x1F) * 255 // 31
                out_px += 1

    stride = width * 3
    scanlines = bytearray()
    for y in range(height):
        scanlines.append(0)
        scanlines.extend(rgb[y * stride:(y + 1) * stride])

    def png_chunk(ctype: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(ctype + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + ctype + data + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(scanlines), 6)
    return b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", ihdr) + png_chunk(b"IDAT", idat) + png_chunk(b"IEND", b"")


class UefiMcpClient:
    def __init__(self, host: str, port: int = 9527, token: str = "", timeout: float = 30.0):
        self.host = host
        self.port = port
        self.token = token
        self.timeout = timeout
        self._sock = None
        self._buf = bytearray()
        self._next_id = 1

    def close(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None
        self._buf.clear()

    def _connect(self) -> None:
        if self._sock is not None:
            return
        sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
        sock.settimeout(self.timeout)
        self._sock = sock
        self._buf.clear()

    def request(self, method: str, params: dict | None = None) -> dict:
        req_id = self._next_id
        self._next_id += 1
        payload: dict = {"jsonrpc": "2.0", "id": req_id, "method": method}
        if params is not None:
            payload["params"] = dict(params)
        if self.token:
            payload.setdefault("params", {})["token"] = self.token
        raw = (json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")

        last_err = None
        for attempt in range(2):
            try:
                self._connect()
                assert self._sock is not None
                self._sock.sendall(raw)
                while True:
                    nl = self._buf.find(b"\n")
                    if nl >= 0:
                        line = bytes(self._buf[:nl]).strip()
                        del self._buf[:nl + 1]
                        if not line:
                            continue
                        resp = json.loads(line.decode("utf-8", errors="replace"))
                        if "error" in resp and resp["error"] is not None:
                            err = resp["error"]
                            raise RuntimeError(f"UEFI MCP error {err.get('code')}: {err.get('message')}")
                        return resp.get("result", {})
                    chunk = self._sock.recv(16384)
                    if not chunk:
                        raise ConnectionError("Connection closed by UefiMcpDxe")
                    self._buf.extend(chunk)
            except (OSError, ConnectionError) as exc:
                last_err = exc
                self.close()
                if attempt == 0:
                    continue
                raise
        raise RuntimeError(str(last_err))

    def ping(self) -> dict:
        return self.request("ping")

    def list_tools(self) -> list[dict]:
        res = self.request("tools/list")
        return res.get("tools", [])

    def call_tool(self, name: str, arguments: dict | None = None) -> dict:
        return self.request("tools/call", {"name": name, "arguments": arguments or {}})


def _read_stdio_message(stdin_buf) -> tuple[dict | None, str]:
    while True:
        first = stdin_buf.readline()
        if not first:
            return None, "ndjson"
        stripped = first.strip()
        if not stripped:
            continue
        if stripped.lower().startswith(b"content-length:"):
            length = int(stripped.split(b":", 1)[1].strip())
            while True:
                hdr = stdin_buf.readline()
                if not hdr or hdr.strip() == b"":
                    break
            body = stdin_buf.read(length)
            if not body:
                return None, "lsp"
            return json.loads(body.decode("utf-8")), "lsp"
        return json.loads(stripped.decode("utf-8")), "ndjson"


def _write_stdio_message(stdout_buf, obj: dict, framing: str) -> None:
    raw = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    if framing == "lsp":
        stdout_buf.write(f"Content-Length: {len(raw)}\r\n\r\n".encode("ascii") + raw)
    else:
        stdout_buf.write(raw + b"\n")
    stdout_buf.flush()


def run_stdio_server(client: UefiMcpClient) -> int:
    stdin_buf = sys.stdin.buffer
    stdout_buf = sys.stdout.buffer

    while True:
        try:
            msg, framing = _read_stdio_message(stdin_buf)
        except Exception as exc:
            _write_stdio_message(
                stdout_buf,
                {"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": str(exc)}},
                "ndjson",
            )
            continue

        if msg is None:
            return 0

        msg_id = msg.get("id")
        method = msg.get("method", "")
        params = msg.get("params") or {}

        # Notifications have no id and expect no reply
        if msg_id is None and method.startswith("notifications/"):
            continue

        try:
            if method == "initialize":
                proto = params.get("protocolVersion") or "2025-03-26"
                result = {
                    "protocolVersion": proto,
                    "capabilities": {"tools": {"listChanged": False}},
                    "serverInfo": {"name": "uefi-mcp", "version": "1.0.0"},
                }
                _write_stdio_message(stdout_buf, {"jsonrpc": "2.0", "id": msg_id, "result": result}, framing)
            elif method == "ping":
                _write_stdio_message(stdout_buf, {"jsonrpc": "2.0", "id": msg_id, "result": {}}, framing)
            elif method == "tools/list":
                tools = client.list_tools()
                mcp_tools = []
                for t in tools:
                    mcp_tools.append({
                        "name": t["name"],
                        "description": f"[{t.get('safety', 'unknown')}] {t.get('description', '')}",
                        "inputSchema": t.get("inputSchema", {"type": "object", "properties": {}}),
                    })
                _write_stdio_message(
                    stdout_buf,
                    {"jsonrpc": "2.0", "id": msg_id, "result": {"tools": mcp_tools}},
                    framing,
                )
            elif method == "tools/call":
                name = params.get("name", "")
                arguments = dict(params.get("arguments") or {})
                save_path = arguments.pop("save_path", None)
                res = client.call_tool(name, arguments)
                tool_data = res.get("result")
                if name == "screen_capture" and isinstance(tool_data, dict) and tool_data.get("format") == "rle_rgb565_b64":
                    png_bytes = decode_rle_rgb565_to_png(
                        tool_data["data"],
                        int(tool_data["width"]),
                        int(tool_data["height"]),
                    )
                    if save_path:
                        os.makedirs(os.path.dirname(os.path.abspath(save_path)), exist_ok=True)
                        with open(save_path, "wb") as f:
                            f.write(png_bytes)
                    meta = {k: v for k, v in tool_data.items() if k != "data"}
                    meta["png_bytes"] = len(png_bytes)
                    content = [
                        {
                            "type": "image",
                            "data": base64.b64encode(png_bytes).decode("ascii"),
                            "mimeType": "image/png",
                        },
                        {"type": "text", "text": json.dumps(meta, ensure_ascii=False)},
                    ]
                else:
                    content = [{"type": "text", "text": json.dumps(res, ensure_ascii=False, indent=2)}]
                _write_stdio_message(
                    stdout_buf,
                    {"jsonrpc": "2.0", "id": msg_id, "result": {"content": content, "isError": not res.get("ok", True)}},
                    framing,
                )
            else:
                if msg_id is not None:
                    _write_stdio_message(
                        stdout_buf,
                        {"jsonrpc": "2.0", "id": msg_id, "error": {"code": -32601, "message": f"Method not found: {method}"}},
                        framing,
                    )
        except Exception as exc:
            if msg_id is not None:
                _write_stdio_message(
                    stdout_buf,
                    {"jsonrpc": "2.0", "id": msg_id, "error": {"code": -32000, "message": str(exc)}},
                    framing,
                )


def main() -> int:
    parser = argparse.ArgumentParser(description="UEFIMCP host stdio MCP server & CLI client")
    parser.add_argument("--host", default="127.0.0.1", help="Target UEFI IP or forwarded host")
    parser.add_argument("--port", type=int, default=9527, help="Target TCP port (default 9527)")
    parser.add_argument("--token", default="", help="Optional shared auth token matching mcp.ini")
    parser.add_argument("--timeout", type=float, default=30.0, help="TCP socket timeout in seconds")
    parser.add_argument("--ping", action="store_true", help="Send ping and print JSON result")
    parser.add_argument("--list", action="store_true", help="List all available UEFI MCP tools")
    parser.add_argument("--call", metavar="TOOL", help="Call a single tool and print JSON result")
    parser.add_argument("--args", default="{}", help="JSON arguments for --call")
    parser.add_argument("--save", metavar="PNG", help="Save decoded PNG when calling screen_capture")
    args = parser.parse_args()

    client = UefiMcpClient(args.host, args.port, token=args.token, timeout=args.timeout)
    try:
        if args.ping:
            print(json.dumps(client.ping(), ensure_ascii=False, indent=2))
            return 0
        if args.list:
            tools = client.list_tools()
            print(json.dumps(tools, ensure_ascii=False, indent=2))
            return 0
        if args.call:
            tool_args = json.loads(args.args) if args.args else {}
            res = client.call_tool(args.call, tool_args)
            tool_data = res.get("result")
            if args.call == "screen_capture" and isinstance(tool_data, dict) and tool_data.get("format") == "rle_rgb565_b64":
                png_bytes = decode_rle_rgb565_to_png(
                    tool_data["data"],
                    int(tool_data["width"]),
                    int(tool_data["height"]),
                )
                if args.save:
                    os.makedirs(os.path.dirname(os.path.abspath(args.save)), exist_ok=True)
                    with open(args.save, "wb") as f:
                        f.write(png_bytes)
                meta = {k: v for k, v in tool_data.items() if k != "data"}
                meta["png_bytes"] = len(png_bytes)
                if args.save:
                    meta["saved"] = args.save
                res["result"] = meta
            print(json.dumps(res, ensure_ascii=False, indent=2))
            return 0 if res.get("ok", False) else 1
        return run_stdio_server(client)
    finally:
        client.close()


if __name__ == "__main__":
    sys.exit(main())
