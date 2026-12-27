# UefiAiAgentPkg

[English](README.md) | **简体中文**

运行在 UEFI Pre-OS 阶段的原生 AI 硬件诊断与调试助手，基于 EDK II、GOP 图形界面与内嵌 Lua 5.4.7。

![主界面](docs/images/home.png)

## 功能概览

- **原生 GOP 图形界面**：抗锯齿中英文字库、EDK II `.uni` + HII 国际化（`更多 → 语言` / `/lang`，支持 `PlatformLang` 自动识别）、升级 `F2` 拼音输入法（DP 分词、整句组词、简拼、MRU 词频记忆与扩展标点）、亮/暗色主题、鼠标与全键盘（`Tab` / `Shift+Tab`）操作，状态栏分辨率一键缩放（100%–300% + GOP 模式切换 + EDID DPI 自适应）。
- **多模型 AI 对话**：兼容 OpenAI / DeepSeek / Gemini / Ollama 等 OpenAI-compatible 接口；支持流式输出、模型与推理等级（`Off` / `Low` / `Medium` / `High`）切换、上下文自动压缩、NVRAM 会话持久化与 `/resume`。
- **39 个原生 UEFI / 硬件工具**：覆盖系统信息、SMBIOS / ACPI、PCIe 配置空间、USB 控制器/端口、内存 / MMIO / IO / CMOS / CPUID / MSR、磁盘 / LBA / SMART、ESP 文件、NVRAM 变量、启动项、HII 表单、网络、电源控制及 UEFI 内 C 编译与 `.efi` 执行。
- **内嵌 Lua 5.4.7 与 TinyCC**：不依赖 UEFI Shell，内置 `uefi` / `mem` / `hw` / `fs` / `disk` / `efi` / `gop` 原生 Lua 模块，并支持在 UEFI 内直接编译运行 X64 `.efi`（`/cc` / `/crun` / `/efirun`）。
- **网络与安全**：支持 HTTPS / TLS 证书校验，提供独立网络驱动包（含 Android USB RNDIS / CDC-NCM / CDC-ECM）；支持只读模式、写入确认、回滚备份与 `audit.log` 审计。

<table>
  <tr>
    <td><img src="docs/images/chat-tools.png" alt="对话与工具调用" /></td>
    <td><img src="docs/images/reasoning-menu.png" alt="模型与推理等级菜单" /></td>
  </tr>
  <tr>
    <td align="center"><sub>工具调用、Markdown 与代码块渲染</sub></td>
    <td align="center"><sub>二级模型与推理等级菜单</sub></td>
  </tr>
</table>

## 编译方法

### 环境要求

- EDK II（包含 `MdePkg`、`MdeModulePkg`、`CryptoPkg`、`NetworkPkg`、`SecurityPkg`）
- 工具链：`CLANGPDB`（默认）或适配后的 MSVC / GCC（当前仅 `X64`）
- Python 3（用于生成证书包、字库与拼音词库）

### 编译步骤

将本仓库放到 EDK II 的 `PACKAGES_PATH` 下（目录名为 `UefiAiAgentPkg`），然后按需编译：

```powershell
# 1. 编译主程序（输出：Build/UefiAiAgent/RELEASE_CLANGPDB/X64/UefiAiAgent.efi）
build -p UefiAiAgentPkg/UefiAiAgentPkg.dsc -a X64 -b RELEASE -t CLANGPDB

# 2. 可选：编译独立网络与 USB 网卡驱动包（输出：Build/UefiAiAgentNetDrivers/RELEASE_CLANGPDB/X64/*.efi）
build -p UefiAiAgentPkg/UefiAiAgentNetDrivers.dsc -a X64 -b RELEASE -t CLANGPDB

# 3. 可选：编译带 HTTP + TLS 的 OVMF 测试固件（适用于本项目 DevKit 目录结构）
powershell -File UefiAiAgentPkg/HostTools/build_ovmf_tls.ps1 -Target DEBUG
```

### 生成运行资源

```powershell
python HostTools/gen_cacerts.py -o cacerts.esl
python HostTools/gen_ui_fonts.py -o uifont.bin
python HostTools/gen_pinyin_dict.py -o pinyin.bin
```

## 使用方法

### 1. ESP 分区目录结构

```text
EFI/
├─ BOOT/
│  └─ BOOTX64.EFI              # 可直接复制 UefiAiAgent.efi 作为默认启动项
└─ AiAgent/
   ├─ UefiAiAgent.efi          # 主程序
   ├─ agent.ini                # 配置文件（由 HostTools/agent.ini.example 复制修改）
   ├─ cacerts.esl              # HTTPS 根证书包
   ├─ uifont.bin               # 抗锯齿中英文字库
   ├─ pinyin.bin               # 拼音输入法词库
   └─ Drivers/                 # 可选：独立网络 / USB RNDIS 驱动 .efi
```

### 2. 最小配置 (`\EFI\AiAgent\agent.ini`)

完整选项见 [HostTools/agent.ini.example](HostTools/agent.ini.example)。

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

### 3. 启动方式

- **物理机**：将上述 `EFI/` 目录拷入 FAT32 U 盘，关闭 Secure Boot（或自行签名）后从 U 盘启动。
- **QEMU（DevKit 环境）**：

```powershell
# 正常启动（自动同步 ESP 文件）
powershell -File HostTools/run_qemu.ps1

# 仅同步文件不启动
powershell -File HostTools/run_qemu.ps1 -StageOnly
```

### 4. 常用快捷键与指令

- **快捷键**：`Tab` / `Shift+Tab` 切换控件，`Enter` / `Space` 确认，`F2` / `Ctrl+Space` 切换中英文拼音，`PgUp` / `PgDn` 滚屏，`ESC` 返回输入框或中断请求。

| 指令 | 说明 |
| --- | --- |
| `/help` | 查看帮助与全部指令 |
| `/model` / `/models` | 查看或切换模型 |
| `/reasoning [off\|low\|medium\|high]` | 设置模型推理等级 |
| `/lua <代码>` / `/luafile <路径>` | 执行内嵌 Lua 5.4.7 脚本 |
| `/cc` / `/crun` / `/efirun` | 使用 TinyCC 编译 C 为 `.efi` 并运行 EFI 镜像 |
| `/run <工具> [JSON]` | 直接调用原生 UEFI / 硬件工具 |
| `/resume` / `/compact` | 恢复 NVRAM 历史会话 / 压缩上下文 |
| `/ro` / `/policy` / `/audit` / `/rollback` | 只读模式、策略、审计日志与回滚 |
| `/lang [zh-CN\|en-US\|auto\|list]` | 通过 EDK II `.uni` / HII 切换界面语言 |
| `/display [mode\|aspect\|scale]` | 查看或调整 GOP 分辨率、宽高比与缩放 |
| `/net` / `/reconnect` / `/testapi` | 网络诊断、重连与 API 连通性测试 |

## 注意事项

- **硬件写入风险**：内存、MMIO、IO、MSR、PCIe、NVRAM、HII、磁盘 LBA 写入可能导致死机、数据损坏或无法启动。生产机建议启用 `read_only = true` 或保留默认二次确认。
- **网络与证书**：固件需提供可用 UEFI 网络栈（或放入 `Drivers/`）；开启 `tls_verify = true` 时需确保 `\EFI\AiAgent\cacerts.esl` 存在且系统时间正常。
- **敏感配置**：切勿将包含真实 `api_key` 的 `agent.ini` 或 `wifi.ini` 提交到仓库。
- **Secure Boot**：自行编译的 `.efi` 默认未签名，测试需关闭 Secure Boot 或使用自有证书签名。
- **协议与第三方组件**：本仓库主体（及 EDK II / `TlsLibSecLevel2`）采用 `BSD-2-Clause-Patent`。内嵌 [Lua 5.4.7](Library/Lua54Lib/src) 遵循 MIT 协议；内嵌 [TinyCC](Library/TccLib/src) 遵循 `LGPL-2.1-or-later`（[COPYING](Library/TccLib/src/COPYING)）。预编译 `.efi` 静态链接了 TinyCC，二进制分发适用 LGPL-2.1 条款（本仓库已提供完整源码）。

## 作者与协议

- 作者：**bin**
- 公众号：**UEFI那点事**
- 博客：<https://ay123.net>
- 协议：[BSD-2-Clause-Patent](LICENSE)
