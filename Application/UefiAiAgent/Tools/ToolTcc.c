/** @file
  Embedded TinyCC C-to-EFI compilation (c_compile) and native EFI image runner
  (efi_run) with ConOut/StdErr capture and zero UEFI Shell dependency.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include "AgentPolicy.h"
#include "AgentSafeHw.h"
#include "AgentTcc.h"
#include <Library/DevicePathLib.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextOut.h>

#define TCC_CAP_MAX_BYTES  32768U
#define TCC_CAP_COLS       120U
#define TCC_CAP_ROWS       40U

typedef struct {
  UINT32                           Signature;
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  ConOut;
  EFI_SIMPLE_TEXT_OUTPUT_MODE      ModeData;
  EFI_SIMPLE_TEXT_INPUT_PROTOCOL   ConIn;
  UINT32                           ConInReads;
  AGENT_STRBUF                     Buffer;
  BOOLEAN                          Truncated;
} TCC_CAP_CTX;

#define TCC_CAP_SIG        SIGNATURE_32 ('T', 'C', 'A', 'P')
#define TCC_FROM_OUT(P)    CR ((P), TCC_CAP_CTX, ConOut, TCC_CAP_SIG)
#define TCC_FROM_IN(P)     CR ((P), TCC_CAP_CTX, ConIn, TCC_CAP_SIG)

STATIC AGENT_TCC_STAGE_CB  mTccStageCb = NULL;

VOID
AgentTccSetStageCallback (
  IN AGENT_TCC_STAGE_CB  Callback OPTIONAL
  )
{
  mTccStageCb = Callback;
}

STATIC EFI_STATUS EFIAPI TccCapReset (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN BOOLEAN Ext) {
  TCC_CAP_CTX *C = TCC_FROM_OUT (This);
  (VOID)Ext; C->ModeData.CursorColumn = 0; C->ModeData.CursorRow = 0; return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI TccCapOutput (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN CHAR16 *Str) {
  TCC_CAP_CTX   *C = TCC_FROM_OUT (This);
  CONST CHAR16  *P;
  CHAR8         U8[4];
  if ((Str == NULL) || C->Truncated) return EFI_SUCCESS;
  for (P = Str; *P != L'\0'; P++) {
    UINT16 Ch = (UINT16)*P;
    if (Ch == L'\r') { C->ModeData.CursorColumn = 0; continue; }
    if (Ch == L'\b') { if (C->ModeData.CursorColumn > 0) C->ModeData.CursorColumn--; continue; }
    if (C->Buffer.Length >= TCC_CAP_MAX_BYTES) { C->Truncated = TRUE; return EFI_DEVICE_ERROR; }
    if (Ch < 0x80U) {
      AgentStrBufAppendChar (&C->Buffer, (CHAR8)Ch);
    } else if (Ch < 0x800U) {
      U8[0] = (CHAR8)(0xC0U | (Ch >> 6)); U8[1] = (CHAR8)(0x80U | (Ch & 0x3FU));
      AgentStrBufAppendLen (&C->Buffer, U8, 2);
    } else {
      U8[0] = (CHAR8)(0xE0U | (Ch >> 12)); U8[1] = (CHAR8)(0x80U | ((Ch >> 6) & 0x3FU)); U8[2] = (CHAR8)(0x80U | (Ch & 0x3FU));
      AgentStrBufAppendLen (&C->Buffer, U8, 3);
    }
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI TccCapTest (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN CHAR16 *Str) { (VOID)This; (VOID)Str; return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI TccCapQuery (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN UINTN Mode, OUT UINTN *Cols, OUT UINTN *Rows) {
  (VOID)This; if (Mode != 0) return EFI_UNSUPPORTED;
  if (Cols != NULL) *Cols = TCC_CAP_COLS;
  if (Rows != NULL) *Rows = TCC_CAP_ROWS;
  return EFI_SUCCESS;
}
STATIC EFI_STATUS EFIAPI TccCapSetMode (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN UINTN Mode) { (VOID)This; return (Mode == 0) ? EFI_SUCCESS : EFI_UNSUPPORTED; }
STATIC EFI_STATUS EFIAPI TccCapSetAttr (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN UINTN Attr) { TCC_CAP_CTX *C = TCC_FROM_OUT (This); C->ModeData.Attribute = (INT32)Attr; return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI TccCapClear (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This) { TCC_CAP_CTX *C = TCC_FROM_OUT (This); C->ModeData.CursorColumn = 0; C->ModeData.CursorRow = 0; return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI TccCapSetPos (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN UINTN Col, IN UINTN Row) {
  TCC_CAP_CTX *C = TCC_FROM_OUT (This);
  if ((Col >= TCC_CAP_COLS) || (Row >= TCC_CAP_ROWS)) return EFI_UNSUPPORTED;
  C->ModeData.CursorColumn = (INT32)Col; C->ModeData.CursorRow = (INT32)Row; return EFI_SUCCESS;
}
STATIC EFI_STATUS EFIAPI TccCapEnableCursor (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN BOOLEAN Vis) { TCC_CAP_CTX *C = TCC_FROM_OUT (This); C->ModeData.CursorVisible = Vis; return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI TccCapInReset (IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, IN BOOLEAN Ext) { TCC_CAP_CTX *C = TCC_FROM_IN (This); (VOID)Ext; C->ConInReads = 0; return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI TccCapInRead (IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, OUT EFI_INPUT_KEY *Key) {
  TCC_CAP_CTX *C = TCC_FROM_IN (This);
  if (Key == NULL) return EFI_INVALID_PARAMETER;
  C->ConInReads++;
  if (C->ConInReads > 4) return EFI_DEVICE_ERROR;
  Key->ScanCode = SCAN_NULL; Key->UnicodeChar = L'q'; return EFI_SUCCESS;
}
STATIC VOID EFIAPI TccCapWaitNotify (IN EFI_EVENT Ev, IN VOID *Ctx) { (VOID)Ctx; gBS->SignalEvent (Ev); }

STATIC
VOID
UpdateSystemTableCrc (
  VOID
  )
{
  gST->Hdr.CRC32 = 0;
  gBS->CalculateCrc32 ((UINT8 *)&gST->Hdr, gST->Hdr.HeaderSize, &gST->Hdr.CRC32);
}

STATIC
EFI_STATUS
ResolveVolumeAndPath (
  IN  CONST CHAR8  *RawPath,
  OUT EFI_HANDLE   *OutFsHandle,
  OUT CHAR16       **OutPath16
  )
{
  CONST CHAR8                *P = RawPath;
  INTN                       VolIdx = -1;
  CHAR8                      Norm[260];
  UINTN                      Len = 0;
  EFI_LOADED_IMAGE_PROTOCOL  *SelfImg = NULL;
  EFI_HANDLE                 *Handles = NULL;
  UINTN                      Count = 0;
  EFI_STATUS                 Status;

  *OutFsHandle = NULL;
  *OutPath16   = NULL;
  if ((RawPath == NULL) || (*RawPath == '\0')) {
    return EFI_INVALID_PARAMETER;
  }

  if (((P[0] == 'f') || (P[0] == 'F')) && ((P[1] == 's') || (P[1] == 'S')) &&
      (P[2] >= '0') && (P[2] <= '9'))
  {
    INTN         Vol = 0;
    CONST CHAR8  *S  = P + 2;
    while ((*S >= '0') && (*S <= '9')) {
      Vol = Vol * 10 + (INTN)(*S - '0');
      S++;
    }

    if (*S == ':') {
      VolIdx = Vol;
      P = S + 1;
    }
  }

  if (*P == '\0') {
    Norm[Len++] = '\\';
  } else {
    if ((*P != '/') && (*P != '\\')) {
      Norm[Len++] = '\\';
    }

    while ((*P != '\0') && (Len + 1 < sizeof (Norm))) {
      Norm[Len++] = (*P == '/') ? '\\' : *P;
      P++;
    }
  }

  Norm[Len] = '\0';
  if (AgentAsciiStrStr (Norm, "..") != NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (VolIdx < 0) {
    Status = gBS->HandleProtocol (gImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&SelfImg);
    if (EFI_ERROR (Status) || (SelfImg == NULL) || (SelfImg->DeviceHandle == NULL)) {
      return EFI_NOT_FOUND;
    }

    *OutFsHandle = SelfImg->DeviceHandle;
  } else {
    Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
    if (EFI_ERROR (Status) || (Handles == NULL) || ((UINTN)VolIdx >= Count)) {
      if (Handles != NULL) FreePool (Handles);
      return EFI_NOT_FOUND;
    }

    *OutFsHandle = Handles[(UINTN)VolIdx];
    FreePool (Handles);
  }

  return AgentUtf8ToUcs2 (Norm, OutPath16);
}

STATIC
EFI_STATUS
RunEfiImageCaptured (
  IN  CONST CHAR8   *FilePath OPTIONAL,
  IN  CONST UINT8   *MemBuf OPTIONAL,
  IN  UINTN         MemSize,
  IN  CONST CHAR8   *ArgsUtf8 OPTIONAL,
  IN  UINT32        TimeoutSec,
  OUT AGENT_STRBUF  *ResultJson
  )
{
  EFI_HANDLE                       ImgHandle  = NULL;
  EFI_LOADED_IMAGE_PROTOCOL        *LoadedImg = NULL;
  CHAR16                           *Path16    = NULL;
  EFI_HANDLE                       FsHandle   = NULL;
  EFI_DEVICE_PATH_PROTOCOL         *DevPath   = NULL;
  CHAR16                           *OptBuf    = NULL;
  TCC_CAP_CTX                      *Cap       = NULL;
  EFI_HANDLE                       CapOutH    = NULL;
  EFI_HANDLE                       CapInH     = NULL;
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *OrigOut   = NULL;
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *OrigErr   = NULL;
  EFI_HANDLE                       OrigOutH   = NULL;
  EFI_HANDLE                       OrigErrH   = NULL;
  EFI_HANDLE                       OrigInH    = NULL;
  EFI_SIMPLE_TEXT_INPUT_PROTOCOL   *OrigIn    = NULL;
  BOOLEAN                          Swapped    = FALSE;
  EFI_STATUS                       LoadSt;
  EFI_STATUS                       StartSt    = EFI_SUCCESS;
  AGENT_SAFE_FAULT_INFO            FaultInfo;
  UINTN                            LoadedBase = 0;
  UINT64                           LoadedSize = 0;
  CHAR8                            StText[64];

  ZeroMem (&FaultInfo, sizeof (FaultInfo));
  AgentRuntimeLog (
    "EFI_LOAD_PRE",
    "src=%a mem_size=%u args=%a",
    (FilePath != NULL) ? FilePath : "<mem>",
    (UINT32)MemSize,
    (ArgsUtf8 != NULL) ? ArgsUtf8 : ""
    );
  if ((MemBuf != NULL) && (MemSize > 0)) {
    #pragma pack(push, 1)
    struct {
      MEMMAP_DEVICE_PATH        MemMap;
      EFI_DEVICE_PATH_PROTOCOL  End;
    } MemDp;
    #pragma pack(pop)

    ZeroMem (&MemDp, sizeof (MemDp));
    MemDp.MemMap.Header.Type    = HARDWARE_DEVICE_PATH;
    MemDp.MemMap.Header.SubType = HW_MEMMAP_DP;
    SetDevicePathNodeLength (&MemDp.MemMap.Header, sizeof (MemDp.MemMap));
    MemDp.MemMap.MemoryType      = EfiLoaderData;
    MemDp.MemMap.StartingAddress = (EFI_PHYSICAL_ADDRESS)(UINTN)MemBuf;
    MemDp.MemMap.EndingAddress   = (EFI_PHYSICAL_ADDRESS)(UINTN)(MemBuf + MemSize - 1);
    SetDevicePathEndNode (&MemDp.End);

    LoadSt = gBS->LoadImage (
                    FALSE,
                    gImageHandle,
                    (EFI_DEVICE_PATH_PROTOCOL *)&MemDp,
                    (VOID *)MemBuf,
                    MemSize,
                    &ImgHandle
                    );
    if (EFI_ERROR (LoadSt) && (LoadSt != EFI_SECURITY_VIOLATION)) {
      ImgHandle = NULL;
      LoadSt    = gBS->LoadImage (FALSE, gImageHandle, NULL, (VOID *)MemBuf, MemSize, &ImgHandle);
    }
  } else if ((FilePath != NULL) && (*FilePath != '\0')) {
    LoadSt = ResolveVolumeAndPath (FilePath, &FsHandle, &Path16);
    if (EFI_ERROR (LoadSt) || (FsHandle == NULL) || (Path16 == NULL)) {
      if (Path16 != NULL) FreePool (Path16);
      return AgentStrBufAppendFmt (ResultJson, "{\"status\":\"error\",\"error\":\"Cannot resolve '%a': %r\"}", FilePath, LoadSt);
    }

    DevPath = FileDevicePath (FsHandle, Path16);
    if (DevPath == NULL) {
      FreePool (Path16);
      return AgentStrBufAppend (ResultJson, "{\"status\":\"error\",\"error\":\"FileDevicePath failed\"}");
    }

    LoadSt = gBS->LoadImage (FALSE, gImageHandle, DevPath, NULL, 0, &ImgHandle);
    FreePool (DevPath);
  } else {
    return AgentStrBufAppend (ResultJson, "{\"status\":\"error\",\"error\":\"Missing path or image buffer\"}");
  }

  if (EFI_ERROR (LoadSt) || (ImgHandle == NULL)) {
    AgentRuntimeLog (
      "EFI_LOAD_POST",
      "status=%r handle=0x%lx base=0x0 size=0x0",
      LoadSt,
      (UINT64)(UINTN)ImgHandle
      );
    if (Path16 != NULL) FreePool (Path16);
    AgentAuditRecordGeneric ("efi_run", (FilePath != NULL) ? FilePath : "<mem>", FALSE);
    return AgentStrBufAppendFmt (ResultJson, "{\"status\":\"load_error\",\"error\":\"LoadImage failed: %r\"}", LoadSt);
  }

  if (!EFI_ERROR (gBS->HandleProtocol (ImgHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImg)) &&
      (LoadedImg != NULL))
  {
    LoadedBase = (UINTN)LoadedImg->ImageBase;
    LoadedSize = LoadedImg->ImageSize;
    if ((ArgsUtf8 != NULL) && (*ArgsUtf8 != '\0')) {
      CHAR16  *Args16 = NULL;
      if (!EFI_ERROR (AgentUtf8ToUcs2 (ArgsUtf8, &Args16)) && (Args16 != NULL)) {
        CONST CHAR16  *ImgName = (Path16 != NULL) ? Path16 : L"app.efi";
        UINTN         OptSz    = (StrLen (ImgName) + StrLen (Args16) + 4U) * sizeof (CHAR16);
        OptBuf = AllocateZeroPool (OptSz);
        if (OptBuf != NULL) {
          UnicodeSPrint (OptBuf, OptSz, L"%s %s", ImgName, Args16);
          LoadedImg->LoadOptions     = OptBuf;
          LoadedImg->LoadOptionsSize = (UINT32)StrSize (OptBuf);
        }

        FreePool (Args16);
      }
    }
  }

  AgentRuntimeLog (
    "EFI_LOAD_POST",
    "status=%r handle=0x%lx base=0x%lx size=0x%lx",
    LoadSt,
    (UINT64)(UINTN)ImgHandle,
    (UINT64)LoadedBase,
    LoadedSize
    );
  AgentRuntimeLog (
    "EFI_START_PRE",
    "handle=0x%lx base=0x%lx",
    (UINT64)(UINTN)ImgHandle,
    (UINT64)LoadedBase
    );

  Cap = AllocateZeroPool (sizeof (*Cap));
  if (Cap != NULL) {
    Cap->Signature                = TCC_CAP_SIG;
    Cap->ModeData.MaxMode         = 1;
    Cap->ModeData.Attribute       = EFI_TEXT_ATTR (EFI_LIGHTGRAY, EFI_BLACK);
    Cap->ConOut.Reset             = TccCapReset;
    Cap->ConOut.OutputString      = TccCapOutput;
    Cap->ConOut.TestString        = TccCapTest;
    Cap->ConOut.QueryMode         = TccCapQuery;
    Cap->ConOut.SetMode           = TccCapSetMode;
    Cap->ConOut.SetAttribute      = TccCapSetAttr;
    Cap->ConOut.ClearScreen       = TccCapClear;
    Cap->ConOut.SetCursorPosition = TccCapSetPos;
    Cap->ConOut.EnableCursor      = TccCapEnableCursor;
    Cap->ConOut.Mode              = &Cap->ModeData;
    Cap->ConIn.Reset              = TccCapInReset;
    Cap->ConIn.ReadKeyStroke      = TccCapInRead;

    if (!EFI_ERROR (AgentStrBufInit (&Cap->Buffer, 512)) &&
        !EFI_ERROR (gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, TccCapWaitNotify, Cap, &Cap->ConIn.WaitForKey)) &&
        !EFI_ERROR (gBS->InstallProtocolInterface (&CapOutH, &gEfiSimpleTextOutProtocolGuid, EFI_NATIVE_INTERFACE, &Cap->ConOut)) &&
        !EFI_ERROR (gBS->InstallProtocolInterface (&CapInH, &gEfiSimpleTextInProtocolGuid, EFI_NATIVE_INTERFACE, &Cap->ConIn)))
    {
      OrigOut  = gST->ConOut; OrigOutH = gST->ConsoleOutHandle;
      OrigErr  = gST->StdErr; OrigErrH = gST->StandardErrorHandle;
      OrigIn   = gST->ConIn;  OrigInH  = gST->ConsoleInHandle;
      gST->ConOut = &Cap->ConOut; gST->ConsoleOutHandle    = CapOutH;
      gST->StdErr = &Cap->ConOut; gST->StandardErrorHandle = CapOutH;
      gST->ConIn  = &Cap->ConIn;  gST->ConsoleInHandle     = CapInH;
      UpdateSystemTableCrc ();
      Swapped = TRUE;
    }
  }

  AgentAuditRecordGeneric ("efi_run_start", (FilePath != NULL) ? FilePath : "<mem>", TRUE);
  {
    UINTN   ExitDataSz = 0;
    CHAR16  *ExitData  = NULL;
    UINT32  EffTimeout = (TimeoutSec == 0U) ? 30U : ((TimeoutSec > 300U) ? 300U : TimeoutSec);
    StartSt = AgentSafeStartImage (
                ImgHandle,
                &ExitDataSz,
                &ExitData,
                EffTimeout,
                Swapped ? OrigIn : gST->ConIn,
                &FaultInfo
                );
    if (ExitData != NULL) {
      FreePool (ExitData);
    }
  }

  if (Swapped) {
    gST->ConOut = OrigOut; gST->ConsoleOutHandle    = OrigOutH;
    gST->StdErr = OrigErr; gST->StandardErrorHandle = OrigErrH;
    gST->ConIn  = OrigIn;  gST->ConsoleInHandle     = OrigInH;
    UpdateSystemTableCrc ();
  }

  if (CapInH != NULL) gBS->UninstallProtocolInterface (CapInH, &gEfiSimpleTextInProtocolGuid, &Cap->ConIn);
  if (CapOutH != NULL) gBS->UninstallProtocolInterface (CapOutH, &gEfiSimpleTextOutProtocolGuid, &Cap->ConOut);
  if ((Cap != NULL) && (Cap->ConIn.WaitForKey != NULL)) gBS->CloseEvent (Cap->ConIn.WaitForKey);
  if (OptBuf != NULL) FreePool (OptBuf);
  if (Path16 != NULL) FreePool (Path16);

  AgentRuntimeLog (
    "EFI_START_POST",
    "status=%r faulted=%u to=%u cancel=%u ms=%u vec=%u(%a) rip=0x%lx err=0x%lx cr2=0x%lx out_len=%u",
    StartSt,
    FaultInfo.Faulted ? 1U : 0U,
    FaultInfo.TimedOut ? 1U : 0U,
    FaultInfo.Cancelled ? 1U : 0U,
    FaultInfo.ElapsedMs,
    FaultInfo.Vector,
    AgentSafeFaultName (FaultInfo.Vector),
    FaultInfo.Rip,
    FaultInfo.ErrorCode,
    FaultInfo.Cr2,
    (Cap != NULL) ? (UINT32)Cap->Buffer.Length : 0U
    );

  if (FaultInfo.Faulted) {
    CHAR8  ImgOffBuf[32];

    ImgOffBuf[0] = '\0';
    if ((LoadedBase != 0) && (LoadedSize > 0) &&
        (FaultInfo.Rip >= (UINT64)LoadedBase) &&
        (FaultInfo.Rip < ((UINT64)LoadedBase + LoadedSize)))
    {
      AsciiSPrint (ImgOffBuf, sizeof (ImgOffBuf), "0x%lx", FaultInfo.Rip - (UINT64)LoadedBase);
    }

    AgentAuditRecordGeneric ("efi_run_fault", (FilePath != NULL) ? FilePath : "<mem>", FALSE);
    AgentStrBufAppendFmt (
      ResultJson,
      "{\"status\":\"cpu_exception\",\"exception\":\"%a\",\"vector\":%u,"
      "\"rip\":\"0x%lx\",\"error_code\":\"0x%lx\",\"cr2\":\"0x%lx\","
      "\"image_base\":\"0x%lx\",\"image_offset\":\"%a\",\"elapsed_ms\":%u,\"output\":",
      AgentSafeFaultName (FaultInfo.Vector),
      FaultInfo.Vector,
      FaultInfo.Rip,
      FaultInfo.ErrorCode,
      FaultInfo.Cr2,
      (UINT64)LoadedBase,
      ImgOffBuf,
      FaultInfo.ElapsedMs
      );
    JsonEscapeAppend (ResultJson, ((Cap != NULL) && (Cap->Buffer.Data != NULL)) ? Cap->Buffer.Data : "");
    AgentStrBufAppendFmt (ResultJson, ",\"truncated\":%a}", ((Cap != NULL) && Cap->Truncated) ? "true" : "false");
  } else if (FaultInfo.TimedOut || FaultInfo.Cancelled) {
    AgentAuditRecordGeneric (
      FaultInfo.Cancelled ? "efi_run_cancel" : "efi_run_timeout",
      (FilePath != NULL) ? FilePath : "<mem>",
      FALSE
      );
    AgentStrBufAppendFmt (
      ResultJson,
      "{\"status\":\"%a\",\"elapsed_ms\":%u,\"output\":",
      FaultInfo.Cancelled ? "cancelled" : "timeout",
      FaultInfo.ElapsedMs
      );
    JsonEscapeAppend (ResultJson, ((Cap != NULL) && (Cap->Buffer.Data != NULL)) ? Cap->Buffer.Data : "");
    AgentStrBufAppendFmt (ResultJson, ",\"truncated\":%a}", ((Cap != NULL) && Cap->Truncated) ? "true" : "false");
  } else {
    AgentAuditRecordGeneric ("efi_run", (FilePath != NULL) ? FilePath : "<mem>", !EFI_ERROR (StartSt));
    AsciiSPrint (StText, sizeof (StText), "%r", StartSt);
    AgentStrBufAppend (ResultJson, "{\"status\":");
    JsonEscapeAppend (ResultJson, StText);
    AgentStrBufAppendFmt (ResultJson, ",\"exit_code\":%ld,\"output\":", (INT64)StartSt);
    JsonEscapeAppend (ResultJson, ((Cap != NULL) && (Cap->Buffer.Data != NULL)) ? Cap->Buffer.Data : "");
    AgentStrBufAppendFmt (ResultJson, ",\"truncated\":%a}", ((Cap != NULL) && Cap->Truncated) ? "true" : "false");
  }

  if (Cap != NULL) {
    AgentStrBufFree (&Cap->Buffer);
    FreePool (Cap);
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecCCompile (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  AGENT_TCC_OPTIONS  Opts;
  AGENT_TCC_RESULT   Res;
  BOOLEAN            RunNow = FALSE;
  CONST CHAR8        *RunArgs;
  EFI_STATUS         Status;

  ZeroMem (&Opts, sizeof (Opts));
  Opts.Code        = JsonGetString (JsonGetObjectField (Args, "code"));
  Opts.SourcePath  = JsonGetString (JsonGetObjectField (Args, "source_path"));
  Opts.OutputPath  = JsonGetString (JsonGetObjectField (Args, "output_path"));
  Opts.Subsystem   = JsonGetString (JsonGetObjectField (Args, "subsystem"));
  Opts.EntrySymbol = JsonGetString (JsonGetObjectField (Args, "entry"));
  Opts.IncludeDir  = JsonGetString (JsonGetObjectField (Args, "include_dir"));
  JsonGetBool (JsonGetObjectField (Args, "no_crt"), &Opts.NoCrt);
  JsonGetBool (JsonGetObjectField (Args, "run"), &RunNow);
  RunArgs = JsonGetString (JsonGetObjectField (Args, "args"));

  if (((Opts.Code == NULL) || (*Opts.Code == '\0')) &&
      ((Opts.SourcePath == NULL) || (*Opts.SourcePath == '\0')))
  {
    return AgentStrBufAppend (ResultJson, "{\"status\":\"error\",\"error\":\"Provide 'code' or 'source_path'\"}");
  }

  if (mTccStageCb != NULL) {
    mTccStageCb ("Compiling C (TinyCC)...");
  }

  AgentRuntimeLog (
    "TCC_PRE",
    "subsys=%a entry=%a run=%u out=%a src=%a code_len=%u",
    (Opts.Subsystem != NULL) ? Opts.Subsystem : "efiapp",
    (Opts.EntrySymbol != NULL) ? Opts.EntrySymbol : "auto",
    RunNow ? 1U : 0U,
    (Opts.OutputPath != NULL) ? Opts.OutputPath : "<mem>",
    (Opts.SourcePath != NULL) ? Opts.SourcePath : "<inline>",
    (Opts.Code != NULL) ? (UINT32)AsciiStrLen (Opts.Code) : 0U
    );
  if ((Opts.Code != NULL) && (*Opts.Code != '\0')) {
    AgentRuntimeLogBlock ("TCC_SRC", "c_code", Opts.Code, 4096U);
  }

  Status = AgentTccCompile (&Opts, &Res);
  AgentRuntimeLog (
    "TCC_POST",
    "ok=%u status=%r ms=%u size=%u entry=%a",
    Res.Success ? 1U : 0U,
    Status,
    Res.CompileMs,
    (UINT32)Res.ImageSize,
    Res.EntryUsed
    );
  if (EFI_ERROR (Status) || !Res.Success) {
    AgentAuditRecordGeneric ("c_compile", (Opts.OutputPath != NULL) ? Opts.OutputPath : "<mem>", FALSE);
    AgentStrBufAppend (ResultJson, "{\"status\":\"compile_error\",\"subsystem\":");
    JsonEscapeAppend (ResultJson, Res.Subsystem);
    AgentStrBufAppendFmt (ResultJson, ",\"compile_ms\":%u,\"diagnostics\":", Res.CompileMs);
    JsonEscapeAppend (ResultJson, (Res.Diagnostics.Data != NULL) ? Res.Diagnostics.Data : "");
    AgentStrBufAppend (ResultJson, "}");
    AgentTccFreeResult (&Res);
    return EFI_SUCCESS;
  }

  if ((Opts.OutputPath != NULL) && (*Opts.OutputPath != '\0')) {
    AgentAuditRecordGeneric ("c_compile", Opts.OutputPath, TRUE);
  }

  AgentStrBufAppend (ResultJson, "{\"status\":\"ok\",\"subsystem\":");
  JsonEscapeAppend (ResultJson, Res.Subsystem);
  AgentStrBufAppend (ResultJson, ",\"entry\":");
  JsonEscapeAppend (ResultJson, Res.EntryUsed);
  AgentStrBufAppend (ResultJson, ",\"output_path\":");
  JsonEscapeAppend (ResultJson, (Opts.OutputPath != NULL) ? Opts.OutputPath : "");
  AgentStrBufAppendFmt (ResultJson, ",\"image_size\":%u,\"compile_ms\":%u,\"diagnostics\":", (UINT32)Res.ImageSize, Res.CompileMs);
  JsonEscapeAppend (ResultJson, (Res.Diagnostics.Data != NULL) ? Res.Diagnostics.Data : "");

  if (RunNow) {
    AGENT_STRBUF  RunOut;
    UINT64        TmpTo      = 0;
    UINT32        TimeoutSec = 30U;

    if (AgentToolGetUint64 (Args, "timeout_sec", &TmpTo)) {
      TimeoutSec = (TmpTo < 1ULL) ? 1U : ((TmpTo > 300ULL) ? 300U : (UINT32)TmpTo);
    }

    if (mTccStageCb != NULL) {
      mTccStageCb ("Running compiled EFI...");
    }

    if (!EFI_ERROR (AgentStrBufInit (&RunOut, 512))) {
      RunEfiImageCaptured (
        ((Opts.OutputPath != NULL) && (*Opts.OutputPath != '\0')) ? Opts.OutputPath : NULL,
        Res.ImageData,
        Res.ImageSize,
        RunArgs,
        TimeoutSec,
        &RunOut
        );
      AgentStrBufAppend (ResultJson, ",\"run_result\":");
      AgentStrBufAppend (ResultJson, (RunOut.Data != NULL) ? RunOut.Data : "{}");
      AgentStrBufFree (&RunOut);
    }
  }

  AgentStrBufAppend (ResultJson, "}");
  AgentTccFreeResult (&Res);
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecEfiRun (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8  *Path       = JsonGetString (JsonGetObjectField (Args, "path"));
  CONST CHAR8  *RunArgs    = JsonGetString (JsonGetObjectField (Args, "args"));
  UINT64       TmpTo       = 0;
  UINT32       TimeoutSec  = 30U;

  if ((Path == NULL) || (*Path == '\0')) {
    return AgentStrBufAppend (ResultJson, "{\"status\":\"error\",\"error\":\"Missing required 'path' argument\"}");
  }

  if (AgentToolGetUint64 (Args, "timeout_sec", &TmpTo)) {
    TimeoutSec = (TmpTo < 1ULL) ? 1U : ((TmpTo > 300ULL) ? 300U : (UINT32)TmpTo);
  }

  return RunEfiImageCaptured (Path, NULL, 0, RunArgs, TimeoutSec, ResultJson);
}
