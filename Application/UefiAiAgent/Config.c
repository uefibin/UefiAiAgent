/** @file
  INI configuration parser (with multi-provider / multi-model support) for UEFI AI Agent.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentConfig.h"

typedef struct {
  BOOLEAN  Active;
  CHAR8    Provider[24];
  CHAR8    ApiUrl[512];
  CHAR8    ApiKey[256];
  BOOLEAN  HasTlsOverride;
  BOOLEAN  TlsVerify;
  CHAR8    *ModelNames[AGENT_MAX_MODELS];
  UINTN    ModelNameCount;
} LLM_SECTION_ACCUM;

STATIC
VOID
CopyAsciiSafe (
  OUT CHAR8        *Dst,
  IN  UINTN        DstSize,
  IN  CONST CHAR8  *Src
  )
{
  UINTN  Len;

  if ((Dst == NULL) || (DstSize == 0)) {
    return;
  }

  if (Src == NULL) {
    Dst[0] = '\0';
    return;
  }

  Len = AsciiStrLen (Src);
  if (Len >= DstSize) {
    Len = DstSize - 1;
  }

  if (Len > 0) {
    CopyMem (Dst, Src, Len);
  }

  Dst[Len] = '\0';
}

STATIC
VOID
NormalizeChatApiUrl (
  IN  CONST CHAR8  *RawUrl,
  OUT CHAR8        *OutUrl,
  IN  UINTN        OutSize
  )
{
  UINTN  Len;

  CopyAsciiSafe (OutUrl, OutSize, RawUrl);
  Len = AsciiStrLen (OutUrl);
  while ((Len > 0) && (OutUrl[Len - 1] == '/')) {
    OutUrl[--Len] = '\0';
  }

  if ((Len > 0) && (AgentAsciiStriStr (OutUrl, "/chat/completions") == NULL)) {
    CONST CHAR8  *Suffix    = "/chat/completions";
    UINTN        SuffixLen = AsciiStrLen (Suffix);
    if (Len + SuffixLen < OutSize) {
      CopyMem (OutUrl + Len, Suffix, SuffixLen);
      OutUrl[Len + SuffixLen] = '\0';
    }
  }
}

STATIC
BOOLEAN
ParseBoolValue (
  IN CONST CHAR8  *Val
  )
{
  if ((AgentAsciiStriCmp (Val, "1") == 0) ||
      (AgentAsciiStriCmp (Val, "true") == 0) ||
      (AgentAsciiStriCmp (Val, "yes") == 0) ||
      (AgentAsciiStriCmp (Val, "on") == 0))
  {
    return TRUE;
  }

  return FALSE;
}

STATIC
UINT32
ParseUint32Value (
  IN CONST CHAR8  *Val,
  IN UINT32       DefaultVal
  )
{
  UINT64  Acc;

  if ((Val == NULL) || (*Val < '0') || (*Val > '9')) {
    return DefaultVal;
  }

  Acc = 0;
  while ((*Val >= '0') && (*Val <= '9')) {
    Acc = Acc * 10 + (UINT64)(*Val - '0');
    Val++;
  }

  return (UINT32)Acc;
}

STATIC
BOOLEAN
ParseIpv4Address (
  IN  CONST CHAR8  *Val,
  OUT UINT8        OutIp[4]
  )
{
  UINTN        Part;
  UINT32       Acc;
  CONST CHAR8  *P;

  if ((Val == NULL) || (*Val == '\0')) {
    return FALSE;
  }

  P = Val;
  for (Part = 0; Part < 4; Part++) {
    if ((*P < '0') || (*P > '9')) {
      return FALSE;
    }

    Acc = 0;
    while ((*P >= '0') && (*P <= '9')) {
      Acc = Acc * 10 + (UINT32)(*P - '0');
      if (Acc > 255) {
        return FALSE;
      }

      P++;
    }

    OutIp[Part] = (UINT8)Acc;
    if (Part < 3) {
      if (*P != '.') {
        return FALSE;
      }

      P++;
    }
  }

  return (*P == '\0');
}

BOOLEAN
AgentParseDisplayAspect1000 (
  IN  CONST CHAR8  *Val,
  OUT UINT32       *OutAr1000
  )
{
  CONST CHAR8  *P;
  UINT32       W;
  UINT32       H;
  UINT32       Ar;

  if ((Val == NULL) || (*Val == '\0') || (OutAr1000 == NULL)) {
    return FALSE;
  }

  if (AgentAsciiStriCmp (Val, "auto") == 0) {
    *OutAr1000 = 0;
    return TRUE;
  }

  P = Val;
  if ((*P < '0') || (*P > '9')) {
    return FALSE;
  }

  W = 0;
  while ((*P >= '0') && (*P <= '9')) {
    W = W * 10 + (UINT32)(*P - '0');
    if (W > 10000U) {
      return FALSE;
    }

    P++;
  }

  if ((*P != ':') && (*P != '/')) {
    return FALSE;
  }

  P++;
  if ((*P < '0') || (*P > '9')) {
    return FALSE;
  }

  H = 0;
  while ((*P >= '0') && (*P <= '9')) {
    H = H * 10 + (UINT32)(*P - '0');
    if (H > 10000U) {
      return FALSE;
    }

    P++;
  }

  if ((*P != '\0') || (W == 0) || (H == 0)) {
    return FALSE;
  }

  Ar = (UINT32)DivU64x32 (MultU64x32 ((UINT64)W, 1000U) + (UINT64)(H / 2), H);
  if ((Ar < 1000U) || (Ar > 3500U)) {
    return FALSE;
  }

  *OutAr1000 = Ar;
  return TRUE;
}

BOOLEAN
AgentParseDisplayScalePct (
  IN  CONST CHAR8  *Val,
  OUT UINT32       *OutScalePct
  )
{
  CONST CHAR8  *P;
  UINT32       IntPart;
  UINT32       FracPct;
  UINT32       Mul;
  UINT32       Pct;

  if ((Val == NULL) || (*Val == '\0') || (OutScalePct == NULL)) {
    return FALSE;
  }

  if (AgentAsciiStriCmp (Val, "auto") == 0) {
    *OutScalePct = 0;
    return TRUE;
  }

  P = Val;
  if ((*P < '0') || (*P > '9')) {
    return FALSE;
  }

  IntPart = 0;
  while ((*P >= '0') && (*P <= '9')) {
    IntPart = IntPart * 10 + (UINT32)(*P - '0');
    if (IntPart > 1000U) {
      return FALSE;
    }

    P++;
  }

  if (*P == '.') {
    P++;
    if ((*P < '0') || (*P > '9')) {
      return FALSE;
    }

    FracPct = 0;
    Mul     = 10;
    while ((*P >= '0') && (*P <= '9')) {
      if (Mul > 0) {
        FracPct += (UINT32)(*P - '0') * Mul;
        Mul     /= 10;
      }

      P++;
    }

    if ((*P == 'x') || (*P == 'X')) {
      P++;
    }

    if (*P != '\0') {
      return FALSE;
    }

    Pct = IntPart * 100U + FracPct;
  } else {
    if ((*P == '%') || (*P == 'x') || (*P == 'X')) {
      BOOLEAN  IsPctSign = (*P == '%');
      P++;
      if (*P != '\0') {
        return FALSE;
      }

      Pct = IsPctSign ? IntPart : ((IntPart <= 9U) ? (IntPart * 100U) : IntPart);
    } else if (*P == '\0') {
      Pct = (IntPart <= 9U) ? (IntPart * 100U) : IntPart;
    } else {
      return FALSE;
    }
  }

  if ((Pct < 100U) || (Pct > 300U)) {
    return FALSE;
  }

  *OutScalePct = Pct;
  return TRUE;
}

STATIC
VOID
ResetSectionAccum (
  IN OUT LLM_SECTION_ACCUM  *Acc
  )
{
  UINTN  Idx;

  for (Idx = 0; Idx < Acc->ModelNameCount; Idx++) {
    if (Acc->ModelNames[Idx] != NULL) {
      FreePool (Acc->ModelNames[Idx]);
    }
  }

  ZeroMem (Acc, sizeof (*Acc));
}

STATIC
VOID
AddCommaSeparatedModels (
  IN OUT LLM_SECTION_ACCUM  *Acc,
  IN     CONST CHAR8        *RawVal
  )
{
  CHAR8  *Copy;
  CHAR8  *P;

  if ((Acc == NULL) || (RawVal == NULL) || (*RawVal == '\0')) {
    return;
  }

  Copy = AgentAsciiStrDup (RawVal);
  if (Copy == NULL) {
    return;
  }

  P = Copy;
  while ((P != NULL) && (*P != '\0') && (Acc->ModelNameCount < AGENT_MAX_MODELS)) {
    CHAR8  *Comma = P;
    CHAR8  *Item;
    UINTN  Idx;
    BOOLEAN Dup = FALSE;

    while ((*Comma != '\0') && (*Comma != ',') && (*Comma != ';')) {
      Comma++;
    }

    if (*Comma != '\0') {
      *Comma = '\0';
      Comma++;
    } else {
      Comma = NULL;
    }

    Item = AgentTrimAscii (P);
    if (*Item != '\0') {
      for (Idx = 0; Idx < Acc->ModelNameCount; Idx++) {
        if (AgentAsciiStriCmp (Acc->ModelNames[Idx], Item) == 0) {
          Dup = TRUE;
          break;
        }
      }

      if (!Dup) {
        Acc->ModelNames[Acc->ModelNameCount++] = AgentAsciiStrDup (Item);
      }
    }

    P = Comma;
  }

  FreePool (Copy);
}

STATIC
VOID
FlushSectionModels (
  IN OUT AGENT_CONFIG       *Config,
  IN OUT LLM_SECTION_ACCUM  *Acc
  )
{
  CHAR8  NormUrl[256];
  UINTN  Idx;
  UINTN  PIdx;

  if ((Config == NULL) || (Acc == NULL) || !Acc->Active || (Acc->ModelNameCount == 0)) {
    ResetSectionAccum (Acc);
    return;
  }

  if (Acc->ApiUrl[0] != '\0') {
    NormalizeChatApiUrl (Acc->ApiUrl, NormUrl, sizeof (NormUrl));
  } else {
    NormalizeChatApiUrl (Config->ApiUrl, NormUrl, sizeof (NormUrl));
  }

  for (Idx = 0; (Idx < Acc->ModelNameCount) && (Config->ModelCount < AGENT_MAX_MODELS); Idx++) {
    CONST CHAR8  *Name = Acc->ModelNames[Idx];
    BOOLEAN      Dup   = FALSE;

    if ((Name == NULL) || (*Name == '\0')) {
      continue;
    }

    for (PIdx = 0; PIdx < Config->ModelCount; PIdx++) {
      if ((AgentAsciiStriCmp (Config->Models[PIdx].Provider, Acc->Provider) == 0) &&
          (AgentAsciiStriCmp (Config->Models[PIdx].Model, Name) == 0))
      {
        Dup = TRUE;
        break;
      }
    }

    if (!Dup) {
      AGENT_MODEL_PROFILE  *Prof = &Config->Models[Config->ModelCount++];
      ZeroMem (Prof, sizeof (*Prof));
      CopyAsciiSafe (Prof->Provider, sizeof (Prof->Provider), Acc->Provider);
      CopyAsciiSafe (Prof->Model, sizeof (Prof->Model), Name);
      CopyAsciiSafe (Prof->ApiUrl, sizeof (Prof->ApiUrl), NormUrl);
      CopyAsciiSafe (
        Prof->ApiKey,
        sizeof (Prof->ApiKey),
        (Acc->ApiKey[0] != '\0') ? Acc->ApiKey : Config->ApiKey
        );
      Prof->HasTlsOverride = Acc->HasTlsOverride;
      Prof->TlsVerify      = Acc->TlsVerify;
    }
  }

  ResetSectionAccum (Acc);
}

VOID
AgentConfigInitDefaults (
  OUT AGENT_CONFIG  *Config
  )
{
  if (Config == NULL) {
    return;
  }

  ZeroMem (Config, sizeof (AGENT_CONFIG));
  CopyAsciiSafe (Config->ApiUrl, sizeof (Config->ApiUrl), "https://api.openai.com/v1/chat/completions");
  CopyAsciiSafe (Config->ApiKey, sizeof (Config->ApiKey), "");
  CopyAsciiSafe (Config->Model, sizeof (Config->Model), "gpt-4o-mini");
  CopyAsciiSafe (
    Config->SystemPrompt,
    sizeof (Config->SystemPrompt),
    "You are an expert Pre-OS UEFI Firmware & Hardware AI Agent running inside UEFI DXE/BDS before any OS boots. "
    "You have native UEFI/hardware tools: SMBIOS/ACPI/memory map (sys_info/smbios_dump/acpi_list/acpi_read/mem_map), "
    "physical memory/MMIO R/W (mem_read/mem_write), x86 Port I/O & CMOS (io_read/io_write/cmos_read), "
    "CPUID & MSR R/W (cpu_cpuid/msr_read/msr_write), PCIe bus & config space (pci_scan/pci_cfg_read/pci_cfg_write), "
    "USB host controllers & ports/devices (usb_list -- always use usb_list first for USB port/device queries instead of raw xHCI MMIO reads or C/Lua probes), "
    "Block I/O disks, raw LBA & NVMe/ATA SMART (disk_list/disk_read_lba/storage_smart), "
    "multi-volume files (fs_list/fs_read/fs_write), NVRAM & Boot Manager (nvram_list/nvram_get/nvram_set/boot_list/boot_set/set_boot_next), "
    "HII/BIOS Setup IFR & ConfigRouting (hii_list/hii_get/hii_set), network status, power control, "
    "embedded Lua 5.4 scripting (lua_exec with uefi/mem/hw/fs/disk/efi/gop native binary APIs -- prefer read_only=true for inspections and binary parsing, read_only=false for writes or launching .efi images), "
    "embedded TinyCC X64 C-to-EFI compiler (c_compile with built-in <uefi.h>, auto EfiMain/efi_main/main CRT, optional run=true in-memory execution with ConOut capture) and native image runner (efi_run), "
    "and task/memory tools (plan_update/memory_save). "
    "Always verify facts with tools instead of guessing. Never repeat an identical failing tool call. Be concise and structured."
    );
  UnicodeSPrint (Config->CaCertPath, sizeof (Config->CaCertPath), L"\\EFI\\AiAgent\\cacerts.esl");
  UnicodeSPrint (Config->FontPath, sizeof (Config->FontPath), L"\\EFI\\AiAgent\\unifont.bin");
  Config->TimeoutSec        = 180;
  Config->MaxSteps          = 32;
  Config->MaxTokens         = 32768;
  Config->ReasoningEffort   = AGENT_REASONING_OFF;
  CopyAsciiSafe (Config->Language, sizeof (Config->Language), "zh-CN");
  Config->ContextMaxKb      = 256;
  Config->AutoCompact       = TRUE;
  Config->StreamEnabled     = FALSE;
  Config->DefaultTlsVerify  = TRUE;
  Config->TlsVerify         = TRUE;
  Config->ReadOnlyMode      = FALSE;
  Config->AutoApprove       = FALSE;
  Config->UseStaticIp       = FALSE;
  Config->PreferIpv6        = FALSE;
  Config->DisplayMode           = -1;
  Config->DisplayAspect1000     = 0;
  Config->DisplayScalePct       = 0;
  Config->TouchpadNaturalScroll = TRUE;
  Config->LoadedFromFile        = FALSE;
}

STATIC
VOID
ApplyGlobalKeyValue (
  IN OUT AGENT_CONFIG  *Config,
  IN     CONST CHAR8   *Key,
  IN     CONST CHAR8   *Val
  )
{
  CHAR16  *WideVal;

  if (AgentAsciiStriCmp (Key, "api_url") == 0) {
    NormalizeChatApiUrl (Val, Config->ApiUrl, sizeof (Config->ApiUrl));
  } else if (AgentAsciiStriCmp (Key, "api_key") == 0) {
    CopyAsciiSafe (Config->ApiKey, sizeof (Config->ApiKey), Val);
  } else if (AgentAsciiStriCmp (Key, "model") == 0) {
    CopyAsciiSafe (Config->Model, sizeof (Config->Model), Val);
  } else if (AgentAsciiStriCmp (Key, "system_prompt") == 0) {
    CopyAsciiSafe (Config->SystemPrompt, sizeof (Config->SystemPrompt), Val);
  } else if (AgentAsciiStriCmp (Key, "ca_cert_path") == 0) {
    if (!EFI_ERROR (AgentUtf8ToUcs2 (Val, &WideVal))) {
      StrnCpyS (Config->CaCertPath, sizeof (Config->CaCertPath) / sizeof (CHAR16), WideVal, (sizeof (Config->CaCertPath) / sizeof (CHAR16)) - 1);
      FreePool (WideVal);
    }
  } else if (AgentAsciiStriCmp (Key, "font_path") == 0) {
    if (!EFI_ERROR (AgentUtf8ToUcs2 (Val, &WideVal))) {
      StrnCpyS (Config->FontPath, sizeof (Config->FontPath) / sizeof (CHAR16), WideVal, (sizeof (Config->FontPath) / sizeof (CHAR16)) - 1);
      FreePool (WideVal);
    }
  } else if (AgentAsciiStriCmp (Key, "timeout_sec") == 0) {
    Config->TimeoutSec = ParseUint32Value (Val, 180);
    if (Config->TimeoutSec < 5) {
      Config->TimeoutSec = 5;
    }
  } else if (AgentAsciiStriCmp (Key, "max_steps") == 0) {
    Config->MaxSteps = ParseUint32Value (Val, 32);
    if ((Config->MaxSteps == 0) || (Config->MaxSteps > 64)) {
      Config->MaxSteps = 32;
    }
  } else if (AgentAsciiStriCmp (Key, "max_tokens") == 0) {
    UINT32  Tok = ParseUint32Value (Val, 32768);
    if (Tok > 0U) {
      if (Tok < 256U) {
        Tok = 256U;
      } else if (Tok > 65536U) {
        Tok = 65536U;
      }
    }

    Config->MaxTokens = Tok;
  } else if ((AgentAsciiStriCmp (Key, "reasoning_effort") == 0) ||
             (AgentAsciiStriCmp (Key, "reasoning") == 0))
  {
    UINT8  Eff = AGENT_REASONING_OFF;
    if (AgentParseReasoningEffort (Val, &Eff)) {
      Config->ReasoningEffort = Eff;
    }
  } else if ((AgentAsciiStriCmp (Key, "context_kb") == 0) ||
             (AgentAsciiStriCmp (Key, "max_context_kb") == 0) ||
             (AgentAsciiStriCmp (Key, "context_size_kb") == 0))
  {
    UINT32  Kb = ParseUint32Value (Val, 256);
    if (Kb < 8U) {
      Kb = 8U;
    } else if (Kb > 1024U) {
      Kb = 1024U;
    }

    Config->ContextMaxKb = Kb;
  } else if ((AgentAsciiStriCmp (Key, "max_context_bytes") == 0) ||
             (AgentAsciiStriCmp (Key, "context_bytes") == 0))
  {
    UINT32  Bytes = ParseUint32Value (Val, 256U * 1024U);
    UINT32  Kb    = (Bytes + 1023U) / 1024U;
    if (Kb < 8U) {
      Kb = 8U;
    } else if (Kb > 1024U) {
      Kb = 1024U;
    }

    Config->ContextMaxKb = Kb;
  } else if (AgentAsciiStriCmp (Key, "auto_compact") == 0) {
    Config->AutoCompact = ParseBoolValue (Val);
  } else if ((AgentAsciiStriCmp (Key, "stream") == 0) ||
             (AgentAsciiStriCmp (Key, "sse_stream") == 0))
  {
    Config->StreamEnabled = ParseBoolValue (Val);
  } else if (AgentAsciiStriCmp (Key, "tls_verify") == 0) {
    Config->DefaultTlsVerify = ParseBoolValue (Val);
    Config->TlsVerify        = Config->DefaultTlsVerify;
  } else if (AgentAsciiStriCmp (Key, "read_only") == 0) {
    Config->ReadOnlyMode = ParseBoolValue (Val);
  } else if (AgentAsciiStriCmp (Key, "auto_approve") == 0) {
    Config->AutoApprove = ParseBoolValue (Val);
  } else if (AgentAsciiStriCmp (Key, "allow_tools") == 0) {
    CopyAsciiSafe (Config->AllowTools, sizeof (Config->AllowTools), Val);
  } else if (AgentAsciiStriCmp (Key, "ask_tools") == 0) {
    CopyAsciiSafe (Config->AskTools, sizeof (Config->AskTools), Val);
  } else if (AgentAsciiStriCmp (Key, "deny_tools") == 0) {
    CopyAsciiSafe (Config->DenyTools, sizeof (Config->DenyTools), Val);
  } else if ((AgentAsciiStriCmp (Key, "http_proxy") == 0) ||
             (AgentAsciiStriCmp (Key, "proxy") == 0))
  {
    CopyAsciiSafe (Config->HttpProxy, sizeof (Config->HttpProxy), Val);
  } else if (AgentAsciiStriCmp (Key, "prefer_ipv6") == 0) {
    Config->PreferIpv6 = ParseBoolValue (Val);
  } else if (AgentAsciiStriCmp (Key, "use_static_ip") == 0) {
    Config->UseStaticIp = ParseBoolValue (Val);
  } else if (AgentAsciiStriCmp (Key, "local_ip") == 0) {
    if (ParseIpv4Address (Val, Config->LocalIp)) {
      Config->UseStaticIp = TRUE;
    }
  } else if (AgentAsciiStriCmp (Key, "subnet_mask") == 0) {
    ParseIpv4Address (Val, Config->SubnetMask);
  } else if (AgentAsciiStriCmp (Key, "gateway_ip") == 0) {
    ParseIpv4Address (Val, Config->GatewayIp);
  } else if (AgentAsciiStriCmp (Key, "dns_ip") == 0) {
    ParseIpv4Address (Val, Config->DnsIp);
  } else if (AgentAsciiStriCmp (Key, "display_mode") == 0) {
    if (AgentAsciiStriCmp (Val, "auto") == 0) {
      Config->DisplayMode = -1;
    } else if ((*Val >= '0') && (*Val <= '9')) {
      Config->DisplayMode = (INT32)ParseUint32Value (Val, 0);
    }
  } else if (AgentAsciiStriCmp (Key, "display_aspect") == 0) {
    UINT32  Ar = 0;
    if (AgentParseDisplayAspect1000 (Val, &Ar)) {
      Config->DisplayAspect1000 = Ar;
    }
  } else if ((AgentAsciiStriCmp (Key, "language") == 0) ||
             (AgentAsciiStriCmp (Key, "lang") == 0))
  {
    CHAR8  Norm[16];
    if (AgentNormalizeLanguageTag (Val, Norm, sizeof (Norm))) {
      CopyAsciiSafe (Config->Language, sizeof (Config->Language), Norm);
    }
  } else if (AgentAsciiStriCmp (Key, "display_scale") == 0) {
    UINT32  Scale = 0;
    if (AgentParseDisplayScalePct (Val, &Scale)) {
      Config->DisplayScalePct = Scale;
    }
  } else if (AgentAsciiStriCmp (Key, "touchpad_natural_scroll") == 0) {
    Config->TouchpadNaturalScroll = ParseBoolValue (Val);
  }
}

EFI_STATUS
AgentConfigLoad (
  IN OUT AGENT_CONFIG  *Config
  )
{
  EFI_STATUS         Status;
  VOID               *FileBuf;
  UINTN              FileSize;
  CONST CHAR16       *UsedPath;
  CHAR8              *Text;
  CHAR8              *Line;
  CHAR8              *NextLine;
  CHAR8              *Eq;
  CHAR8              *Key;
  CHAR8              *Val;
  UINTN              ValLen;
  LLM_SECTION_ACCUM  *Sec;

  if (Config == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  AgentConfigInitDefaults (Config);

  FileBuf  = NULL;
  FileSize = 0;
  UsedPath = AGENT_CONFIG_PRIMARY_PATH;
  Status   = AgentReadFileFromEsp (UsedPath, 64 * 1024, &FileBuf, &FileSize);
  if (EFI_ERROR (Status)) {
    UsedPath = AGENT_CONFIG_FALLBACK_PATH;
    Status   = AgentReadFileFromEsp (UsedPath, 64 * 1024, &FileBuf, &FileSize);
  }

  if (EFI_ERROR (Status) || (FileBuf == NULL)) {
    AgentConfigSelectModel (Config, 0);
    return Status;
  }

  Sec = AllocateZeroPool (sizeof (*Sec));
  if (Sec == NULL) {
    FreePool (FileBuf);
    return EFI_OUT_OF_RESOURCES;
  }

  Text = (CHAR8 *)FileBuf;
  // Strip UTF-8 BOM if present.
  if ((FileSize >= 3) && ((UINT8)Text[0] == 0xEF) && ((UINT8)Text[1] == 0xBB) && ((UINT8)Text[2] == 0xBF)) {
    Text += 3;
  }

  Line = Text;
  while ((Line != NULL) && (*Line != '\0')) {
    NextLine = Line;
    while ((*NextLine != '\0') && (*NextLine != '\n') && (*NextLine != '\r')) {
      NextLine++;
    }

    if (*NextLine != '\0') {
      *NextLine = '\0';
      NextLine++;
      while ((*NextLine == '\n') || (*NextLine == '\r')) {
        NextLine++;
      }
    } else {
      NextLine = NULL;
    }

    Line = AgentTrimAscii (Line);
    if (*Line == '\0' || *Line == '#' || *Line == ';') {
      Line = NextLine;
      continue;
    }

    if (*Line == '[') {
      CHAR8  *Close = Line + 1;
      CHAR8  *SecName;
      while ((*Close != '\0') && (*Close != ']')) {
        Close++;
      }

      if (*Close == ']') {
        *Close = '\0';
      }

      SecName = AgentTrimAscii (Line + 1);
      FlushSectionModels (Config, Sec);

      if (AgentAsciiStriCmp (SecName, "llm") == 0) {
        Sec->Active = TRUE;
        CopyAsciiSafe (Sec->Provider, sizeof (Sec->Provider), "default");
      } else if ((AgentAsciiStrniCmp (SecName, "llm.", 4) == 0) && (SecName[4] != '\0')) {
        Sec->Active = TRUE;
        CopyAsciiSafe (Sec->Provider, sizeof (Sec->Provider), SecName + 4);
      } else if ((AgentAsciiStrniCmp (SecName, "provider.", 9) == 0) && (SecName[9] != '\0')) {
        Sec->Active = TRUE;
        CopyAsciiSafe (Sec->Provider, sizeof (Sec->Provider), SecName + 9);
      } else {
        Sec->Active = FALSE;
      }

      Line = NextLine;
      continue;
    }

    Eq = Line;
    while ((*Eq != '\0') && (*Eq != '=')) {
      Eq++;
    }

    if (*Eq == '=') {
      *Eq    = '\0';
      Key    = AgentTrimAscii (Line);
      Val    = AgentTrimAscii (Eq + 1);
      ValLen = AsciiStrLen (Val);
      if ((ValLen >= 2) &&
          (((Val[0] == '"') && (Val[ValLen - 1] == '"')) ||
           ((Val[0] == '\'') && (Val[ValLen - 1] == '\''))))
      {
        Val[ValLen - 1] = '\0';
        Val++;
      }

      if (Sec->Active) {
        if (AgentAsciiStriCmp (Key, "api_url") == 0) {
          NormalizeChatApiUrl (Val, Sec->ApiUrl, sizeof (Sec->ApiUrl));
          if (AgentAsciiStriCmp (Sec->Provider, "default") == 0) {
            CopyAsciiSafe (Config->ApiUrl, sizeof (Config->ApiUrl), Sec->ApiUrl);
          }
        } else if (AgentAsciiStriCmp (Key, "api_key") == 0) {
          CopyAsciiSafe (Sec->ApiKey, sizeof (Sec->ApiKey), Val);
          if (AgentAsciiStriCmp (Sec->Provider, "default") == 0) {
            CopyAsciiSafe (Config->ApiKey, sizeof (Config->ApiKey), Val);
          }
        } else if (AgentAsciiStriCmp (Key, "tls_verify") == 0) {
          Sec->HasTlsOverride = TRUE;
          Sec->TlsVerify      = ParseBoolValue (Val);
          if (AgentAsciiStriCmp (Sec->Provider, "default") == 0) {
            Config->TlsVerify = Sec->TlsVerify;
          }
        } else if ((AgentAsciiStriCmp (Key, "model") == 0) || (AgentAsciiStriCmp (Key, "models") == 0)) {
          AddCommaSeparatedModels (Sec, Val);
          if ((AgentAsciiStriCmp (Sec->Provider, "default") == 0) && (Sec->ModelNameCount > 0)) {
            CopyAsciiSafe (Config->Model, sizeof (Config->Model), Sec->ModelNames[0]);
          }
        }
      } else {
        ApplyGlobalKeyValue (Config, Key, Val);
      }
    }

    Line = NextLine;
  }

  FlushSectionModels (Config, Sec);
  FreePool (Sec);

  if ((Config->ModelCount == 0) && (Config->Model[0] != '\0')) {
    AGENT_MODEL_PROFILE  *Prof = &Config->Models[0];
    CopyAsciiSafe (Prof->Provider, sizeof (Prof->Provider), "default");
    CopyAsciiSafe (Prof->Model, sizeof (Prof->Model), Config->Model);
    NormalizeChatApiUrl (Config->ApiUrl, Prof->ApiUrl, sizeof (Prof->ApiUrl));
    CopyAsciiSafe (Prof->ApiKey, sizeof (Prof->ApiKey), Config->ApiKey);
    Config->ModelCount = 1;
  }

  if (Config->ModelCount > 0) {
    AgentConfigSelectModel (Config, 0);
  }

  Config->LoadedFromFile = TRUE;
  StrnCpyS (Config->LoadedPath, sizeof (Config->LoadedPath) / sizeof (CHAR16), UsedPath, (sizeof (Config->LoadedPath) / sizeof (CHAR16)) - 1);
  FreePool (FileBuf);
  return EFI_SUCCESS;
}

BOOLEAN
AgentConfigSelectModel (
  IN OUT AGENT_CONFIG  *Config,
  IN     UINTN         Index
  )
{
  CONST AGENT_MODEL_PROFILE  *P;

  if ((Config == NULL) || (Index >= Config->ModelCount)) {
    return FALSE;
  }

  P                      = &Config->Models[Index];
  Config->ActiveModelIdx = Index;
  CopyAsciiSafe (Config->Model, sizeof (Config->Model), P->Model);
  CopyAsciiSafe (Config->ApiUrl, sizeof (Config->ApiUrl), P->ApiUrl);
  CopyAsciiSafe (Config->ApiKey, sizeof (Config->ApiKey), P->ApiKey);
  if (P->HasTlsOverride) {
    Config->TlsVerify = P->TlsVerify;
  } else {
    Config->TlsVerify = Config->DefaultTlsVerify;
  }

  return TRUE;
}

BOOLEAN
AgentConfigSelectModelByName (
  IN OUT AGENT_CONFIG  *Config,
  IN     CONST CHAR8   *Selector
  )
{
  UINTN        Idx;
  CONST CHAR8  *Trim;
  BOOLEAN      AllDigits = TRUE;
  UINTN        OneBased  = 0;
  CONST CHAR8  *Slash;

  if ((Config == NULL) || (Selector == NULL) || (*Selector == '\0') || (Config->ModelCount == 0)) {
    return FALSE;
  }

  Trim = Selector;
  while (*Trim == ' ') {
    Trim++;
  }

  if (*Trim == '\0') {
    return FALSE;
  }

  for (Idx = 0; Trim[Idx] != '\0'; Idx++) {
    if ((Trim[Idx] < '0') || (Trim[Idx] > '9')) {
      AllDigits = FALSE;
      break;
    }

    OneBased = OneBased * 10 + (UINTN)(Trim[Idx] - '0');
  }

  if (AllDigits && (OneBased >= 1) && (OneBased <= Config->ModelCount)) {
    return AgentConfigSelectModel (Config, OneBased - 1);
  }

  // Match "provider/model" if '/' is present
  Slash = Trim;
  while ((*Slash != '\0') && (*Slash != '/')) {
    Slash++;
  }

  if (*Slash == '/') {
    UINTN        ProvLen   = (UINTN)(Slash - Trim);
    CONST CHAR8  *ModelStr = Slash + 1;
    for (Idx = 0; Idx < Config->ModelCount; Idx++) {
      if ((AsciiStrLen (Config->Models[Idx].Provider) == ProvLen) &&
          (AgentAsciiStrniCmp (Config->Models[Idx].Provider, Trim, ProvLen) == 0) &&
          (AgentAsciiStriCmp (Config->Models[Idx].Model, ModelStr) == 0))
      {
        return AgentConfigSelectModel (Config, Idx);
      }
    }
  }

  // Exact case-insensitive model name match
  for (Idx = 0; Idx < Config->ModelCount; Idx++) {
    if (AgentAsciiStriCmp (Config->Models[Idx].Model, Trim) == 0) {
      return AgentConfigSelectModel (Config, Idx);
    }
  }

  // Unique/first substring match
  for (Idx = 0; Idx < Config->ModelCount; Idx++) {
    if (AgentAsciiStriStr (Config->Models[Idx].Model, Trim) != NULL) {
      return AgentConfigSelectModel (Config, Idx);
    }
  }

  return FALSE;
}

VOID
AgentConfigFormatModels (
  IN  CONST AGENT_CONFIG  *Config,
  OUT AGENT_STRBUF        *OutBuf
  )
{
  UINTN  Idx;

  if ((Config == NULL) || (OutBuf == NULL)) {
    return;
  }

  if (Config->ModelCount == 0) {
    AgentStrBufAppendFmt (OutBuf, "Active model: %a (%a)\n", Config->Model, Config->ApiUrl);
    return;
  }

  AgentStrBufAppendFmt (OutBuf, "Configured AI Models (%u total, active #%u):\n", (UINT32)Config->ModelCount, (UINT32)(Config->ActiveModelIdx + 1));
  for (Idx = 0; Idx < Config->ModelCount; Idx++) {
    CONST AGENT_MODEL_PROFILE  *P = &Config->Models[Idx];
    AgentStrBufAppendFmt (
      OutBuf,
      "%a [%u] %a  (%a)\n",
      (Idx == Config->ActiveModelIdx) ? "*" : " ",
      (UINT32)(Idx + 1),
      P->Model,
      P->Provider
      );
  }

  AgentStrBufAppend (OutBuf, "Switch via '/model <num|name>' or click the model pill in the header bar.");
}

VOID
AgentConfigFormatSummary (
  IN  CONST AGENT_CONFIG  *Config,
  OUT AGENT_STRBUF        *OutBuf
  )
{
  CHAR8  MaskedKey[40];
  UINTN  KeyLen;
  CHAR8  *CaUtf8;

  if ((Config == NULL) || (OutBuf == NULL)) {
    return;
  }

  KeyLen = AsciiStrLen (Config->ApiKey);
  if (KeyLen == 0) {
    AsciiSPrint (MaskedKey, sizeof (MaskedKey), "<NOT SET>");
  } else if (KeyLen <= 8) {
    AsciiSPrint (MaskedKey, sizeof (MaskedKey), "********");
  } else {
    AsciiSPrint (
      MaskedKey,
      sizeof (MaskedKey),
      "%c%c%c%c...%c%c%c%c",
      Config->ApiKey[0],
      Config->ApiKey[1],
      Config->ApiKey[2],
      Config->ApiKey[3],
      Config->ApiKey[KeyLen - 4],
      Config->ApiKey[KeyLen - 3],
      Config->ApiKey[KeyLen - 2],
      Config->ApiKey[KeyLen - 1]
      );
  }

  CaUtf8 = NULL;
  AgentUcs2ToUtf8 (Config->CaCertPath, &CaUtf8);

  AgentStrBufAppendFmt (OutBuf, "API URL    : %a\n", Config->ApiUrl);
  if (Config->ModelCount > 1) {
    CONST CHAR8  *Prov = Config->Models[Config->ActiveModelIdx].Provider;
    AgentStrBufAppendFmt (
      OutBuf,
      "Model      : %a (%a, %u/%u -- use /model or click header)\n",
      Config->Model,
      Prov,
      (UINT32)(Config->ActiveModelIdx + 1),
      (UINT32)Config->ModelCount
      );
  } else {
    AgentStrBufAppendFmt (OutBuf, "Model      : %a\n", Config->Model);
  }

  AgentStrBufAppendFmt (OutBuf, "API Key    : %a\n", MaskedKey);
  AgentStrBufAppendFmt (OutBuf, "Language   : %a\n", Config->Language);
  AgentStrBufAppendFmt (OutBuf, "Reasoning  : %a\n", AgentReasoningEffortLabel (Config->ReasoningEffort));
  AgentStrBufAppendFmt (OutBuf, "CA Bundle  : %a\n", (CaUtf8 != NULL) ? CaUtf8 : "(none)");
  AgentStrBufAppendFmt (
    OutBuf,
    "TLS Verify : %a | ReadOnly: %a | AutoApprove: %a | Timeout: %us | MaxSteps: %u\n",
    Config->TlsVerify ? "ON" : "OFF",
    Config->ReadOnlyMode ? "ON" : "OFF",
    Config->AutoApprove ? "ON" : "OFF",
    Config->TimeoutSec,
    Config->MaxSteps
    );
  AgentStrBufAppendFmt (
    OutBuf,
    "Context    : %u KB (AutoCompact: %a) | MaxTokens: %u | Stream: %a\n",
    Config->ContextMaxKb,
    Config->AutoCompact ? "ON" : "OFF",
    Config->MaxTokens,
    Config->StreamEnabled ? "ON" : "OFF"
    );
  if (Config->HttpProxy[0] != '\0') {
    AgentStrBufAppendFmt (OutBuf, "HTTP Proxy : %a\n", Config->HttpProxy);
  }

  if ((Config->AllowTools[0] != '\0') || (Config->AskTools[0] != '\0') || (Config->DenyTools[0] != '\0')) {
    AgentStrBufAppendFmt (
      OutBuf,
      "Policy     : allow=[%a] ask=[%a] deny=[%a]\n",
      Config->AllowTools,
      Config->AskTools,
      Config->DenyTools
      );
  }

  if (Config->UseStaticIp) {
    AgentStrBufAppendFmt (
      OutBuf,
      "IPv4 Mode  : Static (%d.%d.%d.%d / %d.%d.%d.%d GW %d.%d.%d.%d)\n",
      Config->LocalIp[0], Config->LocalIp[1], Config->LocalIp[2], Config->LocalIp[3],
      Config->SubnetMask[0], Config->SubnetMask[1], Config->SubnetMask[2], Config->SubnetMask[3],
      Config->GatewayIp[0], Config->GatewayIp[1], Config->GatewayIp[2], Config->GatewayIp[3]
      );
  } else {
    AgentStrBufAppendFmt (OutBuf, "IP Mode    : DHCP (Auto, PreferIPv6=%a)\n", Config->PreferIpv6 ? "ON" : "OFF");
  }

  if (CaUtf8 != NULL) {
    FreePool (CaUtf8);
  }
}

CONST CHAR8 *
AgentReasoningEffortLabel (
  IN UINT8  Effort
  )
{
  switch (Effort) {
    case AGENT_REASONING_LOW:    return "Low";
    case AGENT_REASONING_MEDIUM: return "Medium";
    case AGENT_REASONING_HIGH:   return "High";
    case AGENT_REASONING_OFF:
    default:                     return "Off";
  }
}

CONST CHAR8 *
AgentReasoningEffortApiValue (
  IN UINT8  Effort
  )
{
  switch (Effort) {
    case AGENT_REASONING_LOW:    return "low";
    case AGENT_REASONING_MEDIUM: return "medium";
    case AGENT_REASONING_HIGH:   return "high";
    case AGENT_REASONING_OFF:
    default:                     return NULL;
  }
}

BOOLEAN
AgentParseReasoningEffort (
  IN  CONST CHAR8  *Val,
  OUT UINT8        *OutEffort
  )
{
  if ((Val == NULL) || (OutEffort == NULL)) {
    return FALSE;
  }

  while ((*Val == ' ') || (*Val == '\t')) {
    Val++;
  }

  if ((AgentAsciiStriCmp (Val, "off") == 0) ||
      (AgentAsciiStriCmp (Val, "none") == 0) ||
      (AsciiStrCmp (Val, "0") == 0))
  {
    *OutEffort = AGENT_REASONING_OFF;
    return TRUE;
  }

  if ((AgentAsciiStriCmp (Val, "low") == 0) || (AsciiStrCmp (Val, "1") == 0)) {
    *OutEffort = AGENT_REASONING_LOW;
    return TRUE;
  }

  if ((AgentAsciiStriCmp (Val, "medium") == 0) ||
      (AgentAsciiStriCmp (Val, "med") == 0) ||
      (AsciiStrCmp (Val, "2") == 0))
  {
    *OutEffort = AGENT_REASONING_MEDIUM;
    return TRUE;
  }

  if ((AgentAsciiStriCmp (Val, "high") == 0) || (AsciiStrCmp (Val, "3") == 0)) {
    *OutEffort = AGENT_REASONING_HIGH;
    return TRUE;
  }

  return FALSE;
}

BOOLEAN
AgentNormalizeLanguageTag (
  IN  CONST CHAR8  *Val,
  OUT CHAR8        *OutTag,
  IN  UINTN        OutSize
  )
{
  CONST CHAR8  *P;
  UINTN        Len = 0;

  if ((Val == NULL) || (OutTag == NULL) || (OutSize < 8)) {
    return FALSE;
  }

  while ((*Val == ' ') || (*Val == '\t')) {
    Val++;
  }

  if (*Val == '\0') {
    return FALSE;
  }

  if (AgentAsciiStriCmp (Val, "auto") == 0) {
    CopyAsciiSafe (OutTag, OutSize, "auto");
    return TRUE;
  }

  if ((AgentAsciiStriCmp (Val, "zh") == 0) ||
      (AgentAsciiStriCmp (Val, "zh-cn") == 0) ||
      (AgentAsciiStriCmp (Val, "zh_cn") == 0) ||
      (AgentAsciiStriCmp (Val, "cn") == 0) ||
      (AgentAsciiStriCmp (Val, "chinese") == 0))
  {
    CopyAsciiSafe (OutTag, OutSize, "zh-CN");
    return TRUE;
  }

  if ((AgentAsciiStriCmp (Val, "en") == 0) ||
      (AgentAsciiStriCmp (Val, "en-us") == 0) ||
      (AgentAsciiStriCmp (Val, "en_us") == 0) ||
      (AgentAsciiStriCmp (Val, "english") == 0))
  {
    CopyAsciiSafe (OutTag, OutSize, "en-US");
    return TRUE;
  }

  // Accept any valid RFC 4646 ASCII tag ([A-Za-z0-9-]) defined in .uni
  for (P = Val; *P != '\0'; P++) {
    BOOLEAN  Ok = ((*P >= 'a') && (*P <= 'z')) ||
                  ((*P >= 'A') && (*P <= 'Z')) ||
                  ((*P >= '0') && (*P <= '9')) ||
                  (*P == '-');
    if (!Ok || (Len + 1 >= OutSize)) {
      return FALSE;
    }

    OutTag[Len++] = *P;
  }

  OutTag[Len] = '\0';
  return (Len >= 2);
}
