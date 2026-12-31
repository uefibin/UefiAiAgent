/** @file
  Entry point for UEFI Native AI Agent Application (UefiAiAgent.efi).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentCommon.h"
#include "AgentConfig.h"
#include "AgentHttp.h"
#include "AgentTools.h"
#include "AgentUi.h"
#include "AgentCore.h"
#include "AgentSession.h"
#include "AgentJson.h"
#include "AgentStrings.h"

STATIC
VOID
CollectBasicTelemetry (
  OUT AGENT_TELEMETRY  *Tel
  )
{
  ZeroMem (Tel, sizeof (AGENT_TELEMETRY));
  AsciiSPrint (
    Tel->UefiVersion,
    sizeof (Tel->UefiVersion),
    "%u.%u",
    (UINT32)(gST->Hdr.Revision >> 16),
    (UINT32)(gST->Hdr.Revision & 0xFFFF)
    );

  if (gST->FirmwareVendor != NULL) {
    CHAR8  *VendorUtf8 = NULL;
    if (!EFI_ERROR (AgentUcs2ToUtf8 (gST->FirmwareVendor, &VendorUtf8))) {
      AsciiSPrint (Tel->FirmwareVendor, sizeof (Tel->FirmwareVendor), "%a", VendorUtf8);
      FreePool (VendorUtf8);
    }
  }
}

STATIC
VOID
CollectHwTelemetry (
  IN OUT AGENT_TELEMETRY  *Tel
  )
{
  AGENT_STRBUF  Buf;
  JSON_VALUE    *Root;
  INT64         Num;

  if (!EFI_ERROR (AgentStrBufInit (&Buf, 1024))) {
    if (!EFI_ERROR (AgentToolsExecute ("mem_map", "{}", &Buf)) &&
        !EFI_ERROR (JsonParse (Buf.Data, Buf.Length, &Root)))
    {
      if (JsonGetInt (JsonGetObjectField (Root, "usable_ram_mb"), &Num)) {
        Tel->TotalRamMb = (UINT64)Num;
      }

      JsonFree (Root);
    }

    AgentStrBufClear (&Buf);
    if (!EFI_ERROR (AgentToolsExecute ("pci_scan", "{}", &Buf)) &&
        !EFI_ERROR (JsonParse (Buf.Data, Buf.Length, &Root)))
    {
      if (JsonGetInt (JsonGetObjectField (Root, "total"), &Num)) {
        Tel->PciDeviceCount = (UINTN)Num;
      }

      JsonFree (Root);
    }

    AgentStrBufFree (&Buf);
  }
}

STATIC
VOID
CollectNetTelemetry (
  IN OUT AGENT_TELEMETRY  *Tel
  )
{
  AGENT_STRBUF  Buf;

  if (!EFI_ERROR (AgentStrBufInit (&Buf, 1024))) {
    if (!EFI_ERROR (AgentToolsExecute ("net_status", "{}", &Buf)) && (Buf.Data != NULL)) {
      AgentNetSelectBestInterface (
        Buf.Data,
        Tel->Ipv4Addr,
        sizeof (Tel->Ipv4Addr),
        &Tel->LinkUp,
        NULL
        );
    }

    AgentStrBufFree (&Buf);
  }
}

STATIC
VOID
EFIAPI
OnStartupStage (
  IN CONST CHAR8  *StageText,
  IN VOID         *Context
  )
{
  (VOID)Context;
  if (StageText != NULL) {
    AgentUiSetStatus (StageText, TRUE);
    AgentUiRender ();
  }
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS          Status;
  EFI_STATUS          NetSt;
  AGENT_CONFIG        *Config;
  AGENT_TLS_CA_STATE  CaState;
  AGENT_TELEMETRY     Telemetry;
  AGENT_CORE_CTX      *CoreCtx;
  CHAR8               *InputLine;
  BOOLEAN             QuitFlag;
  AGENT_STRBUF        Banner;

  (VOID)ImageHandle;
  (VOID)SystemTable;

  // Disable UEFI 5-minute boot watchdog so interactive AI sessions never reset unexpectedly.
  gBS->SetWatchdogTimer (0, 0, 0, NULL);

  Config    = AllocateZeroPool (sizeof (AGENT_CONFIG));
  CoreCtx   = AllocateZeroPool (sizeof (AGENT_CORE_CTX));
  InputLine = AllocateZeroPool (512);
  if ((Config == NULL) || (CoreCtx == NULL) || (InputLine == NULL)) {
    if (Config != NULL) FreePool (Config);
    if (CoreCtx != NULL) FreePool (CoreCtx);
    if (InputLine != NULL) FreePool (InputLine);
    return EFI_OUT_OF_RESOURCES;
  }

  AgentConfigLoad (Config);
  AgentStrInit (Config->Language);
  CollectBasicTelemetry (&Telemetry);
  AgentRuntimeLogInit ("UefiAiAgent");
  AgentRuntimeLog (
    "BOOT",
    "vendor=%a model=%a stream=%u ro=%u ctx_kb=%u",
    Telemetry.FirmwareVendor,
    Config->Model,
    Config->StreamEnabled ? 1U : 0U,
    Config->ReadOnlyMode ? 1U : 0U,
    Config->ContextMaxKb
    );

  // Bring up GOP UI immediately so the user sees the interface without waiting on DHCP/USB.
  AgentUiInit (Config);
  AgentUiSetTelemetry (&Telemetry);
  AgentCoreInit (CoreCtx, Config);
  AgentUiSetStatus (AgentStr (STRING_TOKEN (STR_STAGE_INIT_SYS)), TRUE);
  AgentUiRender ();

  AgentUiSetBusyPump (TRUE);
  CollectHwTelemetry (&Telemetry);
  AgentUiSetTelemetry (&Telemetry);

  OnStartupStage (AgentStr (STRING_TOKEN (STR_STAGE_LOAD_CA)), NULL);
  ZeroMem (&CaState, sizeof (CaState));
  AgentTlsLoadCaBundle (Config, &CaState);
  Telemetry.TlsReady = CaState.CaLoaded;
  AsciiSPrint (Telemetry.TlsCaStatus, sizeof (Telemetry.TlsCaStatus), "%a", CaState.Summary);
  AgentUiSetTelemetry (&Telemetry);

  OnStartupStage (AgentStr (STRING_TOKEN (STR_STAGE_INIT_NET)), NULL);
  NetSt = AgentNetEnsureConnectedEx (Config, TRUE, OnStartupStage, AgentUiPollCancel, NULL);

  CollectNetTelemetry (&Telemetry);
  AgentRuntimeLog (
    "NET",
    "init=%r link=%u ip=%a tls_ca=%u",
    NetSt,
    Telemetry.LinkUp ? 1U : 0U,
    Telemetry.Ipv4Addr,
    CaState.CaLoaded ? 1U : 0U
    );
  AgentUiSetTelemetry (&Telemetry);
  AgentUiRefreshPointers ();
  AgentUiSetBusyPump (FALSE);
  AgentUiSetStatus ("READY", FALSE);

  if (!EFI_ERROR (AgentStrBufInit (&Banner, 1024))) {
    AgentStrBufAppendFmt (&Banner, "UEFI Native AI Agent initialized (GOP + HTTPS/TLS + %u Hardware/UEFI/HII/Lua Tools).\n", (UINT32)AgentToolsCount ());
    if (!Config->LoadedFromFile) {
      AgentStrBufAppend (&Banner, "NOTE: \\EFI\\AiAgent\\agent.ini not found; using built-in defaults.\n");
    }

    if (Config->ApiKey[0] == '\0') {
      AgentStrBufAppend (&Banner, "TIP : Set api_key in \\EFI\\AiAgent\\agent.ini to chat with public HTTPS LLMs.\n");
    }

    if (!CaState.CaLoaded && Config->TlsVerify) {
      AgentStrBufAppend (&Banner, "TIP : Place Root CA bundle at \\EFI\\AiAgent\\cacerts.esl for HTTPS verification.\n");
    }

    if (NetSt == EFI_ABORTED) {
      AgentStrBufAppend (&Banner, "NOTE: Startup network wait skipped by user. Run '/reconnect' when ready.\n");
    }

    {
      EFI_TIME  Now;
      ZeroMem (&Now, sizeof (Now));
      if (!EFI_ERROR (gRT->GetTime (&Now, NULL)) && (Now.Year < 2024)) {
        AgentStrBufAppendFmt (
          &Banner,
          "WARN: BIOS clock is %04u-%02u-%02u (<2024); HTTPS cert date check auto-relaxed. Set BIOS time for strict TLS.\n",
          (UINT32)Now.Year,
          (UINT32)Now.Month,
          (UINT32)Now.Day
          );
      }
    }

    {
      UINTN                    LatestSlot = 0;
      AGENT_SESSION_SLOT_INFO  SlotInfo;
      if (AgentSessionFindLatestSlot (&LatestSlot, &SlotInfo) && SlotInfo.Exists) {
        AgentStrBufAppendFmt (
          &Banner,
          "TIP : Saved session #%u in NVRAM (%u msgs, %a). Type '/resume' to restore.\n",
          (UINT32)(LatestSlot + 1),
          (UINT32)SlotInfo.MsgCount,
          (SlotInfo.Title[0] != '\0') ? SlotInfo.Title : "(session)"
          );
      }
    }

    AgentStrBufAppend (&Banner, "Try '/help', '/run sys_info', '/run pci_scan', or ask a natural-language question.");
    AgentUiAppendMessage (MSG_SYSTEM, "WELCOME", Banner.Data);
    AgentStrBufFree (&Banner);
  }

  if ((NetSt != EFI_ABORTED) &&
      (!Telemetry.LinkUp ||
       (Telemetry.Ipv4Addr[0] == '\0') ||
       (AsciiStrCmp (Telemetry.Ipv4Addr, "0.0.0.0") == 0)))
  {
    CONST CHAR8  *Dbg = AgentNetGetLastDebugLog ();
    if ((Dbg != NULL) && (*Dbg != '\0')) {
      AgentUiAppendMessage (MSG_SYSTEM, "NET DEBUG (\\EFI\\AiAgent\\netdebug.log)", Dbg);
    }
  }

  AgentUiRender ();

  while (!CoreCtx->QuitRequested) {
    QuitFlag = FALSE;
    Status   = AgentUiReadLine (InputLine, 512, &QuitFlag);
    if (EFI_ERROR (Status) || QuitFlag) {
      break;
    }

    AgentCoreProcessInput (CoreCtx, InputLine);
    AgentUiRender ();
  }

  AgentRuntimeLog ("EXIT", "clean shutdown");
  AgentCoreShutdown (CoreCtx);
  AgentUiShutdown ();
  AgentStrShutdown ();
  AgentTlsFreeCaBundle ();

  FreePool (InputLine);
  FreePool (CoreCtx);
  FreePool (Config);
  gBS->SetWatchdogTimer (300, 0, 0, NULL);
  return EFI_SUCCESS;
}
