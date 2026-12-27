# UefiAiAgentPkg

**English** | [简体中文](README.zh-CN.md)

Native Pre-OS AI hardware diagnostics and firmware debugging assistant built with EDK II, a GOP graphical UI, and embedded Lua 5.4.7.

![Home UI](docs/images/home.png)

## Features

- **Native GOP GUI**: Anti-aliased CJK/Latin font pack, EDK II `.uni` + HII i18n (**More → Language** / `/lang`, auto-matches UEFI `PlatformLang`), upgraded `F2` Pinyin IME (DP syllable segmentation, whole-sentence composition, initial-letter shorthand, MRU learning, and extended punctuation), Light/Dark themes, full mouse & keyboard navigation (`Tab` / `Shift+Tab`), and clickable status-bar display scaling (100%–300% + GOP mode switching + EDID DPI auto-scaling).
- **Multi-Model AI Chat**: Works with OpenAI-compatible APIs (OpenAI / DeepSeek / Gemini / Ollama, etc.); supports SSE streaming, model & reasoning effort (`Off` / `Low` / `Medium` / `High`) switching, automatic context compaction, and NVRAM session persistence with `/resume`.
- **39 Native UEFI / Hardware Tools**: Covers system info, SMBIOS / ACPI, PCIe config space, USB controllers/ports, memory / MMIO / IO / CMOS / CPUID / MSR, disks / raw LBA / SMART, ESP files, NVRAM variables, boot entries, HII forms, network status, power control, and in-UEFI C compilation / `.efi` execution.
- **Embedded Lua 5.4.7 & TinyCC**: No UEFI Shell required; built-in native `uefi` / `mem` / `hw` / `fs` / `disk` / `efi` / `gop` Lua modules plus an X64 C-to-EFI compiler and runner (`/cc`, `/crun`, `/efirun`).
- **Networking & Safety**: HTTPS / TLS certificate verification with a standalone network driver bundle (including Android USB RNDIS / CDC-NCM / CDC-ECM); supports read-only mode, write confirmation gate, rollback backups, and `audit.log` auditing.

<table>
  <tr>
    <td><img src="docs/images/chat-tools.png" alt="Chat and tool calls" /></td>
    <td><img src="docs/images/reasoning-menu.png" alt="Model and reasoning menu" /></td>
  </tr>
  <tr>
    <td align="center"><sub>Tool calls, Markdown, and code block rendering</sub></td>
    <td align="center"><sub>Nested model and reasoning effort menu</sub></td>
  </tr>
</table>

## Build

### Prerequisites

- EDK II (with `MdePkg`, `MdeModulePkg`, `CryptoPkg`, `NetworkPkg`, `SecurityPkg`)
- Toolchain: `CLANGPDB` (default) or adapted MSVC / GCC (`X64` only)
- Python 3 (for generating root CA bundles, UI fonts, and Pinyin dictionary)

### Build Steps

Place this repository under EDK II's `PACKAGES_PATH` as `UefiAiAgentPkg`, then build as needed:

```powershell
# 1. Build the main app (output: Build/UefiAiAgent/RELEASE_CLANGPDB/X64/UefiAiAgent.efi)
build -p UefiAiAgentPkg/UefiAiAgentPkg.dsc -a X64 -b RELEASE -t CLANGPDB

# 2. Optional: build standalone network & USB Ethernet drivers (output: Build/UefiAiAgentNetDrivers/RELEASE_CLANGPDB/X64/*.efi)
build -p UefiAiAgentPkg/UefiAiAgentNetDrivers.dsc -a X64 -b RELEASE -t CLANGPDB

# 3. Optional: build OVMF firmware with HTTP + TLS (for this DevKit layout)
powershell -File UefiAiAgentPkg/HostTools/build_ovmf_tls.ps1 -Target DEBUG
```

### Generate Runtime Assets

```powershell
python HostTools/gen_cacerts.py -o cacerts.esl
python HostTools/gen_ui_fonts.py -o uifont.bin
python HostTools/gen_pinyin_dict.py -o pinyin.bin
```

## Usage

### 1. ESP Directory Layout

```text
EFI/
├─ BOOT/
│  └─ BOOTX64.EFI              # Copy of UefiAiAgent.efi for default boot
└─ AiAgent/
   ├─ UefiAiAgent.efi          # Main application
   ├─ agent.ini                # Config file (copied from HostTools/agent.ini.example)
   ├─ cacerts.esl              # HTTPS root CA bundle
   ├─ uifont.bin               # Anti-aliased CJK/Latin font pack
   ├─ pinyin.bin               # Pinyin IME dictionary
   └─ Drivers/                 # Optional: standalone network / USB RNDIS .efi drivers
```

### 2. Minimal Config (`\EFI\AiAgent\agent.ini`)

See [HostTools/agent.ini.example](HostTools/agent.ini.example) for all options.

```ini
[llm]
api_url = https://api.deepseek.com/chat/completions
model = deepseek-chat
api_key =

[security]
ca_cert_path = \EFI\AiAgent\cacerts.esl
tls_verify = true
read_only = false

[agent]
max_tokens = 32768
stream = false
context_kb = 64
auto_compact = true
# reasoning_effort = off
# language = zh-CN
# display_aspect = auto
# display_scale = auto
```

### 3. Booting

- **Physical machine**: Copy the `EFI/` folder above onto a FAT32 USB drive, disable Secure Boot (or self-sign the `.efi` binaries), and boot from the USB drive.
- **QEMU (DevKit layout)**:

```powershell
# Launch QEMU (automatically stages ESP files)
powershell -File HostTools/run_qemu.ps1

# Stage files only without launching QEMU
powershell -File HostTools/run_qemu.ps1 -StageOnly
```

### 4. Shortcuts & Commands

- **Shortcuts**: `Tab` / `Shift+Tab` cycle controls, `Enter` / `Space` confirm, `F2` / `Ctrl+Space` toggle Pinyin IME, `PgUp` / `PgDn` scroll, `ESC` returns to input or cancels active requests.

| Command | Description |
| --- | --- |
| `/help` | Show help and all available commands |
| `/model` / `/models` | List or switch the active model |
| `/reasoning [off\|low\|medium\|high]` | Set model reasoning effort |
| `/lua <code>` / `/luafile <path>` | Execute an embedded Lua 5.4.7 script |
| `/cc` / `/crun` / `/efirun` | Compile C to `.efi` (TinyCC) and run EFI images |
| `/run <tool> [JSON]` | Invoke a native UEFI / hardware tool directly |
| `/resume` / `/compact` | Restore NVRAM sessions / compact context |
| `/ro` / `/policy` / `/audit` / `/rollback` | Read-only mode, policy, audit log, and rollback |
| `/lang [zh-CN\|en-US\|auto\|list]` | Switch UI language via EDK II `.uni` / HII |
| `/display [mode\|aspect\|scale]` | Inspect or tune GOP mode, aspect ratio, and scale |
| `/net` / `/reconnect` / `/testapi` | Network diagnostics, reconnect, and API test |

## Notes

- **Hardware write risk**: Writes to memory, MMIO, IO, MSR, PCIe, NVRAM, HII, or raw disk LBAs can hang the machine, corrupt data, or prevent booting. Use `read_only = true` or keep interactive confirmation enabled on production hardware.
- **Networking & TLS**: Firmware must provide a usable UEFI network stack (or place drivers in `Drivers/`). When `tls_verify = true`, ensure `\EFI\AiAgent\cacerts.esl` is present and the system clock is valid.
- **Secrets hygiene**: Never commit `agent.ini` or `wifi.ini` containing real API keys or credentials.
- **Secure Boot**: Self-built `.efi` binaries are unsigned by default; disable Secure Boot or sign with your own keys.
- **License & Third-Party**: This repository (and EDK II / `TlsLibSecLevel2`) is licensed under `BSD-2-Clause-Patent`. Embedded [Lua 5.4.7](Library/Lua54Lib/src) is licensed under MIT, and embedded [TinyCC](Library/TccLib/src) is licensed under `LGPL-2.1-or-later` ([COPYING](Library/TccLib/src/COPYING)). Prebuilt `.efi` binaries statically link TinyCC and are subject to LGPL-2.1 terms for binary redistribution (full source is provided in this repository).

## Author & License

- Author: **bin**
- Blog: <https://ay123.net>
- License: [BSD-2-Clause-Patent](LICENSE)
