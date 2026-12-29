/** @file
  UefiMcpDxe resident UEFI_DRIVER entry point, ExitBootServices handler,
  Unload handler, mcp.ini loader, and TPL_APPLICATION WaitForEvent trampoline.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "McpInternal.h"
#include <Library/UefiLib.h>
#include <Protocol/LoadedImage.h>
#include <Guid/EventGroup.h>

// Singleton protocol GUID marking UefiMcpDxe as resident.
STATIC EFI_GUID  mUefiMcpMarkerGuid = {
  0x4c9e3d21, 0x7a8f, 0x4b12, { 0x91, 0x3a, 0x5d, 0x62, 0x8e, 0x74, 0x10, 0xab }
};

STATIC MCP_CONFIG         mMcpConfig;
STATIC EFI_HANDLE         mImageHandle       = NULL;
STATIC EFI_EVENT          mPollTimer         = NULL;
STATIC EFI_EVENT          mWakeAppEvent      = NULL;
STATIC EFI_EVENT          mExitBsEvent       = NULL;
STATIC EFI_WAIT_FOR_EVENT mOrigWaitForEvent  = NULL;
STATIC volatile BOOLEAN   mInWaitHook        = FALSE;
STATIC BOOLEAN            mCleanedUp         = FALSE;

// Minimal cancel stub required by shared ToolLua.c (no GUI in headless daemon).
BOOLEAN
EFIAPI
AgentUiPollCancel (
  IN VOID  *Context
  )
{
  (VOID)Context;
  return FALSE;
}

STATIC
BOOLEAN
ParseBoolSimple (
  IN CONST CHAR8  *Val
  )
{
  return (AgentAsciiStriCmp (Val, "1") == 0) ||
         (AgentAsciiStriCmp (Val, "true") == 0) ||
         (AgentAsciiStriCmp (Val, "yes") == 0) ||
         (AgentAsciiStriCmp (Val, "on") == 0);
}

STATIC
VOID
LoadMcpConfig (
  OUT MCP_CONFIG  *Cfg
  )
{
  VOID   *Buf  = NULL;
  UINTN  Size  = 0;
  CHAR8  *Text;
  CHAR8  *Line;

  ZeroMem (Cfg, sizeof (*Cfg));
  Cfg->Port           = MCP_DEFAULT_PORT;
  Cfg->ReadOnlyMode   = FALSE;
  Cfg->AutoConnectNet = TRUE;

  if (EFI_ERROR (AgentReadFileFromEsp (MCP_CONFIG_PATH, 16U * 1024U, &Buf, &Size)) || (Buf == NULL) || (Size == 0)) {
    if (Buf != NULL) {
      FreePool (Buf);
    }

    return;
  }

  Text = (CHAR8 *)Buf;
  if ((Size >= 3) && ((UINT8)Text[0] == 0xEF) && ((UINT8)Text[1] == 0xBB) && ((UINT8)Text[2] == 0xBF)) {
    Text += 3;
  }

  Line = Text;
  while (*Line != '\0') {
    CHAR8  *Next = Line;
    CHAR8  *Trim;
    CHAR8  *Eq;

    while ((*Next != '\0') && (*Next != '\n') && (*Next != '\r')) {
      Next++;
    }

    if (*Next != '\0') {
      *Next++ = '\0';
      while ((*Next == '\n') || (*Next == '\r')) {
        Next++;
      }
    }

    Trim = AgentTrimAscii (Line);
    if ((*Trim == '\0') || (*Trim == '#') || (*Trim == ';') || (*Trim == '[')) {
      Line = Next;
      continue;
    }

    Eq = Trim;
    while ((*Eq != '\0') && (*Eq != '=')) {
      Eq++;
    }

    if (*Eq == '=') {
      CHAR8  *Key;
      CHAR8  *Val;
      *Eq = '\0';
      Key = AgentTrimAscii (Trim);
      Val = AgentTrimAscii (Eq + 1);
      if (AgentAsciiStriCmp (Key, "port") == 0) {
        UINT64  P = 0;
        if (AgentParseUint64 (Val, &P) && (P > 0) && (P <= 65535)) {
          Cfg->Port = (UINT16)P;
        }
      } else if (AgentAsciiStriCmp (Key, "read_only") == 0) {
        Cfg->ReadOnlyMode = ParseBoolSimple (Val);
      } else if (AgentAsciiStriCmp (Key, "auto_connect_net") == 0) {
        Cfg->AutoConnectNet = ParseBoolSimple (Val);
      } else if (AgentAsciiStriCmp (Key, "token") == 0) {
        UINTN  Len = AsciiStrLen (Val);
        if (Len >= sizeof (Cfg->AuthToken)) {
          Len = sizeof (Cfg->AuthToken) - 1;
        }

        CopyMem (Cfg->AuthToken, Val, Len);
        Cfg->AuthToken[Len] = '\0';
      }
    }

    Line = Next;
  }

  FreePool (Buf);
}

STATIC
INTN
FindKeyWaitEventIndex (
  IN UINTN      NumberOfEvents,
  IN EFI_EVENT  *UserEvents
  )
{
  EFI_EVENT  ConInEv   = (gST->ConIn != NULL) ? gST->ConIn->WaitForKey : NULL;
  EFI_EVENT  ConInExEv = McpGetConInExWaitEvent ();
  UINTN      I;

  for (I = 0; I < NumberOfEvents; I++) {
    if (((ConInEv != NULL) && (UserEvents[I] == ConInEv)) ||
        ((ConInExEv != NULL) && (UserEvents[I] == ConInExEv)))
    {
      return (INTN)I;
    }
  }

  return -1;
}

STATIC
EFI_STATUS
EFIAPI
HookedWaitForEvent (
  IN  UINTN      NumberOfEvents,
  IN  EFI_EVENT  *UserEvents,
  OUT UINTN      *Index
  )
{
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;

  if ((mOrigWaitForEvent == NULL) || (Index == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_CALLBACK);
  gBS->RestoreTPL (OldTpl);

  if ((OldTpl != TPL_APPLICATION) || mInWaitHook || (mWakeAppEvent == NULL) || (NumberOfEvents == 0) || (NumberOfEvents >= 32U)) {
    return mOrigWaitForEvent (NumberOfEvents, UserEvents, Index);
  }

  mInWaitHook = TRUE;
  while (TRUE) {
    EFI_EVENT  LocalEvents[32];
    UINTN      WokenIdx = 0;
    INTN       KeyIdx;

    if (McpHasInjectedKeys ()) {
      KeyIdx = FindKeyWaitEventIndex (NumberOfEvents, UserEvents);
      if (KeyIdx >= 0) {
        *Index      = (UINTN)KeyIdx;
        mInWaitHook = FALSE;
        return EFI_SUCCESS;
      }
    }

    if (McpTcpHasPendingRequest ()) {
      McpTcpProcessPendingAtAppTpl ();
      if (McpHasInjectedKeys ()) {
        KeyIdx = FindKeyWaitEventIndex (NumberOfEvents, UserEvents);
        if (KeyIdx >= 0) {
          *Index      = (UINTN)KeyIdx;
          mInWaitHook = FALSE;
          return EFI_SUCCESS;
        }
      }
    }

    CopyMem (LocalEvents, UserEvents, NumberOfEvents * sizeof (EFI_EVENT));
    LocalEvents[NumberOfEvents] = mWakeAppEvent;
    Status = mOrigWaitForEvent (NumberOfEvents + 1U, LocalEvents, &WokenIdx);
    if (EFI_ERROR (Status)) {
      mInWaitHook = FALSE;
      return Status;
    }

    if (WokenIdx == NumberOfEvents) {
      // Woken internally by mWakeAppEvent: run pending MCP request at TPL_APPLICATION.
      McpTcpProcessPendingAtAppTpl ();
      if (McpHasInjectedKeys ()) {
        KeyIdx = FindKeyWaitEventIndex (NumberOfEvents, UserEvents);
        if (KeyIdx >= 0) {
          *Index      = (UINTN)KeyIdx;
          mInWaitHook = FALSE;
          return EFI_SUCCESS;
        }
      }

      continue;
    }

    *Index      = WokenIdx;
    mInWaitHook = FALSE;
    return EFI_SUCCESS;
  }
}

STATIC
VOID
InstallWaitHook (
  VOID
  )
{
  EFI_TPL  OldTpl;

  if (mOrigWaitForEvent != NULL) {
    return;
  }

  OldTpl                = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  mOrigWaitForEvent     = gBS->WaitForEvent;
  gBS->WaitForEvent     = HookedWaitForEvent;
  gBS->Hdr.CRC32        = 0;
  gBS->CalculateCrc32 (gBS, gBS->Hdr.HeaderSize, &gBS->Hdr.CRC32);
  gBS->RestoreTPL (OldTpl);
}

STATIC
VOID
UninstallWaitHook (
  VOID
  )
{
  EFI_TPL  OldTpl;

  if (mOrigWaitForEvent == NULL) {
    return;
  }

  OldTpl            = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  gBS->WaitForEvent = mOrigWaitForEvent;
  mOrigWaitForEvent = NULL;
  gBS->Hdr.CRC32    = 0;
  gBS->CalculateCrc32 (gBS, gBS->Hdr.HeaderSize, &gBS->Hdr.CRC32);
  gBS->RestoreTPL (OldTpl);
}

STATIC
VOID
EFIAPI
OnPollTimer (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  McpTcpPollCallback ();
}

STATIC
VOID
CleanupResidentState (
  IN BOOLEAN  AtExitBootServices
  )
{
  if (mCleanedUp) {
    return;
  }

  mCleanedUp = TRUE;
  if (mPollTimer != NULL) {
    gBS->SetTimer (mPollTimer, TimerCancel, 0);
    gBS->CloseEvent (mPollTimer);
    mPollTimer = NULL;
  }

  UninstallWaitHook ();
  McpHooksUninstall ();

  if (!AtExitBootServices) {
    McpTcpShutdown ();
    if (mExitBsEvent != NULL) {
      gBS->CloseEvent (mExitBsEvent);
      mExitBsEvent = NULL;
    }

    if (mWakeAppEvent != NULL) {
      gBS->CloseEvent (mWakeAppEvent);
      mWakeAppEvent = NULL;
    }
  }
}

STATIC
VOID
EFIAPI
OnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  CleanupResidentState (TRUE);
}

EFI_STATUS
EFIAPI
UefiMcpDriverUnload (
  IN EFI_HANDLE  ImageHandle
  )
{
  VOID  *Dummy = NULL;

  CleanupResidentState (FALSE);
  if (!EFI_ERROR (gBS->HandleProtocol (ImageHandle, &mUefiMcpMarkerGuid, &Dummy))) {
    gBS->UninstallMultipleProtocolInterfaces (ImageHandle, &mUefiMcpMarkerGuid, Dummy, NULL);
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
UefiMcpDriverEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  VOID        *Existing = NULL;
  CHAR8       IpBuf[32];
  BOOLEAN     Listening = FALSE;
  UINTN       WaitMs;

  (VOID)SystemTable;

  Status = gBS->LocateProtocol (&mUefiMcpMarkerGuid, NULL, &Existing);
  if (!EFI_ERROR (Status)) {
    Print (L"UefiMcpDxe is already loaded.\r\n");
    return EFI_ALREADY_STARTED;
  }

  mImageHandle = ImageHandle;
  mCleanedUp   = FALSE;
  LoadMcpConfig (&mMcpConfig);
  AgentPolicySetReadOnlyMode (mMcpConfig.ReadOnlyMode);

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mImageHandle,
                  &mUefiMcpMarkerGuid,
                  &mMcpConfig,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->CreateEvent (0, TPL_CALLBACK, NULL, NULL, &mWakeAppEvent);
  if (EFI_ERROR (Status)) {
    UefiMcpDriverUnload (ImageHandle);
    return Status;
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  OnExitBootServices,
                  NULL,
                  &gEfiEventExitBootServicesGuid,
                  &mExitBsEvent
                  );
  if (EFI_ERROR (Status)) {
    UefiMcpDriverUnload (ImageHandle);
    return Status;
  }

  McpHooksInstall ();
  McpTcpInit (&mMcpConfig, mWakeAppEvent);
  InstallWaitHook ();

  Status = gBS->CreateEvent (
                  EVT_TIMER | EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  OnPollTimer,
                  NULL,
                  &mPollTimer
                  );
  if (!EFI_ERROR (Status) && (mPollTimer != NULL)) {
    gBS->SetTimer (mPollTimer, TimerPeriodic, 200000); // 20ms
  }

  // Wait briefly (up to 2.5s) for DHCP so we can print the bound IP once.
  for (WaitMs = 0; WaitMs < 2500; WaitMs += 100) {
    McpTcpPollCallback ();
    if (McpTcpGetListenInfo (IpBuf, sizeof (IpBuf), &Listening) && Listening && (AsciiStrCmp (IpBuf, "0.0.0.0") != 0)) {
      break;
    }

    gBS->Stall (100000);
  }

  McpTcpGetListenInfo (IpBuf, sizeof (IpBuf), &Listening);
  if (Listening) {
    Print (
      L"UefiMcpDxe v%a loaded: listening TCP %a:%u (tools=%u, ro=%d)\r\n",
      MCP_VERSION_STR,
      IpBuf,
      (UINT32)mMcpConfig.Port,
      (UINT32)(AgentToolsCount () + McpDiagToolsCount ()),
      mMcpConfig.ReadOnlyMode ? 1 : 0
      );
  } else {
    Print (
      L"UefiMcpDxe v%a loaded: waiting for network on TCP port %u (tools=%u, ro=%d)\r\n",
      MCP_VERSION_STR,
      (UINT32)mMcpConfig.Port,
      (UINT32)(AgentToolsCount () + McpDiagToolsCount ()),
      mMcpConfig.ReadOnlyMode ? 1 : 0
      );
  }

  return EFI_SUCCESS;
}
