#!/usr/bin/env python3
"""
Local mock OpenAI-compatible server for testing UefiAiAgent.efi under QEMU (-netdev user)
without external network or API key. Tests chunked encoding + multi-step tool_calls.
Usage: python mock_llm_server.py --port 8080
Then in agent.ini: api_url = http://10.0.2.2:8080/v1/chat/completions
"""

import argparse
from http.server import BaseHTTPRequestHandler, HTTPServer
import json


class MockHandler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        print(f"[MockLLM] {fmt % args}")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        req = json.loads(raw)
        messages = req.get("messages", [])
        last = messages[-1] if messages else {}
        role = last.get("role", "")

        if role == "user":
            user_text = last.get("content", "").lower()
            if "write" in user_text or "report" in user_text:
                resp = {
                    "id": "mock-1",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": None,
                            "tool_calls": [{
                                "id": "call_sys_1",
                                "type": "function",
                                "function": {"name": "sys_info", "arguments": "{}"}
                            }]
                        }
                    }]
                }
            else:
                resp = {
                    "id": "mock-1",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": None,
                            "tool_calls": [
                                {
                                    "id": "call_sys_1",
                                    "type": "function",
                                    "function": {"name": "sys_info", "arguments": "{}"}
                                },
                                {
                                    "id": "call_pci_1",
                                    "type": "function",
                                    "function": {"name": "pci_scan", "arguments": "{}"}
                                }
                            ]
                        }
                    }]
                }
        elif role == "tool" and last.get("name") == "sys_info":
            # Demonstrate safety confirmation gate on fs_write if requested earlier
            first_user = next((m.get("content", "").lower() for m in messages if m.get("role") == "user"), "")
            if "write" in first_user or "report" in first_user:
                resp = {
                    "id": "mock-2",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": None,
                            "tool_calls": [{
                                "id": "call_write_1",
                                "type": "function",
                                "function": {
                                    "name": "fs_write",
                                    "arguments": json.dumps({
                                        "path": "\\EFI\\AiAgent\\report.txt",
                                        "content": f"UEFI Agent Diagnostic Snapshot:\n{last.get('content', '')}\n"
                                    })
                                }
                            }]
                        }
                    }]
                }
            else:
                resp = {
                    "id": "mock-2",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": f"Hardware diagnostics collected via UEFI protocols:\n{last.get('content', '')[:300]}"
                        }
                    }],
                    "usage": {"total_tokens": 128}
                }
        else:
            resp = {
                "id": "mock-final",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": f"Completed UEFI tool execution. Last tool result:\n{last.get('content', '')[:350]}"
                    }
                }],
                "usage": {"total_tokens": 160}
            }

        payload = json.dumps(resp).encode("utf-8")
        # Send chunked transfer-encoding to verify DxeHttpLib chunked parser!
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        chunk_hdr = f"{len(payload):x}\r\n".encode("ascii")
        self.wfile.write(chunk_hdr + payload + b"\r\n0\r\n\r\n")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8080)
    args = parser.parse_args()
    srv = HTTPServer((args.host, args.port), MockHandler)
    print(f"Mock OpenAI server listening on http://{args.host}:{args.port}/v1/chat/completions")
    srv.serve_forever()


if __name__ == "__main__":
    main()
