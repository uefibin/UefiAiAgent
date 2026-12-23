#!/usr/bin/env python3
"""
Automated QEMU + OVMF end-to-end test runner for UefiAiAgent.efi.
Captures GOP framebuffer screenshots (converted to PNG) and serial logs,
and verifies both local mock ReAct/tool-calling/safety-gate and real HTTPS/TLS.
"""

import argparse
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
import zlib

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
DEVKIT_ROOT = os.path.abspath(os.path.join(SCRIPT_DIR, "..", "..", "..", ".."))
BUILD_DIR = os.path.join(DEVKIT_ROOT, "Workspace", "Build")
LOG_DIR = os.path.join(BUILD_DIR, "Logs")
ESP_DIR = os.path.join(BUILD_DIR, "UefiAiAgentEsp")
OVMF_CODE = os.path.join(BUILD_DIR, "OvmfX64", "DEBUG_CLANGPDB", "FV", "OVMF_CODE.fd")
OVMF_VARS = os.path.join(BUILD_DIR, "OvmfX64", "DEBUG_CLANGPDB", "FV", "OVMF_VARS.fd")
QEMU_EXE = r"D:\Program Files\qemu\qemu-system-x86_64.exe"

sys.path.insert(0, SCRIPT_DIR)
import mock_llm_server  # noqa: E402


class RecordingMockHandler(mock_llm_server.MockHandler):
    requests_seen = []

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        # Restore rfile reading cleanly by overriding via a small wrapper
        import io
        self.rfile = io.BytesIO(raw.encode("utf-8"))
        self.headers["Content-Length"] = str(len(raw.encode("utf-8")))
        RecordingMockHandler.requests_seen.append(raw)
        super().do_POST()


class PrettyMockHandler(BaseHTTPRequestHandler):
    requests_seen = []

    def log_message(self, fmt, *args):
        print(f"[PrettyMock] {fmt % args}")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        PrettyMockHandler.requests_seen.append(raw)
        req = json.loads(raw)
        messages = req.get("messages", [])
        last = messages[-1] if messages else {}
        role = last.get("role", "")

        if role == "user":
            resp = {
                "id": "pretty-1",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "I'll inspect the block devices, LBA 0 boot sector, and ESP directory.",
                        "tool_calls": [
                            {
                                "id": "call_disk_1",
                                "type": "function",
                                "function": {"name": "disk_list", "arguments": "{}"}
                            },
                            {
                                "id": "call_lba_1",
                                "type": "function",
                                "function": {
                                    "name": "disk_read_lba",
                                    "arguments": json.dumps({"disk_index": 0, "lba": 0, "preview_bytes": 256})
                                }
                            },
                            {
                                "id": "call_fs_1",
                                "type": "function",
                                "function": {"name": "fs_list", "arguments": json.dumps({"path": "\\"})}
                            }
                        ]
                    }
                }]
            }
        else:
            md_reply = (
                "## Volume / Disk Info\n"
                "### Physical disks (Block I/O)\n"
                "| # | Type | Size | Blk | RO | Device path |\n"
                "|---|---|---|---|---|---|\n"
                "| 0 | Disk | 504MB | 512 | N | PciRoot(0x0)/Pci(0x1F,0x2)/Sata(0x0) |\n"
                "| 1 | Remov | - | 2048 | Y | PciRoot(0x0)/Pci(0x1F,0x2)/Sata(0x2) |\n"
                "| 2 | Part | 503MB | 512 | N | HD(1,MBR,0xBE1AFDFA) |\n"
                "\n"
                "### PCI 配置空间解析\n"
                "| 偏移 | 读值 | 含义 |\n"
                "|---|---|---|\n"
                "| `0x04-0x05` | `0x0007` | **命令寄存器**：位 0、1、2 置位，分别表示启用 I/O 空间响应、内存空间响应与总线主控，换行后完整显示不裁切。 |\n"
                "| `0x60-0x67` | `0x00000000E0000001` | **Q35 的 PCIEXBAR**：位 0 为 1，表示启用 PCIe 增强配置空间 (ECAM) 基址窗口映射。 |\n"
                "\n"
                "### 关键状态寄存器 & 符号测试\n"
                "`dh -v AF` 显示，PCI 控制器 `AF` 的 `BusSpecificDriverOverride` 把 `B7` 列为该设备的专用驱动。`openinfo AF` 进一步确认：**`B7` 已独占打开网卡的 `PCIIO` 协议**，并创建了名为 `iPXE virtio-net` 的子控制器 `BE`。\n"
                "- **⚠️ 端口 0x70 的第 7 位**：是 NMI 禁用位——范围 `0x00–0x09`，第 **6–4** 位为分频器选择。\n"
                "- **关键状态寄存器**：主引导分区挂载于 `\\`，启动镜像 `\\EFI\\BOOT\\BOOTX64.EFI` ✅。\n"
                "---\n"
                "```\n"
                "AF  PCI 网卡 00:04.0\n"
                "└─ BE  iPXE virtio-net (由 B7 创建，提供 Simple Network Protocol)\n"
                "   ├─ OVMF 上层网络服务: IPv4、DHCP、PXE、HTTP Boot\n"
                "   └─ BF  iPXE 的 HII 配置子句柄\n"
                "```"
            )
            resp = {
                "id": "pretty-2",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": md_reply
                    }
                }],
                "usage": {"total_tokens": 256}
            }

        payload = json.dumps(resp).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        chunk_hdr = f"{len(payload):x}\r\n".encode("ascii")
        self.wfile.write(chunk_hdr + payload + b"\r\n0\r\n\r\n")


class UxMockHandler(BaseHTTPRequestHandler):
    requests_seen = []
    user_prompts = []
    tool_outputs = []

    def log_message(self, fmt, *args):
        print(f"[UxMock] {fmt % args}")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        UxMockHandler.requests_seen.append(raw)
        req = json.loads(raw)
        messages = req.get("messages", [])
        last = messages[-1] if messages else {}
        role = last.get("role", "")

        if role == "user":
            prompt_text = last.get("content", "")
            UxMockHandler.user_prompts.append(prompt_text)
            if prompt_text == "slow stop test":
                for _ in range(30):
                    time.sleep(0.2)
                resp = {
                    "id": "ux-slow",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": "Should not appear if cancelled in time."
                        }
                    }]
                }
            elif len(UxMockHandler.user_prompts) == 1:
                time.sleep(3.5)
                resp = {
                    "id": "ux-1",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": f"Received cursor-edited prompt: `{prompt_text}`."
                        }
                    }]
                }
            else:
                resp = {
                    "id": "ux-2",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": "Running Lua 5.4 in auto-execute mode without confirmation.",
                            "tool_calls": [{
                                "id": "call_ux_lua",
                                "type": "function",
                                "function": {
                                    "name": "lua_exec",
                                    "arguments": json.dumps({"code": "local okm, em = pcall(mem.read, 0xDEAD000000000000, 8) print('LUA_AUTO_OK', 6*7, tostring(3.14)) return {rev=efi.info().uefi_rev, vendor=efi.info().vendor, fault_ok=(not okm), fault_err=tostring(em)}", "read_only": True})
                                }
                            }]
                        }
                    }]
                }
        else:
            UxMockHandler.tool_outputs.append(last.get("content", ""))
            resp = {
                "id": "ux-3",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "## Auto-Execute Verified\nExecuted `lua_exec` directly with no confirmation modal."
                    }
                }]
            }

        payload = json.dumps(resp).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        chunk_hdr = f"{len(payload):x}\r\n".encode("ascii")
        self.wfile.write(chunk_hdr + payload + b"\r\n0\r\n\r\n")
        DiagMockHandler.responses_sent += 1


class DsmlNvramMockHandler(BaseHTTPRequestHandler):
    requests_seen = []
    tool_outputs = []
    validation_errors = []
    dropped_once = False

    def log_message(self, fmt, *args):
        print(f"[DsmlMock] {fmt % args}")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        if not DsmlNvramMockHandler.dropped_once:
            DsmlNvramMockHandler.dropped_once = True
            print("[DsmlNvramMock] Simulating premature transport disconnect on first POST attempt...")
            try:
                self.connection.close()
            except OSError:
                pass
            return
        DsmlNvramMockHandler.requests_seen.append(raw)
        req = json.loads(raw)
        messages = req.get("messages", [])
        last = messages[-1] if messages else {}
        role = last.get("role", "")

        if len(DsmlNvramMockHandler.requests_seen) == 1 and role == "user":
            resp = {
                "id": "dsml-1",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": (
                            "Checking firmware NVRAM for TlsCaCertificate.\n"
                            "<｜DSML｜calls>"
                            "<｜DSML｜invoke name=\"nvram_get\">"
                            "<｜DSML｜parameter name=\"name\" string=\"true\">TlsCaCertificate</｜DSML｜parameter>"
                            "</｜DSML｜invoke>"
                            "</｜DSML｜calls>"
                        )
                    }
                }]
            }
        elif len(DsmlNvramMockHandler.requests_seen) == 2:
            if "tools" in req:
                DsmlNvramMockHandler.validation_errors.append("Expected AllowTools=False (no 'tools') on MaxSteps summary request")
            has_orig_user = any(
                m.get("role") == "user" and m.get("content") == "check tls nvram"
                for m in messages
            )
            has_hint = (last.get("role") == "user" and "Maximum tool-call steps reached" in last.get("content", ""))
            if not has_orig_user:
                DsmlNvramMockHandler.validation_errors.append("Original user prompt 'check tls nvram' was wiped before MaxSteps summary!")
            if not has_hint:
                DsmlNvramMockHandler.validation_errors.append(f"Expected SummaryHint at tail on Req 2, got: {last}")
            tool_msg = next((m for m in reversed(messages) if m.get("role") == "tool"), {})
            tool_content = tool_msg.get("content", "")
            DsmlNvramMockHandler.tool_outputs.append(tool_content)
            try:
                parsed = json.loads(tool_content)
            except Exception as e:
                parsed = {}
                DsmlNvramMockHandler.validation_errors.append(f"Invalid JSON tool output: {e}")

            if parsed.get("name") != "TlsCaCertificate":
                DsmlNvramMockHandler.validation_errors.append(f"Unexpected name: {parsed}")
            if not parsed.get("guid"):
                DsmlNvramMockHandler.validation_errors.append(f"Missing guid: {parsed}")
            if parsed.get("size") != 89824:
                DsmlNvramMockHandler.validation_errors.append(f"Unexpected size (want 89824): {parsed}")
            if "error" in parsed:
                DsmlNvramMockHandler.validation_errors.append(f"Tool returned error: {parsed}")

            long_lines = "\n".join(
                [f"- Item {i:02d}: Verified NVRAM variable `TlsCaCertificate` size=89824 bytes cleanly." for i in range(1, 41)]
            )
            resp = {
                "id": "dsml-2",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": (
                            "## DSML & NVRAM Vendor-GUID Report\n"
                            + long_lines
                            + "\n\nSummary complete without raw markup."
                            + "\n<｜DSML｜calls><｜DSML｜invoke name=\"nvram_get\">"
                            + "<｜DSML｜parameter name=\"name\" string=\"true\">ShouldBeStripped</｜DSML｜parameter>"
                            + "</｜DSML｜invoke></｜DSML｜calls>"
                        )
                    }
                }]
            }
        elif len(DsmlNvramMockHandler.requests_seen) == 3:
            has_tool_ctx = any(
                m.get("role") == "tool" and "TlsCaCertificate" in m.get("content", "")
                for m in messages
            )
            has_asst_summary = any(
                m.get("role") == "assistant" and "DSML & NVRAM Vendor-GUID Report" in (m.get("content") or "")
                for m in messages
            )
            if not has_tool_ctx:
                DsmlNvramMockHandler.validation_errors.append("Prior tool output missing in follow-up request!")
            if not has_asst_summary:
                DsmlNvramMockHandler.validation_errors.append("Prior assistant summary missing in follow-up request!")
            resp = {
                "id": "dsml-3",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "Testing fault-safe MSR & memory access.",
                        "tool_calls": [
                            {
                                "id": "call_msr_bad",
                                "type": "function",
                                "function": {"name": "msr_read", "arguments": json.dumps({"msr": "0xDEADBEEF"})}
                            },
                            {
                                "id": "call_msr_hwp",
                                "type": "function",
                                "function": {"name": "msr_read", "arguments": json.dumps({"msr": "0x771"})}
                            },
                            {
                                "id": "call_msr_tsc",
                                "type": "function",
                                "function": {"name": "msr_read", "arguments": json.dumps({"msr": "0x1B"})}
                            },
                            {
                                "id": "call_mem_bad",
                                "type": "function",
                                "function": {"name": "mem_read", "arguments": json.dumps({"address": "0x1234567890ABCDE0", "width": 64})}
                            },
                            {
                                "id": "call_mem_pf",
                                "type": "function",
                                "function": {"name": "mem_read", "arguments": json.dumps({"address": "0xFFFF800012345000", "width": 64})}
                            }
                        ]
                    }
                }]
            }
        else:
            tool_msgs = [m.get("content", "") for m in messages if m.get("role") == "tool"]
            recent_five = tool_msgs[-5:]
            DsmlNvramMockHandler.tool_outputs.extend(recent_five)
            if len(recent_five) != 5:
                DsmlNvramMockHandler.validation_errors.append(f"Expected 5 fault-safe tool outputs, got {len(recent_five)}")
            else:
                r_bad, r_hwp, r_apic, r_mem_gp, r_mem_pf = recent_five
                if ("\"error\"" not in r_bad) and ("\"value\"" not in r_bad):
                    DsmlNvramMockHandler.validation_errors.append(f"msr_read(0xDEADBEEF) unexpected output: {r_bad}")
                if ("HWP" not in r_hwp) and ("#GP" not in r_hwp):
                    DsmlNvramMockHandler.validation_errors.append(f"msr_read(0x771) did not report HWP/#GP: {r_hwp}")
                if ("\"value\"" not in r_apic) or ("0x0000000000000000" in r_apic):
                    DsmlNvramMockHandler.validation_errors.append(f"msr_read(0x1B) expected non-zero APIC_BASE value: {r_apic}")
                if "#GP" not in r_mem_gp:
                    DsmlNvramMockHandler.validation_errors.append(f"mem_read(non-canonical) did not report #GP: {r_mem_gp}")
                if ("#PF" not in r_mem_pf) and ("#GP" not in r_mem_pf):
                    DsmlNvramMockHandler.validation_errors.append(f"mem_read(unmapped) did not report #PF/#GP: {r_mem_pf}")
            resp = {
                "id": "dsml-4",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "Fault-safe MSR & memory reads verified cleanly."
                    }
                }]
            }

        payload = json.dumps(resp).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


class ShellMockHandler(BaseHTTPRequestHandler):
    requests_seen = []
    tool_outputs = []

    def log_message(self, fmt, *args):
        print(f"[ShellMock] {fmt % args}")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        ShellMockHandler.requests_seen.append(raw)
        req = json.loads(raw)
        messages = req.get("messages", [])
        last = messages[-1] if messages else {}
        role = last.get("role", "")

        if role == "user":
            resp = {
                "id": "shell-1",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "I'll run `dmpstore -all` via `shell_exec` and then verify `fs_read` with an `fs0:` path.",
                        "tool_calls": [{
                            "id": "call_shell_dmpstore",
                            "type": "function",
                            "function": {
                                "name": "shell_exec",
                                "arguments": json.dumps({"command": "dmpstore -all"})
                            }
                        }]
                    }
                }]
            }
        elif len(ShellMockHandler.tool_outputs) == 0:
            ShellMockHandler.tool_outputs.append(last.get("content", ""))
            resp = {
                "id": "shell-2",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "Now verifying `fs_read` with `fs0:\\startup.nsh`.",
                        "tool_calls": [{
                            "id": "call_fs_startup",
                            "type": "function",
                            "function": {
                                "name": "fs_read",
                                "arguments": json.dumps({"path": "fs0:\\startup.nsh"})
                            }
                        }]
                    }
                }]
            }
        else:
            ShellMockHandler.tool_outputs.append(last.get("content", ""))
            resp = {
                "id": "shell-3",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "## UEFI Shell Summary\nBoth `dmpstore -all` (truncated cleanly without crash) and `fs0:\\startup.nsh` succeeded."
                    }
                }]
            }

        payload = json.dumps(resp).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        chunk_hdr = f"{len(payload):x}\r\n".encode("ascii")
        self.wfile.write(chunk_hdr + payload + b"\r\n0\r\n\r\n")


class UxMockHandler(BaseHTTPRequestHandler):
    requests_seen = []
    user_prompts = []
    tool_outputs = []

    def log_message(self, fmt, *args):
        print(f"[UxMock] {fmt % args}")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        UxMockHandler.requests_seen.append(raw)
        req = json.loads(raw)
        messages = req.get("messages", [])
        last = messages[-1] if messages else {}
        role = last.get("role", "")

        if role == "user":
            prompt_text = last.get("content", "")
            UxMockHandler.user_prompts.append(prompt_text)
            if prompt_text == "slow stop test":
                for _ in range(30):
                    time.sleep(0.2)
                resp = {
                    "id": "ux-slow",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": "Should not appear if cancelled in time."
                        }
                    }]
                }
            elif len(UxMockHandler.user_prompts) == 1:
                time.sleep(3.5)
                resp = {
                    "id": "ux-1",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": f"Received cursor-edited prompt: `{prompt_text}`."
                        }
                    }]
                }
            else:
                resp = {
                    "id": "ux-2",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": "Running Lua 5.4 in auto-execute mode without confirmation.",
                            "tool_calls": [{
                                "id": "call_ux_lua",
                                "type": "function",
                                "function": {
                                    "name": "lua_exec",
                                    "arguments": json.dumps({"code": "local okm, em = pcall(mem.read, 0xDEAD000000000000, 8) print('LUA_AUTO_OK', 6*7, tostring(3.14)) return {rev=efi.info().uefi_rev, vendor=efi.info().vendor, fault_ok=(not okm), fault_err=tostring(em)}", "read_only": True})
                                }
                            }]
                        }
                    }]
                }
        else:
            UxMockHandler.tool_outputs.append(last.get("content", ""))
            resp = {
                "id": "ux-3",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "## Auto-Execute Verified\nExecuted `lua_exec` directly with no confirmation modal."
                    }
                }]
            }

        payload = json.dumps(resp).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        chunk_hdr = f"{len(payload):x}\r\n".encode("ascii")
        self.wfile.write(chunk_hdr + payload + b"\r\n0\r\n\r\n")


def validate_openai_messages(messages: list[dict]) -> str | None:
    pending_ids: list[str] = []
    seen_ids: set[str] = set()
    for idx, msg in enumerate(messages):
        role = msg.get("role", "")
        if role == "tool":
            if not pending_ids:
                return "Messages with role 'tool' must be a response to a preceding message with 'tool_calls'"
            tc_id = msg.get("tool_call_id", "")
            if tc_id not in pending_ids:
                return f"Unexpected tool_call_id '{tc_id}' at index {idx}"
            seen_ids.add(tc_id)
            if len(seen_ids) == len(pending_ids):
                pending_ids = []
                seen_ids = set()
        else:
            if pending_ids:
                return f"Incomplete tool_calls responses before message index {idx} (role={role})"
            if role == "assistant" and msg.get("tool_calls"):
                pending_ids = [tc.get("id", "") for tc in msg["tool_calls"]]
                seen_ids = set()
    if pending_ids:
        return "Dangling assistant tool_calls without matching tool messages"
    return None


class DiagMockHandler(BaseHTTPRequestHandler):
    requests_seen = []
    responses_sent = 0
    validation_errors = []

    def log_message(self, fmt, *args):
        print(f"[DiagMock] {fmt % args}")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        DiagMockHandler.requests_seen.append(raw)
        req = json.loads(raw)
        messages = req.get("messages", [])
        err = validate_openai_messages(messages)
        if err is not None:
            DiagMockHandler.validation_errors.append(err)
            err_payload = json.dumps({"error": {"message": err}}).encode("utf-8")
            self.send_response(400)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(err_payload)))
            self.end_headers()
            self.wfile.write(err_payload)
            return

        step = len(DiagMockHandler.requests_seen)
        if step == 1:
            tcs = [
                ("call_d_1", "sys_info", {}),
                ("call_d_2", "mem_map", {}),
                ("call_d_3", "acpi_list", {}),
                ("call_d_4", "pci_scan", {}),
                ("call_d_5", "disk_list", {}),
                ("call_d_6", "net_status", {}),
                ("call_d_7", "fs_list", {"path": "\\"}),
                ("call_d_8", "nvram_list", {}),
            ]
            resp = {
                "id": "diag-1",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "Running phase 1 firmware, ACPI, PCIe, disk, and network diagnostics...",
                        "tool_calls": [
                            {"id": tid, "type": "function", "function": {"name": name, "arguments": json.dumps(args)}}
                            for tid, name, args in tcs
                        ]
                    }
                }]
            }
        elif step == 2:
            tcs = [
                ("call_d_9", "msr_read", {"msr": "0x1B"}),
                ("call_d_10", "msr_read", {"msr": "0x10"}),
                ("call_d_11", "cpu_cpuid", {"leaf": 0}),
                ("call_d_12", "cpu_cpuid", {"leaf": "0x80000001"}),
                ("call_d_13", "cmos_read", {"offset": 0, "length": 16}),
                ("call_d_14", "io_read", {"port": "0x80", "width": 8}),
                ("call_d_15", "disk_read_lba", {"disk_index": 0, "lba": 0, "preview_bytes": 64}),
            ]
            resp = {
                "id": "diag-2",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "Collecting CPUID, MSRs, CMOS RTC, and boot sector telemetry...",
                        "tool_calls": [
                            {"id": tid, "type": "function", "function": {"name": name, "arguments": json.dumps(args)}}
                            for tid, name, args in tcs
                        ]
                    }
                }]
            }
        elif step == 3:
            tcs = [
                ("call_d_16", "mem_read", {"address": "0xFEE00020", "width": 32, "count": 2}),
                ("call_d_17", "pci_cfg_read", {"bus": 0, "dev": 0, "func": 0, "offset": 0, "width": 32, "count": 4}),
            ]
            resp = {
                "id": "diag-3",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": None,
                        "tool_calls": [
                            {"id": tid, "type": "function", "function": {"name": name, "arguments": json.dumps(args)}}
                            for tid, name, args in tcs
                        ]
                    }
                }]
            }
        else:
            # Simulate >5s LLM inference latency before flushing HTTP headers,
            # verifying OVMF PcdHttpIoTimeout=120000 and HttpClient timeout resilience.
            time.sleep(8.0)
            tool_msgs = [m for m in messages if m.get("role") == "tool"]
            long_sections = "\n".join([
                f"- **Check {i:02d}**: Verified UEFI subsystem state, registers, and configuration space (`status=OK`, latency={i * 3}ms)."
                for i in range(1, 28)
            ])
            resp = {
                "id": "diag-final",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": (
                            "## System Diagnostic Summary\n"
                            f"- Executed **{len(tool_msgs)} UEFI tool calls** across {step - 1} ReAct rounds (8s delayed response).\n"
                            "- Validated OpenAI `tool_calls` <-> `tool` pairing in every request.\n"
                            "- **Status**: All firmware, CPU, memory, PCIe, disk, and network checks completed.\n\n"
                            "### Detailed Subsystem Telemetry\n"
                            f"{long_sections}"
                        )
                    }
                }],
                "usage": {"total_tokens": 1024}
            }

        payload = json.dumps(resp).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        chunk_hdr = f"{len(payload):x}\r\n".encode("ascii")
        self.wfile.write(chunk_hdr + payload + b"\r\n0\r\n\r\n")


class UxMockHandler(BaseHTTPRequestHandler):
    requests_seen = []
    user_prompts = []
    tool_outputs = []

    def log_message(self, fmt, *args):
        print(f"[UxMock] {fmt % args}")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        UxMockHandler.requests_seen.append(raw)
        req = json.loads(raw)
        messages = req.get("messages", [])
        last = messages[-1] if messages else {}
        role = last.get("role", "")

        if role == "user":
            prompt_text = last.get("content", "")
            UxMockHandler.user_prompts.append(prompt_text)
            if prompt_text == "slow stop test":
                for _ in range(30):
                    time.sleep(0.2)
                resp = {
                    "id": "ux-slow",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": "Should not appear if cancelled in time."
                        }
                    }]
                }
            elif len(UxMockHandler.user_prompts) == 1:
                time.sleep(3.5)
                resp = {
                    "id": "ux-1",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": f"Received cursor-edited prompt: `{prompt_text}`."
                        }
                    }]
                }
            else:
                resp = {
                    "id": "ux-2",
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": "Running Lua 5.4 in auto-execute mode without confirmation.",
                            "tool_calls": [{
                                "id": "call_ux_lua",
                                "type": "function",
                                "function": {
                                    "name": "lua_exec",
                                    "arguments": json.dumps({"code": "local okm, em = pcall(mem.read, 0xDEAD000000000000, 8) print('LUA_AUTO_OK', 6*7, tostring(3.14)) return {rev=efi.info().uefi_rev, vendor=efi.info().vendor, fault_ok=(not okm), fault_err=tostring(em)}", "read_only": True})
                                }
                            }]
                        }
                    }]
                }
        else:
            UxMockHandler.tool_outputs.append(last.get("content", ""))
            resp = {
                "id": "ux-3",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "## Auto-Execute Verified\nExecuted `lua_exec` directly with no confirmation modal."
                    }
                }]
            }

        payload = json.dumps(resp).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        chunk_hdr = f"{len(payload):x}\r\n".encode("ascii")
        self.wfile.write(chunk_hdr + payload + b"\r\n0\r\n\r\n")
        DiagMockHandler.responses_sent += 1


class DsmlNvramMockHandler(BaseHTTPRequestHandler):
    requests_seen = []
    tool_outputs = []
    validation_errors = []
    dropped_once = False

    def log_message(self, fmt, *args):
        print(f"[DsmlMock] {fmt % args}")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        if not DsmlNvramMockHandler.dropped_once:
            DsmlNvramMockHandler.dropped_once = True
            print("[DsmlNvramMock] Simulating premature transport disconnect on first POST attempt...")
            try:
                self.connection.close()
            except OSError:
                pass
            return
        DsmlNvramMockHandler.requests_seen.append(raw)
        req = json.loads(raw)
        messages = req.get("messages", [])
        last = messages[-1] if messages else {}
        role = last.get("role", "")

        if len(DsmlNvramMockHandler.requests_seen) == 1 and role == "user":
            resp = {
                "id": "dsml-1",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": (
                            "Checking firmware NVRAM for TlsCaCertificate.\n"
                            "<｜DSML｜calls>"
                            "<｜DSML｜invoke name=\"nvram_get\">"
                            "<｜DSML｜parameter name=\"name\" string=\"true\">TlsCaCertificate</｜DSML｜parameter>"
                            "</｜DSML｜invoke>"
                            "</｜DSML｜calls>"
                        )
                    }
                }]
            }
        elif len(DsmlNvramMockHandler.requests_seen) == 2:
            if "tools" in req:
                DsmlNvramMockHandler.validation_errors.append("Expected AllowTools=False (no 'tools') on MaxSteps summary request")
            has_orig_user = any(
                m.get("role") == "user" and m.get("content") == "check tls nvram"
                for m in messages
            )
            has_hint = (last.get("role") == "user" and "Maximum tool-call steps reached" in last.get("content", ""))
            if not has_orig_user:
                DsmlNvramMockHandler.validation_errors.append("Original user prompt 'check tls nvram' was wiped before MaxSteps summary!")
            if not has_hint:
                DsmlNvramMockHandler.validation_errors.append(f"Expected SummaryHint at tail on Req 2, got: {last}")
            tool_msg = next((m for m in reversed(messages) if m.get("role") == "tool"), {})
            tool_content = tool_msg.get("content", "")
            DsmlNvramMockHandler.tool_outputs.append(tool_content)
            try:
                parsed = json.loads(tool_content)
            except Exception as e:
                parsed = {}
                DsmlNvramMockHandler.validation_errors.append(f"Invalid JSON tool output: {e}")

            if parsed.get("name") != "TlsCaCertificate":
                DsmlNvramMockHandler.validation_errors.append(f"Unexpected name: {parsed}")
            if not parsed.get("guid"):
                DsmlNvramMockHandler.validation_errors.append(f"Missing guid: {parsed}")
            if parsed.get("size") != 89824:
                DsmlNvramMockHandler.validation_errors.append(f"Unexpected size (want 89824): {parsed}")
            if "error" in parsed:
                DsmlNvramMockHandler.validation_errors.append(f"Tool returned error: {parsed}")

            long_lines = "\n".join(
                [f"- Item {i:02d}: Verified NVRAM variable `TlsCaCertificate` size=89824 bytes cleanly." for i in range(1, 41)]
            )
            resp = {
                "id": "dsml-2",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": (
                            "## DSML & NVRAM Vendor-GUID Report\n"
                            + long_lines
                            + "\n\nSummary complete without raw markup."
                            + "\n<｜DSML｜calls><｜DSML｜invoke name=\"nvram_get\">"
                            + "<｜DSML｜parameter name=\"name\" string=\"true\">ShouldBeStripped</｜DSML｜parameter>"
                            + "</｜DSML｜invoke></｜DSML｜calls>"
                        )
                    }
                }]
            }
        elif len(DsmlNvramMockHandler.requests_seen) == 3:
            has_tool_ctx = any(
                m.get("role") == "tool" and "TlsCaCertificate" in m.get("content", "")
                for m in messages
            )
            has_asst_summary = any(
                m.get("role") == "assistant" and "DSML & NVRAM Vendor-GUID Report" in (m.get("content") or "")
                for m in messages
            )
            if not has_tool_ctx:
                DsmlNvramMockHandler.validation_errors.append("Prior tool output missing in follow-up request!")
            if not has_asst_summary:
                DsmlNvramMockHandler.validation_errors.append("Prior assistant summary missing in follow-up request!")
            resp = {
                "id": "dsml-3",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "Testing fault-safe MSR & memory access.",
                        "tool_calls": [
                            {
                                "id": "call_msr_bad",
                                "type": "function",
                                "function": {"name": "msr_read", "arguments": json.dumps({"msr": "0xDEADBEEF"})}
                            },
                            {
                                "id": "call_msr_hwp",
                                "type": "function",
                                "function": {"name": "msr_read", "arguments": json.dumps({"msr": "0x771"})}
                            },
                            {
                                "id": "call_msr_tsc",
                                "type": "function",
                                "function": {"name": "msr_read", "arguments": json.dumps({"msr": "0x1B"})}
                            },
                            {
                                "id": "call_mem_bad",
                                "type": "function",
                                "function": {"name": "mem_read", "arguments": json.dumps({"address": "0x1234567890ABCDE0", "width": 64})}
                            },
                            {
                                "id": "call_mem_pf",
                                "type": "function",
                                "function": {"name": "mem_read", "arguments": json.dumps({"address": "0xFFFF800012345000", "width": 64})}
                            }
                        ]
                    }
                }]
            }
        else:
            tool_msgs = [m.get("content", "") for m in messages if m.get("role") == "tool"]
            recent_five = tool_msgs[-5:]
            DsmlNvramMockHandler.tool_outputs.extend(recent_five)
            if len(recent_five) != 5:
                DsmlNvramMockHandler.validation_errors.append(f"Expected 5 fault-safe tool outputs, got {len(recent_five)}")
            else:
                r_bad, r_hwp, r_apic, r_mem_gp, r_mem_pf = recent_five
                if ("\"error\"" not in r_bad) and ("\"value\"" not in r_bad):
                    DsmlNvramMockHandler.validation_errors.append(f"msr_read(0xDEADBEEF) unexpected output: {r_bad}")
                if ("HWP" not in r_hwp) and ("#GP" not in r_hwp):
                    DsmlNvramMockHandler.validation_errors.append(f"msr_read(0x771) did not report HWP/#GP: {r_hwp}")
                if ("\"value\"" not in r_apic) or ("0x0000000000000000" in r_apic):
                    DsmlNvramMockHandler.validation_errors.append(f"msr_read(0x1B) expected non-zero APIC_BASE value: {r_apic}")
                if "#GP" not in r_mem_gp:
                    DsmlNvramMockHandler.validation_errors.append(f"mem_read(non-canonical) did not report #GP: {r_mem_gp}")
                if ("#PF" not in r_mem_pf) and ("#GP" not in r_mem_pf):
                    DsmlNvramMockHandler.validation_errors.append(f"mem_read(unmapped) did not report #PF/#GP: {r_mem_pf}")
            resp = {
                "id": "dsml-4",
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "Fault-safe MSR & memory reads verified cleanly."
                    }
                }]
            }

        payload = json.dumps(resp).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


class AgentFeaturesMockHandler(BaseHTTPRequestHandler):
    requests_seen = []
    compact_calls = 0
    saw_compacted_marker = False
    user_prompts = []
    resumed_ctx_seen = False
    bad_utf8_count = 0

    def log_message(self, fmt, *args):
        print(f"[AgentFeatMock] {fmt % args}")

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw_bytes = self.rfile.read(length)
        try:
            raw = raw_bytes.decode("utf-8", errors="strict")
        except UnicodeDecodeError as e:
            AgentFeaturesMockHandler.bad_utf8_count += 1
            err_body = json.dumps({
                "error": {
                    "message": f"Failed to parse the request body as JSON: invalid unicode code point: {e}",
                    "type": "invalid_request_error",
                }
            }).encode("utf-8")
            self.send_response(400)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(err_body)))
            self.end_headers()
            self.wfile.write(err_body)
            return
        AgentFeaturesMockHandler.requests_seen.append(raw)
        req = json.loads(raw)
        messages = req.get("messages", [])
        sys_msg = messages[0].get("content", "") if messages else ""
        last = messages[-1] if messages else {}
        last_content = last.get("content", "") or ""

        if "context compactor" in sys_msg.lower():
            AgentFeaturesMockHandler.compact_calls += 1
            resp = {
                "id": "af-compact",
                "usage": {"total_tokens": 111},
                "choices": [{
                    "index": 0,
                    "message": {
                        "role": "assistant",
                        "content": "Compacted UEFI summary: Turn1 and Turn2 hardware findings preserved cleanly."
                    }
                }]
            }
        else:
            if any("[COMPACTED CONVERSATION CONTEXT]" in (m.get("content") or "") for m in messages):
                AgentFeaturesMockHandler.saw_compacted_marker = True
            AgentFeaturesMockHandler.user_prompts.append(last_content)

            if "after reboot check" in last_content:
                has_restored = any(
                    ("Compacted UEFI summary" in (m.get("content") or ""))
                    or ("Turn3 reply completed" in (m.get("content") or ""))
                    or ("Turn2 analysis" in (m.get("content") or ""))
                    for m in messages
                )
                if has_restored:
                    AgentFeaturesMockHandler.resumed_ctx_seen = True
                resp = {
                    "id": "af-reboot",
                    "usage": {"total_tokens": 50},
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": "After reboot verified with restored NVRAM session."
                        }
                    }]
                }
            elif last_content.strip().lower() == "turn1":
                resp = {
                    "id": "af-1",
                    "usage": {"total_tokens": 1200},
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": "Turn1 analysis: 固件诊断结果" + ("中文测试数据验证" * 200)
                        }
                    }]
                }
            elif last_content.strip().lower() == "turn2":
                resp = {
                    "id": "af-2",
                    "usage": {"total_tokens": 1100},
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": "Turn2 analysis: 寄存器分析" + ("内存页表检查项" * 220)
                        }
                    }]
                }
            else:
                resp = {
                    "id": "af-3",
                    "usage": {"total_tokens": 80},
                    "choices": [{
                        "index": 0,
                        "message": {
                            "role": "assistant",
                            "content": "Turn3 reply completed."
                        }
                    }]
                }

        payload = json.dumps(resp).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def ppm_to_png(ppm_path: str, png_path: str) -> tuple[int, int]:
    with open(ppm_path, "rb") as f:
        data = f.read()
    # Parse P6 header: P6 <ws> width <ws> height <ws> maxval <single ws>
    idx = 0
    tokens = []
    while len(tokens) < 4:
        while idx < len(data) and data[idx] in b" \t\r\n":
            idx += 1
        if data[idx:idx + 1] == b"#":
            while idx < len(data) and data[idx:idx + 1] != b"\n":
                idx += 1
            continue
        start = idx
        while idx < len(data) and data[idx] not in b" \t\r\n":
            idx += 1
        tokens.append(data[start:idx].decode("ascii"))
    if tokens[0] != "P6":
        raise ValueError(f"Unexpected PPM magic: {tokens[0]}")
    width = int(tokens[1])
    height = int(tokens[2])
    rgb = data[idx + 1:]
    stride = width * 3
    raw_rows = bytearray()
    for y in range(height):
        raw_rows.append(0)
        raw_rows.extend(rgb[y * stride:(y + 1) * stride])

    def png_chunk(ctype: bytes, cdata: bytes) -> bytes:
        return (
            struct.pack(">I", len(cdata))
            + ctype
            + cdata
            + struct.pack(">I", zlib.crc32(ctype + cdata) & 0xFFFFFFFF)
        )

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(raw_rows), level=6)
    png_bytes = b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", ihdr) + png_chunk(b"IDAT", idat) + png_chunk(b"IEND", b"")
    with open(png_path, "wb") as f:
        f.write(png_bytes)
    return width, height


def hmp_cmd(sock: socket.socket, cmd: str, wait_sec: float = 0.15):
    try:
        sock.sendall((cmd + "\n").encode("ascii"))
    except OSError:
        return
    time.sleep(wait_sec)
    sock.settimeout(0.2)
    try:
        while True:
            chunk = sock.recv(4096)
            if not chunk:
                break
    except (socket.timeout, OSError):
        pass


CHAR_TO_QEMU_KEY = {
    " ": "spc",
    "/": "slash",
    "\\": "backslash",
    "-": "minus",
    "_": "shift-minus",
    ".": "dot",
    ",": "comma",
    ":": "shift-semicolon",
    "{": "shift-bracket_left",
    "}": "shift-bracket_right",
    '"': "shift-apostrophe",
    "\t": "tab",
    "\n": "ret",
}


def send_text(sock: socket.socket, text: str):
    for ch in text:
        if "a" <= ch <= "z" or "0" <= ch <= "9":
            k = ch
        elif "A" <= ch <= "Z":
            k = "shift-" + ch.lower()
        elif ch in CHAR_TO_QEMU_KEY:
            k = CHAR_TO_QEMU_KEY[ch]
        else:
            continue
        hmp_cmd(sock, f"sendkey {k}", 0.04)


def ppm_patch_bytes(ppm_path: str, cx: int, cy: int, half: int = 24) -> bytes:
    with open(ppm_path, "rb") as f:
        data = f.read()
    idx = 0
    tokens = []
    while len(tokens) < 4:
        while idx < len(data) and data[idx] in b" \t\r\n":
            idx += 1
        if data[idx:idx + 1] == b"#":
            while idx < len(data) and data[idx:idx + 1] != b"\n":
                idx += 1
            continue
        start = idx
        while idx < len(data) and data[idx] not in b" \t\r\n":
            idx += 1
        tokens.append(data[start:idx].decode("ascii"))
    width = int(tokens[1])
    height = int(tokens[2])
    rgb = data[idx + 1:]
    out = bytearray()
    for y in range(max(0, cy - half), min(height, cy + half)):
        row_off = y * width * 3
        x0 = max(0, cx - half) * 3
        x1 = min(width, cx + half) * 3
        out.extend(rgb[row_off + x0:row_off + x1])
    return bytes(out)


def capture_shot_dims(sock: socket.socket, name: str, keep_ppm: bool = False) -> tuple[str, int, int]:
    ppm_path = os.path.join(LOG_DIR, f"{name}.ppm")
    png_path = os.path.join(LOG_DIR, f"{name}.png")
    hmp_cmd(sock, f"screendump {ppm_path}", 0.5)
    for _ in range(20):
        if os.path.exists(ppm_path) and os.path.getsize(ppm_path) > 1024:
            break
        time.sleep(0.2)
    w, h = ppm_to_png(ppm_path, png_path)
    if not keep_ppm:
        os.remove(ppm_path)
    print(f"[Shot] {png_path} ({w}x{h})")
    return png_path, w, h


def capture_shot(sock: socket.socket, name: str) -> str:
    png_path, _, _ = capture_shot_dims(sock, name)
    return png_path


def qmp_cmd(qmp_sock: socket.socket, obj: dict) -> str:
    qmp_sock.sendall((json.dumps(obj) + "\n").encode("utf-8"))
    time.sleep(0.06)
    qmp_sock.settimeout(0.3)
    out = b""
    try:
        while True:
            chunk = qmp_sock.recv(4096)
            if not chunk:
                break
            out += chunk
            if b"\n" in out:
                break
    except (socket.timeout, OSError):
        pass
    return out.decode("utf-8", errors="replace")


def qmp_mouse_move(qmp_sock: socket.socket, px: int, py: int, w: int, h: int):
    qx = max(0, min(32767, int(px * 32767 / max(1, w - 1))))
    qy = max(0, min(32767, int(py * 32767 / max(1, h - 1))))
    qmp_cmd(qmp_sock, {
        "execute": "input-send-event",
        "arguments": {
            "events": [
                {"type": "abs", "data": {"axis": "x", "value": qx}},
                {"type": "abs", "data": {"axis": "y", "value": qy}},
            ]
        },
    })
    time.sleep(0.15)


def qmp_mouse_click(qmp_sock: socket.socket, px: int, py: int, w: int, h: int):
    qmp_mouse_move(qmp_sock, px, py, w, h)
    qmp_cmd(qmp_sock, {
        "execute": "input-send-event",
        "arguments": {"events": [{"type": "btn", "data": {"button": "left", "down": True}}]},
    })
    time.sleep(0.12)
    qmp_cmd(qmp_sock, {
        "execute": "input-send-event",
        "arguments": {"events": [{"type": "btn", "data": {"button": "left", "down": False}}]},
    })
    time.sleep(0.25)


def qmp_mouse_wheel(qmp_sock: socket.socket, button: str, steps: int = 3):
    for _ in range(steps):
        qmp_cmd(qmp_sock, {
            "execute": "input-send-event",
            "arguments": {"events": [{"type": "btn", "data": {"button": button, "down": True}}]},
        })
        time.sleep(0.05)
        qmp_cmd(qmp_sock, {
            "execute": "input-send-event",
            "arguments": {"events": [{"type": "btn", "data": {"button": button, "down": False}}]},
        })
        time.sleep(0.1)


class FullSuiteMockHandler(BaseHTTPRequestHandler):
    requests_seen = []
    proxy_headers_seen = []
    saw_rules_marker = False
    saw_stream_req = False
    saw_max_tokens = False
    saw_repeat_req = False
    loop_guard_seen = False
    sse_step = 0
    loop_step = 0

    def log_message(self, fmt, *args):
        print(f"[FullSuiteMock] {fmt % args}")

    def _send_sse(self, events):
        try:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for ev in events:
                raw = (f"data: {json.dumps(ev)}\n\n" if isinstance(ev, dict) else f"data: {ev}\n\n").encode("utf-8")
                self.wfile.write(f"{len(raw):x}\r\n".encode("ascii") + raw + b"\r\n")
                self.wfile.flush()
                time.sleep(0.03)
            self.wfile.write(b"0\r\n\r\n")
            self.wfile.flush()
        except (BrokenPipeError, ConnectionAbortedError, ConnectionResetError, OSError):
            return

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        orig_url = self.headers.get("X-Original-Url", "")
        if orig_url:
            FullSuiteMockHandler.proxy_headers_seen.append(orig_url)
        FullSuiteMockHandler.requests_seen.append(raw)
        req = json.loads(raw)
        if req.get("stream") is True:
            FullSuiteMockHandler.saw_stream_req = True
        if req.get("max_tokens") in (4096, 8192):
            FullSuiteMockHandler.saw_max_tokens = True
        msgs = req.get("messages", [])
        sys_text = msgs[0].get("content", "") if msgs else ""
        if "FULL_SUITE_RULE_MARKER" in sys_text:
            FullSuiteMockHandler.saw_rules_marker = True
        last = msgs[-1] if msgs else {}
        role = last.get("role", "")
        content = (last.get("content") or "")

        if role == "tool" and "LOOP_GUARD" in content:
            FullSuiteMockHandler.loop_guard_seen = True

        # Ping check from /testapi
        if content == "ping" and not req.get("stream"):
            payload = json.dumps({
                "id": "ping-1",
                "choices": [{"index": 0, "message": {"role": "assistant", "content": "pong"}}],
                "usage": {"total_tokens": 2}
            }).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return

        # Repetition guard test prompt (streams identical 220+ byte Chinese paragraph 8x)
        if role == "user" and "repeat loop test" in content.lower():
            FullSuiteMockHandler.saw_repeat_req = True
            para = (
                "让我重新审视目标：把33694字节BMP图片写入ESP分区。可用工具包括fs_write、nvram_set与dmpstore。"
                "如果使用dmem导出内存文本，再转换格式会非常低效且无法直接还原原始二进制字节内容。"
            )
            events = [{"choices": [{"delta": {"content": para}}]} for _ in range(8)]
            events.append({"usage": {"total_tokens": 99}, "choices": [{"delta": {}}]})
            events.append("[DONE]")
            self._send_sse(events)
            return

        # Loop guard test prompt
        if any(m.get("role") == "user" and "loop test" in (m.get("content") or "").lower() for m in msgs):
            if FullSuiteMockHandler.loop_guard_seen:
                self._send_sse([
                    {"choices": [{"delta": {"content": "Loop guard worked! Stopped repeating."}}]},
                    {"usage": {"total_tokens": 10}, "choices": [{"delta": {}}]},
                    "[DONE]",
                ])
                return
            self._send_sse([
                {"choices": [{"delta": {"tool_calls": [{"index": 0, "id": f"loop_{FullSuiteMockHandler.loop_step}", "function": {"name": "mem_read", "arguments": ""}}]}}]},
                {"choices": [{"delta": {"tool_calls": [{"index": 0, "function": {"arguments": "{\"address\":\"0x0\"}"}}]}}]},
                "[DONE]",
            ])
            FullSuiteMockHandler.loop_step += 1
            return

        # Default SSE streaming + reasoning_content + tool_call delta test
        if role == "user" and "stream test" in content.lower():
            self._send_sse([
                {"choices": [{"delta": {"reasoning_content": "Step 1: Checking ACPI & SMBIOS.\n"}}]},
                {"choices": [{"delta": {"reasoning_content": "Step 2: Using plan_update & memory_save.\n"}}]},
                {"choices": [{"delta": {"content": "Streaming "}}]},
                {"choices": [{"delta": {"content": "reply "}}]},
                {"choices": [{"delta": {"tool_calls": [{"index": 0, "id": "call_plan_1", "function": {"name": "plan_update", "arguments": "{\"action\":\"add\","}}]}}]},
                {"choices": [{"delta": {"tool_calls": [{"index": 0, "function": {"arguments": "\"title\":\"Inspect ACPI\",\"status\":\"in_progress\"}"}}]}}]},
                "[DONE]",
            ])
            return

        self._send_sse([
            {"choices": [{"delta": {"content": "SSE_FINAL_OK"}}]},
            {"usage": {"total_tokens": 42}, "choices": [{"delta": {}}]},
            "[DONE]",
        ])


def stage_esp(mode: str, https_url: str):
    run_qemu_ps1 = os.path.join(SCRIPT_DIR, "run_qemu.ps1")
    cmd = [
        "powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
        "-File", run_qemu_ps1, "-Target", "RELEASE", "-StageOnly",
    ]
    if mode in ("mock", "pretty", "diag", "shell_ui", "ux_controls", "usb_net", "dsml_nvram", "agent_features", "full_suite"):
        cmd.append("-UseMockConfig")
    subprocess.run(cmd, check=True)

    ini_path = os.path.join(ESP_DIR, "EFI", "AiAgent", "agent.ini")
    if mode == "full_suite" and os.path.exists(ini_path):
        with open(ini_path, "w", encoding="utf-8") as f:
            f.write(
                "[llm]\n"
                "api_url = http://nonexistent.invalid/v1/chat/completions\n"
                "model = full-suite-sse\n"
                "api_key =\n"
                "[security]\n"
                "ca_cert_path = \\EFI\\AiAgent\\cacerts.esl\n"
                "tls_verify = false\n"
                "read_only = false\n"
                "allow_tools = lua_ro\n"
                "ask_tools = nvram_set\n"
                "[agent]\n"
                "timeout_sec = 30\n"
                "max_steps = 8\n"
                "stream = true\n"
                "[network]\n"
                "http_proxy = http://10.0.2.2:18080\n"
            )
        rules_path = os.path.join(ESP_DIR, "EFI", "AiAgent", "rules.md")
        with open(rules_path, "w", encoding="utf-8") as f:
            f.write("Always cite exact addresses. FULL_SUITE_RULE_MARKER\n")
        with open(os.path.join(ESP_DIR, "EFI", "AiAgent", "lua_t1.lua"), "w", encoding="utf-8") as f:
            f.write(
                'local okw, ew = pcall(fs.write, "\\\\EFI\\\\AiAgent\\\\should_block.txt", "x")\n'
                'local f = efi.acpi_table("FACP")\n'
                'local sig, len = string.unpack("<c4I4", f)\n'
                'local okm, em = pcall(mem.read, 0xDEAD000000000000, 8)\n'
                'print("T1", tostring(3.14), tostring(-123.45), sig, len, not okm, not okw)\n'
                'return {ro_blocked=(not okw), fault_safe=(not okm), sig=sig, len=len, pi=tostring(3.14)}\n'
            )
        with open(os.path.join(ESP_DIR, "EFI", "AiAgent", "lua_t2.lua"), "w", encoding="utf-8") as f:
            f.write(
                'local lines = {}\n'
                'local function chk(k, cond, msg) lines[#lines+1] = k .. "=" .. (cond and "PASS" or "FAIL") .. ":" .. tostring(msg or "") end\n'
                'chk("fmt_pi", tostring(3.14) == "3.14", tostring(3.14))\n'
                'chk("fmt_zero", tostring(0.0) == "0.0", tostring(0.0))\n'
                'chk("fmt_neg", tostring(-123.45) == "-123.45", tostring(-123.45))\n'
                'chk("fmt_hex64", string.format("0x%016X", -1) == "0xFFFFFFFFFFFFFFFF", string.format("0x%016X", -1))\n'
                'local d = string.char(0x42, 0x4D, 0, 1, 2, 0)\n'
                'fs.write("\\\\EFI\\\\AiAgent\\\\lua_bin.dat", d)\n'
                'local r = fs.read("\\\\EFI\\\\AiAgent\\\\lua_bin.dat")\n'
                'fs.copy("\\\\EFI\\\\AiAgent\\\\lua_bin.dat", "\\\\EFI\\\\AiAgent\\\\lua_bin2.dat")\n'
                'local st = fs.stat("\\\\EFI\\\\AiAgent\\\\lua_bin2.dat")\n'
                'fs.delete("\\\\EFI\\\\AiAgent\\\\lua_bin2.dat")\n'
                'chk("fs_bin", r == d and #r == 6 and st.exists and st.size == 6, #r)\n'
                'chk("fs_vols", #fs.volumes() >= 1, #fs.volumes())\n'
                'local f = efi.acpi_table("FACP")\n'
                'local sig, len = string.unpack("<c4I4", f)\n'
                'chk("acpi_facp", sig == "FACP" and len >= 116, tostring(sig) .. "," .. tostring(len))\n'
                'local okm, em = pcall(mem.read, 0xDEAD000000000000, 8)\n'
                'chk("mem_fault", not okm, tostring(em))\n'
                'local c = hw.cpuid(0)\n'
                'chk("cpuid", c.eax >= 1, c.eax)\n'
                'local h = efi.handles("gop")\n'
                'local p = (#h >= 1) and efi.protocols(h[1].handle) or {}\n'
                'chk("handles", #h >= 1 and #p >= 1, #h .. "/" .. #p)\n'
                'local g = gop.info()\n'
                'chk("gop", g ~= nil and g.width >= 640, g and g.width or 0)\n'
                'local si = uefi.call("sys_info")\n'
                'chk("uefi_call", si.uefi_revision ~= nil, si.uefi_revision)\n'
                'local b = string.char(0xDE, 0xAD, 0, 0xBE, 0xEF)\n'
                'local g = "4B7E91C2-3A8F-4D1E-892C-1A6F7B8C9D0E"\n'
                'efi.nvram_set("LuaTestVar", b, g, 6)\n'
                'local nb = efi.nvram_get("LuaTestVar", g)\n'
                'efi.nvram_set("LuaTestVar", nil, g)\n'
                'local nb2 = efi.nvram_get("LuaTestVar", g)\n'
                'chk("nvram_bin", nb == b and nb2 == nil, nb and #nb or -1)\n'
                'fs.write("\\\\EFI\\\\AiAgent\\\\lua_e2e.txt", table.concat(lines, "\\n") .. "\\n")\n'
                'return table.concat(lines, ";")\n'
            )
        with open(os.path.join(ESP_DIR, "EFI", "AiAgent", "lua_t3.lua"), "w", encoding="utf-8") as f:
            f.write('while true do end\n')
    if mode == "agent_features" and os.path.exists(ini_path):
        with open(ini_path, "r", encoding="utf-8") as f:
            ini_text = f.read()
        ini_text += "\ncontext_kb = 8\nauto_compact = true\n"
        with open(ini_path, "w", encoding="utf-8") as f:
            f.write(ini_text)
    if mode == "dsml_nvram" and os.path.exists(ini_path):
        with open(ini_path, "r", encoding="utf-8") as f:
            ini_text = f.read()
        ini_text = ini_text.replace("max_steps = 8", "max_steps = 1")
        with open(ini_path, "w", encoding="utf-8") as f:
            f.write(ini_text)
    if mode == "https":
        with open(ini_path, "w", encoding="utf-8") as f:
            f.write(
                "[llm]\n"
                f"api_url = {https_url}\n"
                "model = deepseek-chat\n"
                "api_key = sk-invalid-test-key-for-tls-verification\n"
                "[security]\n"
                "ca_cert_path = \\EFI\\AiAgent\\cacerts.esl\n"
                "tls_verify = true\n"
                "read_only = false\n"
                "[agent]\n"
                "timeout_sec = 30\n"
                "max_steps = 4\n"
            )


def run_test(mode: str, https_url: str):
    os.makedirs(LOG_DIR, exist_ok=True)
    ini_path = os.path.join(ESP_DIR, "EFI", "AiAgent", "agent.ini")
    saved_ini = None
    if os.path.exists(ini_path):
        with open(ini_path, "rb") as f:
            saved_ini = f.read()

    srv = None
    proc = None
    sock = None
    serial_log = os.path.join(LOG_DIR, f"qemu-serial-{mode}.log")
    try:
        stage_esp(mode, https_url)

        vars_run = os.path.join(ESP_DIR, "OVMF_VARS_RUN.fd")
        shutil.copy2(OVMF_VARS, vars_run)
        if os.path.exists(serial_log):
            os.remove(serial_log)

        if mode in ("mock", "usb_net"):
            RecordingMockHandler.requests_seen.clear()
            srv = HTTPServer(("127.0.0.1", 8080), RecordingMockHandler)
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            print(f"[Runner] Mock LLM server started on 127.0.0.1:8080 ({mode})")
        elif mode == "pretty":
            PrettyMockHandler.requests_seen.clear()
            srv = HTTPServer(("127.0.0.1", 8080), PrettyMockHandler)
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            print("[Runner] PrettyMock LLM server started on 127.0.0.1:8080")
        elif mode == "diag":
            DiagMockHandler.requests_seen.clear()
            DiagMockHandler.responses_sent = 0
            DiagMockHandler.validation_errors.clear()
            srv = HTTPServer(("127.0.0.1", 8080), DiagMockHandler)
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            print("[Runner] DiagMock LLM server started on 127.0.0.1:8080")
        elif mode == "shell_ui":
            ShellMockHandler.requests_seen.clear()
            ShellMockHandler.tool_outputs.clear()
            srv = HTTPServer(("127.0.0.1", 8080), ShellMockHandler)
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            print("[Runner] ShellMock LLM server started on 127.0.0.1:8080")
        elif mode == "ux_controls":
            UxMockHandler.requests_seen.clear()
            UxMockHandler.user_prompts.clear()
            UxMockHandler.tool_outputs.clear()
            srv = HTTPServer(("127.0.0.1", 8080), UxMockHandler)
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            print("[Runner] UxMock LLM server started on 127.0.0.1:8080")
        elif mode == "dsml_nvram":
            DsmlNvramMockHandler.requests_seen.clear()
            DsmlNvramMockHandler.tool_outputs.clear()
            DsmlNvramMockHandler.validation_errors.clear()
            DsmlNvramMockHandler.dropped_once = False
            srv = HTTPServer(("127.0.0.1", 8080), DsmlNvramMockHandler)
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            print("[Runner] DsmlNvramMock LLM server started on 127.0.0.1:8080")
        elif mode == "agent_features":
            AgentFeaturesMockHandler.requests_seen.clear()
            AgentFeaturesMockHandler.compact_calls = 0
            AgentFeaturesMockHandler.saw_compacted_marker = False
            AgentFeaturesMockHandler.user_prompts.clear()
            AgentFeaturesMockHandler.resumed_ctx_seen = False
            AgentFeaturesMockHandler.bad_utf8_count = 0
            srv = HTTPServer(("127.0.0.1", 8080), AgentFeaturesMockHandler)
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            print("[Runner] AgentFeaturesMock LLM server started on 127.0.0.1:8080")
        elif mode == "full_suite":
            FullSuiteMockHandler.requests_seen.clear()
            FullSuiteMockHandler.proxy_headers_seen.clear()
            FullSuiteMockHandler.saw_rules_marker = False
            FullSuiteMockHandler.saw_stream_req = False
            FullSuiteMockHandler.saw_max_tokens = False
            FullSuiteMockHandler.saw_repeat_req = False
            FullSuiteMockHandler.loop_guard_seen = False
            FullSuiteMockHandler.loop_step = 0
            srv = HTTPServer(("127.0.0.1", 18080), FullSuiteMockHandler)
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            print("[Runner] FullSuiteMock proxy+SSE server started on 127.0.0.1:18080")

        debug_log = os.path.join(LOG_DIR, f"ovmf-debug-{mode}.log")
        if os.path.exists(debug_log):
            os.remove(debug_log)

        net_dev_arg = "usb-net,netdev=net0" if mode == "usb_net" else "virtio-net-pci,netdev=net0"
        qemu_cmd = [
            QEMU_EXE,
            "-machine", "q35",
            "-cpu", "max",
            "-m", "1024",
            "-vga", "std",
            "-display", "none",
            "-rtc", "base=utc",
            "-device", "virtio-rng-pci",
            "-device", "qemu-xhci",
            "-device", "usb-tablet",
            "-drive", f"if=pflash,format=raw,readonly=on,file={OVMF_CODE}",
            "-drive", f"if=pflash,format=raw,file={vars_run}",
            "-drive", f"format=raw,file=fat:rw:{ESP_DIR}",
            "-netdev", "user,id=net0",
            "-device", net_dev_arg,
            "-serial", f"file:{serial_log}",
            "-debugcon", f"file:{debug_log}",
            "-global", "isa-debugcon.iobase=0x402",
            "-monitor", "tcp:127.0.0.1:4444,server,nowait",
            "-qmp", "tcp:127.0.0.1:4445,server,nowait",
        ]

        print(f"[Runner] Starting QEMU ({mode} mode)...")
        proc = subprocess.Popen(qemu_cmd)

        # Connect to HMP monitor
        for _ in range(30):
            try:
                sock = socket.create_connection(("127.0.0.1", 4444), timeout=2.0)
                break
            except OSError:
                time.sleep(0.25)
        if sock is None:
            raise RuntimeError("Failed to connect to QEMU monitor on 127.0.0.1:4444")

        qmp_sock = None
        for _ in range(30):
            try:
                qmp_sock = socket.create_connection(("127.0.0.1", 4445), timeout=2.0)
                qmp_sock.settimeout(0.5)
                _ = qmp_sock.recv(4096)
                qmp_cmd(qmp_sock, {"execute": "qmp_capabilities"})
                break
            except OSError:
                time.sleep(0.25)

        # Drain banner
        hmp_cmd(sock, "", 0.3)

        # Wait for OVMF BDS + DHCP + UefiAiAgent startup
        print("[Runner] Waiting 12s for OVMF + UefiAiAgent boot...")
        time.sleep(12.0)

        if mode == "mock":
            capture_shot(sock, "shot_01_boot")

            print("[Runner] Sending /run sys_info ...")
            send_text(sock, "/run sys_info\n")
            time.sleep(1.5)
            capture_shot(sock, "shot_02_sysinfo")

            print("[Runner] Sending /net ...")
            send_text(sock, "/net\n")
            time.sleep(1.5)
            capture_shot(sock, "shot_03_net")

            print("[Runner] Sending prompt: check hardware and write report ...")
            send_text(sock, "check hardware and write report\n")
            # Wait for 2 HTTP mock rounds (sys_info -> fs_write confirmation modal)
            for _ in range(40):
                if len(RecordingMockHandler.requests_seen) >= 2:
                    break
                time.sleep(0.5)
            time.sleep(1.5)
            capture_shot(sock, "shot_04_confirm_modal")

            print("[Runner] Approving Safety Gate with 'y' ...")
            send_text(sock, "y")
            for _ in range(40):
                if len(RecordingMockHandler.requests_seen) >= 3:
                    break
                time.sleep(0.5)
            time.sleep(2.0)
            capture_shot(sock, "shot_05_final")

            print("[Runner] Sending /quit ...")
            send_text(sock, "/quit\n")
            time.sleep(1.0)
            print(f"[Runner] Mock requests handled: {len(RecordingMockHandler.requests_seen)}")
        elif mode == "pretty":
            print("[Runner] Sending prompt: get volume info ...")
            send_text(sock, "get volume info\n")
            for _ in range(40):
                if len(PrettyMockHandler.requests_seen) >= 2:
                    break
                time.sleep(0.5)
            time.sleep(2.0)
            capture_shot(sock, "shot_pretty_01_bottom")

            print("[Runner] Scrolling up to inspect pretty tool cards ...")
            for _ in range(4):
                hmp_cmd(sock, "sendkey pgup", 0.35)
            time.sleep(0.6)
            capture_shot(sock, "shot_pretty_02_tools")

            print("[Runner] Switching to Dark theme via /theme ...")
            send_text(sock, "/theme\n")
            time.sleep(1.2)
            capture_shot(sock, "shot_pretty_03_dark")

            send_text(sock, "/quit\n")
            time.sleep(1.0)
            print(f"[Runner] PrettyMock requests handled: {len(PrettyMockHandler.requests_seen)}")
        elif mode == "diag":
            print("[Runner] Sending prompt: diagnostic this system ...")
            send_text(sock, "diagnostic this system\n")
            for _ in range(80):
                if DiagMockHandler.responses_sent >= 4:
                    break
                time.sleep(0.5)
            time.sleep(2.0)
            capture_shot(sock, "shot_diag_01")

            send_text(sock, "/quit\n")
            time.sleep(1.0)
            print(f"[Runner] DiagMock requests handled: {len(DiagMockHandler.requests_seen)}, validation_errors={DiagMockHandler.validation_errors}")
            if DiagMockHandler.validation_errors:
                raise RuntimeError(f"OpenAI message validation failed: {DiagMockHandler.validation_errors}")
            if len(DiagMockHandler.requests_seen) < 4:
                raise RuntimeError(f"Expected 4 diag rounds, got {len(DiagMockHandler.requests_seen)}")
        elif mode == "hwtools":
            hw_cmds = [
                '/run io_read {"port":"0x80","width":8}\n',
                '/run cmos_read {"offset":0,"length":16}\n',
                '/run cpu_cpuid {"leaf":0}\n',
                '/run msr_read {"msr":"0x1B"}\n',
                '/run pci_cfg_read {"bus":0,"dev":0,"func":0,"offset":0,"width":32,"count":4}\n',
                '/run mem_read {"address":"0xFEE00020","width":32,"count":2}\n',
                '/run disk_list\n',
            ]
            for c in hw_cmds:
                print(f"[Runner] {c.strip()}")
                send_text(sock, c)
                time.sleep(0.8)
            capture_shot(sock, "shot_hw_01")

            print('[Runner] /run io_write {"port":"0x80","width":8,"value":"0x42"}')
            send_text(sock, '/run io_write {"port":"0x80","width":8,"value":"0x42"}\n')
            time.sleep(1.0)
            capture_shot(sock, "shot_hw_02_modal")
            send_text(sock, "y")
            time.sleep(0.8)

            print('[Runner] /run nvram_set {"name":"AiTest","hex_data":"DEADBEEF"}')
            send_text(sock, '/run nvram_set {"name":"AiTest","hex_data":"DEADBEEF"}\n')
            time.sleep(1.0)
            send_text(sock, "y")
            time.sleep(0.8)
            capture_shot(sock, "shot_hw_03_final")

            send_text(sock, "/quit\n")
            time.sleep(1.0)
        elif mode == "ime_mouse":
            _, w, h = capture_shot_dims(sock, "shot_ime_01_boot")
            if qmp_sock is None:
                raise RuntimeError("QMP socket not connected for ime_mouse test")

            # 1. Click status bar IME toggle ("输入:EN" -> "拼音:中文") using real USB tablet mouse movement + click
            ime_x = 450
            ime_y = h - 13
            print(f"[Runner] Clicking IME toggle at ({ime_x}, {ime_y}) on {w}x{h} ...")
            qmp_mouse_click(qmp_sock, ime_x, ime_y, w, h)
            time.sleep(0.4)

            # 2. Type pinyin 'xitong' -> floating candidate bar appears
            print("[Runner] Typing pinyin 'xitong' ...")
            send_text(sock, "xitong")
            time.sleep(0.6)
            capture_shot(sock, "shot_ime_candidates")

            # 3. Mouse click first candidate ("1.系统") in the popup bar
            side_w = 236 if w >= 900 else 200
            col_w = min(780, w - side_w - 48)
            col_x = side_w + (w - side_w - col_w) // 2
            cand1_x = col_x + 36
            cand1_y = h - 26 - 104 + 6 - 8 - 20
            print(f"[Runner] Clicking candidate #1 at ({cand1_x}, {cand1_y}) ...")
            qmp_mouse_click(qmp_sock, cand1_x, cand1_y, w, h)
            time.sleep(0.4)

            # 4. Type 'zhenduan' + Space to commit '诊断'
            print("[Runner] Typing pinyin 'zhenduan ' ...")
            send_text(sock, "zhenduan ")
            time.sleep(0.5)

            # 5. Move mouse & click top-right '深色' button to verify mouse click switches theme
            dark_x = w - 12 - 50 - 4 - 26
            dark_y = 21
            print(f"[Runner] Clicking theme button at ({dark_x}, {dark_y}) ...")
            qmp_mouse_click(qmp_sock, dark_x, dark_y, w, h)
            time.sleep(0.5)
            capture_shot(sock, "shot_ime_mouse_final")

            # Cleanup & quit
            hmp_cmd(sock, "sendkey esc", 0.2)
            send_text(sock, "/quit\n")
            time.sleep(1.0)
            qmp_sock.close()
        elif mode == "shell_ui":
            if qmp_sock is None:
                raise RuntimeError("QMP socket not connected for shell_ui test")
            _, w, h = capture_shot_dims(sock, "shot_shell_00_boot")

            print("[Runner] Running /sh ver ...")
            send_text(sock, "/sh ver\n")
            time.sleep(2.5)

            print("[Runner] Running /sh ls fs0:\\EFI\\AiAgent ...")
            send_text(sock, "/sh ls fs0:")
            hmp_cmd(sock, "sendkey backslash", 0.05)
            send_text(sock, "EFI")
            hmp_cmd(sock, "sendkey backslash", 0.05)
            send_text(sock, "AiAgent\n")
            time.sleep(2.5)

            print("[Runner] Running /sh map -s ...")
            send_text(sock, "/sh map -s\n")
            time.sleep(2.5)

            print("[Runner] Running /sh dmpstore -all ...")
            send_text(sock, "/sh dmpstore -all\n")
            time.sleep(3.5)

            print("[Runner] Running /sh ver after dmpstore -all to verify responsiveness ...")
            send_text(sock, "/sh ver\n")
            time.sleep(2.5)

            print("[Runner] Triggering AI shell_exec dmpstore -all tool call ...")
            send_text(sock, "dump all nvram vars via dmpstore\n")
            for _ in range(30):
                if len(ShellMockHandler.requests_seen) >= 1:
                    break
                time.sleep(0.4)
            time.sleep(1.2)
            print("[Runner] Approving Safety Gate with 'y' ...")
            send_text(sock, "y")
            for _ in range(60):
                if len(ShellMockHandler.requests_seen) >= 3:
                    break
                time.sleep(0.5)
            time.sleep(2.0)

            capture_shot(sock, "shot_shell_01_bottom")

            print("[Runner] Testing wheel-up scrolling UP ...")
            qmp_mouse_move(qmp_sock, w // 2, h // 2, w, h)
            qmp_mouse_wheel(qmp_sock, "wheel-up", steps=4)
            time.sleep(0.6)
            capture_shot(sock, "shot_shell_02_wheelup")

            print("[Runner] Testing wheel-down scrolling DOWN ...")
            qmp_mouse_wheel(qmp_sock, "wheel-down", steps=4)
            time.sleep(0.6)
            capture_shot(sock, "shot_shell_03_wheeldown")

            send_text(sock, "/quit\n")
            time.sleep(1.0)
            qmp_sock.close()

            print(f"[Runner] ShellMock tool_outputs={ShellMockHandler.tool_outputs}")
            if len(ShellMockHandler.tool_outputs) < 2:
                raise RuntimeError(f"Expected 2 tool outputs, got {len(ShellMockHandler.tool_outputs)}")
            dmp_res = json.loads(ShellMockHandler.tool_outputs[0])
            if dmp_res.get("status") != "Success" or not dmp_res.get("truncated"):
                raise RuntimeError(f"Unexpected dmpstore -all result: {dmp_res}")
            if not dmp_res.get("output"):
                raise RuntimeError(f"Empty dmpstore -all output: {dmp_res}")
            fs_res = json.loads(ShellMockHandler.tool_outputs[1])
            if "error" in fs_res or "UefiAiAgent.efi" not in fs_res.get("content", ""):
                raise RuntimeError(f"Unexpected fs_read fs0: result: {fs_res}")
        elif mode == "ux_controls":
            if qmp_sock is None:
                raise RuntimeError("QMP socket not connected for ux_controls test")
            _, w, h = capture_shot_dims(sock, "shot_ux_00_boot")

            print("[Runner] Testing input cursor editing (Left/Right/Home/End/Backspace/Delete) ...")
            send_text(sock, "acdf")
            hmp_cmd(sock, "sendkey left", 0.06)
            hmp_cmd(sock, "sendkey left", 0.06)
            send_text(sock, "X")
            hmp_cmd(sock, "sendkey home", 0.06)
            send_text(sock, "0")
            hmp_cmd(sock, "sendkey right", 0.06)
            hmp_cmd(sock, "sendkey backspace", 0.06)
            hmp_cmd(sock, "sendkey delete", 0.06)
            hmp_cmd(sock, "sendkey end", 0.06)
            send_text(sock, "9")
            hmp_cmd(sock, "sendkey left", 0.06)
            hmp_cmd(sock, "sendkey left", 0.06)
            capture_shot(sock, "shot_ux_01_cursor")
            send_text(sock, "\n")

            print("[Runner] Moving mouse during Waiting for AI response...")
            time.sleep(1.0)
            qmp_mouse_move(qmp_sock, 900, 300, w, h)
            time.sleep(0.25)
            capture_shot_dims(sock, "shot_ux_02_busy_mouse1", keep_ppm=True)
            qmp_mouse_move(qmp_sock, 1200, 500, w, h)
            time.sleep(0.25)
            capture_shot_dims(sock, "shot_ux_03_busy_mouse2", keep_ppm=True)

            ppm1 = os.path.join(LOG_DIR, "shot_ux_02_busy_mouse1.ppm")
            ppm2 = os.path.join(LOG_DIR, "shot_ux_03_busy_mouse2.ppm")
            diff1 = (ppm_patch_bytes(ppm1, 900, 300) != ppm_patch_bytes(ppm2, 900, 300))
            diff2 = (ppm_patch_bytes(ppm1, 1200, 500) != ppm_patch_bytes(ppm2, 1200, 500))
            os.remove(ppm1)
            os.remove(ppm2)
            print(f"[Runner] Busy mouse cursor patch changed: at(900,300)={diff1}, at(1200,500)={diff2}")
            if not (diff1 and diff2):
                raise RuntimeError("Mouse cursor did not move visually while waiting for AI response!")

            for _ in range(30):
                if len(UxMockHandler.requests_seen) >= 1 and len(UxMockHandler.user_prompts) >= 1:
                    break
                time.sleep(0.3)
            time.sleep(3.5)

            side_w = 236 if w >= 900 else 200
            col_w = min(780, w - side_w - 48)
            col_x = side_w + (w - side_w - col_w) // 2
            card_y = h - 26 - 104 + 6
            ctrl_cy = card_y + 88 - 23
            pol_x = col_x + 48
            stop_x = col_x + col_w - 27
            stop_y = card_y + 88 - 25

            print(f"[Runner] Clicking execution policy toggle ('直接执行') at ({pol_x}, {ctrl_cy}) ...")
            qmp_mouse_click(qmp_sock, pol_x, ctrl_cy, w, h)
            time.sleep(0.5)
            capture_shot(sock, "shot_ux_04_auto_enabled")

            print("[Runner] Sending 'run ver auto' WITHOUT pressing 'y' ...")
            send_text(sock, "run ver auto\n")
            for _ in range(40):
                if len(UxMockHandler.requests_seen) >= 3:
                    break
                time.sleep(0.4)
            time.sleep(1.5)
            capture_shot(sock, "shot_ux_05_auto_ran")

            print(f"[Runner] Clicking execution policy toggle back ('询问确认') at ({pol_x}, {ctrl_cy}) ...")
            qmp_mouse_click(qmp_sock, pol_x, ctrl_cy, w, h)
            time.sleep(0.4)

            print("[Runner] Sending 'slow stop test' and clicking circular red Stop button ...")
            send_text(sock, "slow stop test\n")
            time.sleep(1.2)
            capture_shot(sock, "shot_ux_06_stop_btn")
            t_cancel0 = time.monotonic()
            qmp_mouse_click(qmp_sock, stop_x, stop_y, w, h)
            time.sleep(1.2)
            cancel_elapsed = time.monotonic() - t_cancel0
            capture_shot(sock, "shot_ux_07_after_stop")
            print(f"[Runner] Stop button cancel settled in {cancel_elapsed:.2f}s (server delay=6.0s)")

            send_text(sock, "/quit\n")
            time.sleep(1.0)
            qmp_sock.close()

            print(f"[Runner] UxMock user_prompts={UxMockHandler.user_prompts}, tool_outputs={UxMockHandler.tool_outputs}")
            if not UxMockHandler.user_prompts or UxMockHandler.user_prompts[0] != "0Xdf9":
                raise RuntimeError(f"Expected cursor-edited prompt '0Xdf9', got {UxMockHandler.user_prompts}")
            if (not UxMockHandler.tool_outputs
                or "LUA_AUTO_OK" not in UxMockHandler.tool_outputs[0]
                or "3.14" not in UxMockHandler.tool_outputs[0]
                or "fault" not in UxMockHandler.tool_outputs[0]
                or "DEAD000000000000" not in UxMockHandler.tool_outputs[0]
                or "invalid option" in UxMockHandler.tool_outputs[0]):
                raise RuntimeError(f"Auto-execute lua_exec did not complete properly: {UxMockHandler.tool_outputs}")
        elif mode == "dsml_nvram":
            print("[Runner] Sending prompt to trigger DSML fallback + auto-GUID nvram_get ...")
            send_text(sock, "check tls nvram\n")
            for _ in range(50):
                if len(DsmlNvramMockHandler.requests_seen) >= 2:
                    break
                time.sleep(0.5)
            time.sleep(2.0)
            capture_shot(sock, "shot_dsml_01_done")
            print("[Runner] Sending follow-up prompt 'summarize in Chinese' to verify context + fault-safe HW reads ...")
            send_text(sock, "summarize in Chinese\n")
            for _ in range(50):
                if len(DsmlNvramMockHandler.requests_seen) >= 4:
                    break
                time.sleep(0.5)
            time.sleep(1.5)
            capture_shot(sock, "shot_dsml_02_faultsafe")
            send_text(sock, "/quit\n")
            time.sleep(1.0)
            print(f"[Runner] DsmlMock requests={len(DsmlNvramMockHandler.requests_seen)}, dropped_once={DsmlNvramMockHandler.dropped_once}, tool_outputs={DsmlNvramMockHandler.tool_outputs}")
            if not DsmlNvramMockHandler.dropped_once:
                raise RuntimeError("Expected simulated premature disconnect retry to be exercised!")
            if len(DsmlNvramMockHandler.requests_seen) < 4 or len(DsmlNvramMockHandler.tool_outputs) != 6:
                raise RuntimeError("DSML fallback + context retention + fault-safe HW read roundtrip did not complete cleanly!")
            if DsmlNvramMockHandler.validation_errors:
                raise RuntimeError(f"DSML/NVRAM validation failed: {DsmlNvramMockHandler.validation_errors}")
        elif mode == "agent_features":
            print("[Runner] Boot 1: Testing /sh help -b (no hang) & /sh edit (blocked) ...")
            send_text(sock, "/sh help -b\n")
            time.sleep(3.5)
            send_text(sock, "/sh edit foo.txt\n")
            time.sleep(1.5)

            print("[Runner] Boot 1: Sending turn1 & turn2 to exceed 8KB context budget ...")
            send_text(sock, "turn1\n")
            for _ in range(40):
                if len(AgentFeaturesMockHandler.requests_seen) >= 1:
                    break
                time.sleep(0.3)
            time.sleep(1.0)

            send_text(sock, "turn2\n")
            for _ in range(40):
                if len(AgentFeaturesMockHandler.requests_seen) >= 2:
                    break
                time.sleep(0.3)
            time.sleep(1.0)

            print("[Runner] Boot 1: Sending turn3 (triggers auto-compact) ...")
            send_text(sock, "turn3\n")
            for _ in range(60):
                if AgentFeaturesMockHandler.saw_compacted_marker and ("turn3" in AgentFeaturesMockHandler.user_prompts):
                    break
                time.sleep(0.3)
            time.sleep(1.5)

            print("[Runner] Boot 1: Testing /status, /context, /steps, /save, /sessions, /undo, /retry ...")
            send_text(sock, "/status\n")
            time.sleep(0.6)
            send_text(sock, "/context 16\n")
            time.sleep(0.6)
            send_text(sock, "/steps 10\n")
            time.sleep(0.6)
            send_text(sock, "/save nvram-e2e\n")
            time.sleep(1.0)
            send_text(sock, "/sessions\n")
            time.sleep(0.8)
            send_text(sock, "/undo\n")
            time.sleep(0.8)
            prev_req_cnt = len(AgentFeaturesMockHandler.requests_seen)
            send_text(sock, "/retry\n")
            for _ in range(40):
                if len(AgentFeaturesMockHandler.requests_seen) > prev_req_cnt:
                    break
                time.sleep(0.3)
            time.sleep(1.5)
            capture_shot(sock, "shot_af_01_boot1")

            print("[Runner] Exiting Boot 1 cleanly to persist NVRAM vars ...")
            send_text(sock, "/quit\n")
            time.sleep(1.5)
            hmp_cmd(sock, "quit", 0.5)
            sock.close()
            sock = None
            if qmp_sock is not None:
                qmp_sock.close()
                qmp_sock = None
            proc.wait(timeout=10)
            proc = None

            # Boot 2: Reuse the EXACT same OVMF_VARS_RUN.fd to test cross-reboot /resume!
            serial_log_boot2 = os.path.join(LOG_DIR, "qemu-serial-agent_features-boot2.log")
            if os.path.exists(serial_log_boot2):
                os.remove(serial_log_boot2)
            qemu_cmd_boot2 = list(qemu_cmd)
            ser_idx = qemu_cmd_boot2.index("-serial")
            qemu_cmd_boot2[ser_idx + 1] = f"file:{serial_log_boot2}"
            print("[Runner] Boot 2: Starting QEMU with persisted OVMF_VARS_RUN.fd ...")
            proc = subprocess.Popen(qemu_cmd_boot2)
            for _ in range(30):
                try:
                    sock = socket.create_connection(("127.0.0.1", 4444), timeout=2.0)
                    break
                except OSError:
                    time.sleep(0.25)
            if sock is None:
                raise RuntimeError("Boot 2: Failed to connect to QEMU monitor")
            hmp_cmd(sock, "", 0.3)
            time.sleep(12.0)

            print("[Runner] Boot 2: Running /sessions & /resume (popup picker) ...")
            send_text(sock, "/sessions\n")
            time.sleep(1.0)
            send_text(sock, "/resume\n")
            time.sleep(1.0)
            capture_shot(sock, "shot_af_02_resume_modal")
            send_text(sock, "\n")
            time.sleep(1.5)
            print("[Runner] Boot 2: Sending follow-up prompt 'after reboot check' ...")
            send_text(sock, "after reboot check\n")
            for _ in range(50):
                if AgentFeaturesMockHandler.resumed_ctx_seen:
                    break
                time.sleep(0.3)
            time.sleep(1.5)
            capture_shot(sock, "shot_af_02_boot2_resumed")
            send_text(sock, "/resume delete all\n")
            time.sleep(0.8)
            send_text(sock, "/quit\n")
            time.sleep(1.2)

            print(
                f"[Runner] AgentFeatures stats: compact_calls={AgentFeaturesMockHandler.compact_calls}, "
                f"saw_compacted_marker={AgentFeaturesMockHandler.saw_compacted_marker}, "
                f"turn3_count={AgentFeaturesMockHandler.user_prompts.count('turn3')}, "
                f"resumed_ctx_seen={AgentFeaturesMockHandler.resumed_ctx_seen}, "
                f"bad_utf8_count={AgentFeaturesMockHandler.bad_utf8_count}"
            )
            if AgentFeaturesMockHandler.bad_utf8_count > 0:
                raise RuntimeError(f"Detected {AgentFeaturesMockHandler.bad_utf8_count} invalid UTF-8 request(s)!")
            if AgentFeaturesMockHandler.compact_calls < 1 or not AgentFeaturesMockHandler.saw_compacted_marker:
                raise RuntimeError("Auto-compact did not fire or compacted marker missing!")
            if AgentFeaturesMockHandler.user_prompts.count("turn3") < 2:
                raise RuntimeError(f"/retry did not re-send 'turn3': {AgentFeaturesMockHandler.user_prompts}")
            if not AgentFeaturesMockHandler.resumed_ctx_seen:
                raise RuntimeError("Cross-reboot /resume did not preserve prior conversation context!")
            if os.path.exists(serial_log_boot2):
                with open(serial_log_boot2, "r", encoding="utf-8", errors="replace") as bf:
                    b2_text = bf.read()
                for bad in ("Exception Type", "ASSERT", "#BP"):
                    if bad in b2_text:
                        raise RuntimeError(f"Boot 2 crash/assert marker '{bad}' found in {serial_log_boot2}")
        elif mode == "full_suite":
            print("[Runner] Testing Tab completion (/sta<Tab> -> /status) ...")
            send_text(sock, "/sta\t\n")
            time.sleep(0.8)

            print("[Runner] Testing /testapi via http_proxy ...")
            send_text(sock, "/testapi\n")
            time.sleep(2.5)

            print("[Runner] Testing new tools: hii_list, acpi_read, smbios_dump, boot_list, storage_smart, fs_list(volumes), fs_read(hex) ...")
            for cmd_s in [
                '/run hii_list {"max_items":8}',
                '/run acpi_read {"signature":"FACP","length":64}',
                '/run smbios_dump {"type":1}',
                '/run boot_list',
                '/run storage_smart',
                '/run fs_list {"path":"volumes"}',
                '/run fs_read {"path":"\\\\EFI\\\\AiAgent\\\\rules.md","offset":0,"length":32,"encoding":"hex"}',
                '/auto',
                '/run nvram_set {"name":"FullTestVar","hex_data":"01020304","volatile":true}',
                '/run nvram_set {"name":"FullTestVar","hex_data":"AA","offset":1,"volatile":true}',
                '/policy allow lua_ro',
                '/run lua_exec {"script_path":"\\\\EFI\\\\AiAgent\\\\lua_t1.lua","read_only":true}',
                '/luafile \\EFI\\AiAgent\\lua_t2.lua',
                '/run lua_exec {"script_path":"\\\\EFI\\\\AiAgent\\\\lua_t3.lua","read_only":true,"timeout_sec":2}',
                '/run shell_exec {}',
                '/run fs_write {"path":"\\\\EFI\\\\AiAgent\\\\rb_test.txt","content":"v1"}',
                '/run fs_write {"path":"\\\\EFI\\\\AiAgent\\\\rb_test.txt","content":"v2"}',
                '/run fs_write {"path":"\\\\EFI\\\\AiAgent\\\\bin_hex.bmp","encoding":"hex","content":"424D06000000"}',
                '/audit 8',
                '/rollback last',
                '/policy show',
                '/rules',
            ]:
                send_text(sock, cmd_s + "\n")
                time.sleep(2.8 if "lua_t3.lua" in cmd_s else 0.5)

            capture_shot(sock, "shot_fs_01_tools")

            print("[Runner] Testing SSE streaming + reasoning_content + tool_calls delta + rules.md ...")
            prev_n = len(FullSuiteMockHandler.requests_seen)
            send_text(sock, "stream test\n")
            for _ in range(50):
                if len(FullSuiteMockHandler.requests_seen) >= prev_n + 2:
                    break
                time.sleep(0.3)
            time.sleep(1.5)
            capture_shot(sock, "shot_fs_02_stream")

            print("[Runner] Testing loop guard ...")
            send_text(sock, "loop test\n")
            for _ in range(60):
                if FullSuiteMockHandler.loop_guard_seen:
                    break
                time.sleep(0.3)
            time.sleep(1.2)

            print("[Runner] Testing SSE repetition guard ...")
            send_text(sock, "repeat loop test\n")
            for _ in range(40):
                if FullSuiteMockHandler.saw_repeat_req:
                    break
                time.sleep(0.25)
            time.sleep(1.5)

            print("[Runner] Testing /find, /plan, /memory, /save ...")
            send_text(sock, "/find FACP\n")
            time.sleep(0.7)
            send_text(sock, "/find\n")
            time.sleep(0.5)
            send_text(sock, "/plan show\n")
            time.sleep(0.5)
            send_text(sock, "/memory add Q35 test box\n")
            time.sleep(0.8)
            send_text(sock, "/save full-suite-e2e\n")
            time.sleep(1.2)
            capture_shot(sock, "shot_fs_03_done")

            print("[Runner] Testing '/' slash command popup ...")
            send_text(sock, "/")
            time.sleep(0.5)
            capture_shot(sock, "shot_fs_04_slash_popup")
            qmp_cmd(qmp_sock, {"execute": "send-key", "arguments": {"keys": [{"type": "qcode", "data": "down"}]}})
            time.sleep(0.25)
            qmp_cmd(qmp_sock, {"execute": "send-key", "arguments": {"keys": [{"type": "qcode", "data": "esc"}]}})
            time.sleep(0.2)
            qmp_cmd(qmp_sock, {"execute": "send-key", "arguments": {"keys": [{"type": "qcode", "data": "esc"}]}})
            time.sleep(0.2)

            send_text(sock, "/quit\n")
            time.sleep(1.5)

            rb_file = os.path.join(ESP_DIR, "EFI", "AiAgent", "rb_test.txt")
            rb_content = open(rb_file, "r", encoding="utf-8", errors="replace").read() if os.path.exists(rb_file) else "<MISSING>"
            bin_hex_file = os.path.join(ESP_DIR, "EFI", "AiAgent", "bin_hex.bmp")
            bin_hex_bytes = open(bin_hex_file, "rb").read() if os.path.exists(bin_hex_file) else b""
            if os.path.exists(bin_hex_file):
                os.remove(bin_hex_file)
            lua_bin_file = os.path.join(ESP_DIR, "EFI", "AiAgent", "lua_bin.dat")
            lua_bin_bytes = open(lua_bin_file, "rb").read() if os.path.exists(lua_bin_file) else b""
            if os.path.exists(lua_bin_file):
                os.remove(lua_bin_file)
            lua_block_file = os.path.join(ESP_DIR, "EFI", "AiAgent", "should_block.txt")
            lua_blocked_ok = not os.path.exists(lua_block_file)
            if os.path.exists(lua_block_file):
                os.remove(lua_block_file)
            lua_e2e_file = os.path.join(ESP_DIR, "EFI", "AiAgent", "lua_e2e.txt")
            lua_e2e_text = open(lua_e2e_file, "r", encoding="utf-8", errors="replace").read() if os.path.exists(lua_e2e_file) else "<MISSING>"
            print(f"[Runner] Lua E2E report:\n{lua_e2e_text}")
            for tmp_lua in ("lua_t1.lua", "lua_t2.lua", "lua_t3.lua", "lua_e2e.txt"):
                tp = os.path.join(ESP_DIR, "EFI", "AiAgent", tmp_lua)
                if os.path.exists(tp):
                    os.remove(tp)
            audit_file = os.path.join(ESP_DIR, "EFI", "AiAgent", "audit.log")
            sess_file = os.path.join(ESP_DIR, "EFI", "AiAgent", "sessions", "slot1.uas")
            sess_dir = os.path.join(ESP_DIR, "EFI", "AiAgent", "sessions")
            sess_files = os.listdir(sess_dir) if os.path.isdir(sess_dir) else []
            print(
                f"[Runner] FullSuite stats: reqs={len(FullSuiteMockHandler.requests_seen)}, "
                f"proxy_hdrs={len(FullSuiteMockHandler.proxy_headers_seen)}, "
                f"saw_rules={FullSuiteMockHandler.saw_rules_marker}, "
                f"saw_stream={FullSuiteMockHandler.saw_stream_req}, "
                f"saw_max_tokens={FullSuiteMockHandler.saw_max_tokens}, "
                f"saw_repeat_req={FullSuiteMockHandler.saw_repeat_req}, "
                f"loop_guard={FullSuiteMockHandler.loop_guard_seen}, "
                f"rb_content={rb_content!r}, "
                f"bin_hex_len={len(bin_hex_bytes)}, "
                f"audit_exists={os.path.exists(audit_file)}, "
                f"sess_files={sess_files}"
            )
            if not FullSuiteMockHandler.proxy_headers_seen:
                raise RuntimeError("HTTP Proxy did not forward X-Original-Url!")
            if not FullSuiteMockHandler.saw_rules_marker:
                raise RuntimeError("rules.md marker was NOT injected into system prompt!")
            if not FullSuiteMockHandler.saw_stream_req:
                raise RuntimeError("Request did not set stream:true!")
            if not FullSuiteMockHandler.saw_max_tokens:
                raise RuntimeError("Request did not set max_tokens:4096!")
            if not FullSuiteMockHandler.saw_repeat_req:
                raise RuntimeError("Repetition loop test request was not seen!")
            if bin_hex_bytes != b"BM\x06\x00\x00\x00":
                raise RuntimeError(f"fs_write hex mode wrote unexpected bytes: {bin_hex_bytes!r}")
            if lua_bin_bytes != b"BM\x00\x01\x02\x00":
                raise RuntimeError(f"Lua binary fs.write/read wrote unexpected bytes: {lua_bin_bytes!r}")
            if not lua_blocked_ok:
                raise RuntimeError("Read-only Lua sandbox FAILED to block fs.write!")
            if "<MISSING>" in lua_e2e_text or "=FAIL" in lua_e2e_text:
                raise RuntimeError(f"Lua E2E checks failed:\n{lua_e2e_text}")
            if not FullSuiteMockHandler.loop_guard_seen:
                raise RuntimeError("Loop guard did NOT intercept repeated identical tool call!")
            if rb_content != "v1":
                raise RuntimeError(f"/rollback did not restore rb_test.txt to 'v1' (got {rb_content!r})")
            if not os.path.exists(audit_file):
                raise RuntimeError("audit.log was not created!")
            if not sess_files:
                raise RuntimeError("ESP session mirror directory is empty!")

        elif mode == "models":
            if qmp_sock is None:
                raise RuntimeError("QMP socket not connected for models test")
            _, w, h = capture_shot_dims(sock, "shot_models_00_boot")

            side_w = 236 if w >= 900 else 200
            col_w = min(780, w - side_w - 48)
            col_x = side_w + (w - side_w - col_w) // 2
            card_y = h - 26 - 104 + 6
            ctrl_cy = card_y + 88 - 23
            model_x = col_x + col_w - 12 - 30 - 10 - 60
            print(f"[Runner] Clicking composer model pill at ({model_x}, {ctrl_cy}) ...")
            qmp_mouse_click(qmp_sock, model_x, ctrl_cy, w, h)
            time.sleep(0.5)
            capture_shot(sock, "shot_models_popup")

            # Model popup opens upward with 4 rows max or up to 10 rows; click item #2
            pop_x = max(side_w + 12, (col_x + col_w - 52) - 420)
            pop_y = max(48, (card_y + 88 - 36) - (34 + 28 * 2 + 8) - 8)
            item2_y = pop_y + 34 + 4 + 28 + 13
            print(f"[Runner] Clicking model #2 near ({pop_x + 120}, {item2_y}) ...")
            qmp_mouse_click(qmp_sock, pop_x + 120, item2_y, w, h)
            time.sleep(0.6)

            print("[Runner] Running /config and /models ...")
            send_text(sock, "/config\n")
            time.sleep(0.8)
            capture_shot(sock, "shot_models_switched")

            send_text(sock, "/quit\n")
            time.sleep(1.0)
            qmp_sock.close()
        elif mode == "usb_net":
            print("[Runner] Waiting extra 4s for USB Ethernet driver bind + DHCP ...")
            time.sleep(4.0)
            print("[Runner] Sending /net over usb-net ...")
            send_text(sock, "/net\n")
            time.sleep(2.0)

            print("[Runner] Testing /display commands over usb-net ...")
            send_text(sock, "/display\n")
            time.sleep(1.0)
            send_text(sock, "/display aspect 4:3\n")
            time.sleep(1.0)
            send_text(sock, "/display scale 2\n")
            time.sleep(1.0)
            send_text(sock, "/display aspect auto\n")
            time.sleep(0.6)
            send_text(sock, "/display scale auto\n")
            time.sleep(0.8)

            print("[Runner] Sending /swaphttp over usb-net ...")
            send_text(sock, "/swaphttp\n")
            time.sleep(2.0)

            print("[Runner] Sending /swaptls over usb-net ...")
            send_text(sock, "/swaptls\n")
            time.sleep(2.0)

            print("[Runner] Sending prompt over USB Ethernet ...")
            send_text(sock, "hello over usb net\n")
            for _ in range(40):
                if len(RecordingMockHandler.requests_seen) >= 1:
                    break
                time.sleep(0.5)
            time.sleep(2.0)
            capture_shot(sock, "shot_usbnet_01_connected")

            send_text(sock, "/quit\n")
            time.sleep(1.0)
            if len(RecordingMockHandler.requests_seen) == 0:
                raise RuntimeError("No HTTP request reached Mock LLM over USB Ethernet!")
        else:
            capture_shot(sock, "shot_https_01_boot")
            print("[Runner] Sending /net ...")
            send_text(sock, "/net\n")
            time.sleep(1.5)
            capture_shot(sock, "shot_https_02_net")

            print("[Runner] Sending natural prompt to test native HTTPS/TLS ...")
            send_text(sock, "hello\n")
            time.sleep(12.0)
            capture_shot(sock, "shot_https_03_result")

            send_text(sock, "/quit\n")
            time.sleep(1.0)

        hmp_cmd(sock, "quit", 0.5)
    finally:
        if sock is not None:
            sock.close()
        if proc is not None:
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
        if srv is not None:
            srv.shutdown()
        if saved_ini is not None:
            with open(ini_path, "wb") as f:
                f.write(saved_ini)
            print(f"[Runner] Restored original {ini_path}")

    if os.path.exists(serial_log):
        with open(serial_log, "r", encoding="utf-8", errors="replace") as f:
            lines = f.readlines()
        print(f"[Serial] {serial_log} ({len(lines)} lines). Last 25 lines:")
        for line in lines[-25:]:
            print("  " + line.rstrip())
        if mode in ("shell_ui", "ux_controls", "usb_net", "dsml_nvram", "agent_features", "full_suite"):
            full_serial = "".join(lines)
            for bad in ("Exception Type", "ASSERT", "#BP"):
                if bad in full_serial:
                    raise RuntimeError(f"Crash/assert marker '{bad}' found in {serial_log}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mode", choices=["mock", "https", "hwtools", "pretty", "diag", "ime_mouse", "shell_ui", "models", "ux_controls", "usb_net", "dsml_nvram", "agent_features", "full_suite"], default="mock")
    parser.add_argument("--https-url", default="https://api.deepseek.com/chat/completions")
    args = parser.parse_args()
    run_test(args.mode, args.https_url)


if __name__ == "__main__":
    main()
