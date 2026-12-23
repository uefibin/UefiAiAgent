/** @file
  ESP filesystem list, read, and write tools.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include "AgentPolicy.h"
#include "AgentSafeHw.h"
#include <Guid/FileInfo.h>
#include <Guid/FileSystemInfo.h>
#include <Protocol/DevicePathToText.h>
#include <Library/DevicePathLib.h>

STATIC
BOOLEAN
IsSafeEspPath (
  IN CONST CHAR8  *Path
  )
{
  if ((Path == NULL) || (*Path == '\0')) {
    return FALSE;
  }

  if (AgentAsciiStrStr (Path, "..") != NULL) {
    return FALSE;
  }

  return TRUE;
}

STATIC
EFI_STATUS
NormalizeEspPath (
  IN  CONST CHAR8  *RawPath,
  OUT CHAR8        **OutNormalized
  )
{
  CONST CHAR8  *P;
  CONST CHAR8  *Scan;
  CHAR8        *Norm;
  UINTN        Idx;

  *OutNormalized = NULL;
  if (!IsSafeEspPath (RawPath)) {
    return EFI_INVALID_PARAMETER;
  }

  P = RawPath;
  if (((P[0] == 'f') || (P[0] == 'F')) && ((P[1] == 's') || (P[1] == 'S'))) {
    Scan = P + 2;
    if ((*Scan >= '0') && (*Scan <= '9')) {
      while ((*Scan >= '0') && (*Scan <= '9')) {
        Scan++;
      }

      if (*Scan == ':') {
        P = Scan + 1;
      }
    }
  }

  if (*P == '\0') {
    Norm = AgentAsciiStrDup ("\\");
  } else {
    Norm = AgentAsciiStrDup (P);
  }

  if (Norm == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Idx = 0; Norm[Idx] != '\0'; Idx++) {
    if (Norm[Idx] == '/') {
      Norm[Idx] = '\\';
    }
  }

  if (!IsSafeEspPath (Norm)) {
    FreePool (Norm);
    return EFI_INVALID_PARAMETER;
  }

  *OutNormalized = Norm;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
NormalizeFsPathAndVol (
  IN  CONST JSON_VALUE  *Args,
  IN  CONST CHAR8       *RawPath,
  OUT INTN              *OutVolumeIdx,
  OUT CHAR8             **OutNormalized
  )
{
  CONST CHAR8  *P;
  CONST CHAR8  *Scan;
  CHAR8        *Norm;
  UINTN        Idx;
  UINT64       VolArg = 0;

  *OutNormalized = NULL;
  *OutVolumeIdx  = -1;
  if (AgentToolGetUint64 (Args, "volume", &VolArg)) {
    *OutVolumeIdx = (INTN)VolArg;
  }

  if (!IsSafeEspPath (RawPath)) {
    return EFI_INVALID_PARAMETER;
  }

  P = RawPath;
  if (((P[0] == 'f') || (P[0] == 'F')) && ((P[1] == 's') || (P[1] == 'S'))) {
    Scan = P + 2;
    if ((*Scan >= '0') && (*Scan <= '9')) {
      INTN  Parsed = 0;
      while ((*Scan >= '0') && (*Scan <= '9')) {
        Parsed = Parsed * 10 + (INTN)(*Scan - '0');
        Scan++;
      }

      if (*Scan == ':') {
        *OutVolumeIdx = Parsed;
        P             = Scan + 1;
      }
    }
  }

  if (*P == '\0') {
    Norm = AgentAsciiStrDup ("\\");
  } else {
    Norm = AgentAsciiStrDup (P);
  }

  if (Norm == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Idx = 0; Norm[Idx] != '\0'; Idx++) {
    if (Norm[Idx] == '/') {
      Norm[Idx] = '\\';
    }
  }

  if (!IsSafeEspPath (Norm)) {
    FreePool (Norm);
    return EFI_INVALID_PARAMETER;
  }

  *OutNormalized = Norm;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
OpenVolumeByIndex (
  IN  INTN               VolumeIdx,
  OUT EFI_FILE_PROTOCOL  **OutRoot,
  OUT UINTN              *OutVolCount OPTIONAL
  )
{
  EFI_HANDLE                       *Handles = NULL;
  UINTN                            Count    = 0;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs      = NULL;
  EFI_STATUS                       Status;

  *OutRoot = NULL;
  if (OutVolCount != NULL) {
    *OutVolCount = 0;
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (!EFI_ERROR (Status) && (OutVolCount != NULL)) {
    *OutVolCount = Count;
  }

  if (VolumeIdx < 0) {
    if (Handles != NULL) {
      FreePool (Handles);
    }

    return AgentOpenEspRoot (OutRoot);
  }

  if (EFI_ERROR (Status) || (Handles == NULL) || ((UINTN)VolumeIdx >= Count)) {
    if (Handles != NULL) {
      FreePool (Handles);
    }

    return EFI_NOT_FOUND;
  }

  Status = gBS->HandleProtocol (Handles[(UINTN)VolumeIdx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
  FreePool (Handles);
  if (EFI_ERROR (Status) || (Fs == NULL)) {
    return EFI_NOT_FOUND;
  }

  return Fs->OpenVolume (Fs, OutRoot);
}

STATIC
EFI_STATUS
ListAllVolumesJson (
  OUT AGENT_STRBUF  *ResultJson
  )
{
  EFI_HANDLE                        *Handles  = NULL;
  UINTN                             Count     = 0;
  UINTN                             Idx;
  EFI_STATUS                        Status;
  EFI_DEVICE_PATH_TO_TEXT_PROTOCOL  *DpToText = NULL;

  (VOID)gBS->LocateProtocol (&gEfiDevicePathToTextProtocolGuid, NULL, (VOID **)&DpToText);
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return AgentStrBufAppend (ResultJson, "{\"volume_count\":0,\"volumes\":[]}");
  }

  AgentStrBufAppendFmt (ResultJson, "{\"volume_count\":%u,\"volumes\":[", (UINT32)Count);
  for (Idx = 0; Idx < Count; Idx++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs     = NULL;
    EFI_FILE_PROTOCOL                *Root   = NULL;
    EFI_FILE_SYSTEM_INFO             *FsInfo = NULL;
    UINTN                            InfoSz  = 0;
    CHAR8                            *LblUtf8 = NULL;
    CHAR8                            *DpUtf8  = NULL;
    UINT64                           TotalMb = 0;
    UINT64                           FreeMb  = 0;
    EFI_DEVICE_PATH_PROTOCOL         *Dp      = NULL;

    if (Idx > 0) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) &&
        !EFI_ERROR (Fs->OpenVolume (Fs, &Root)) && (Root != NULL))
    {
      if (Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &InfoSz, NULL) == EFI_BUFFER_TOO_SMALL) {
        FsInfo = AllocateZeroPool (InfoSz);
        if ((FsInfo != NULL) && !EFI_ERROR (Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &InfoSz, FsInfo))) {
          TotalMb = FsInfo->VolumeSize / (1024ULL * 1024ULL);
          FreeMb  = FsInfo->FreeSpace / (1024ULL * 1024ULL);
          AgentUcs2ToUtf8 (FsInfo->VolumeLabel, &LblUtf8);
        }

        if (FsInfo != NULL) {
          FreePool (FsInfo);
        }
      }

      Root->Close (Root);
    }

    if ((DpToText != NULL) &&
        !EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiDevicePathProtocolGuid, (VOID **)&Dp)) &&
        (Dp != NULL))
    {
      CHAR16  *DpText = DpToText->ConvertDevicePathToText (Dp, TRUE, TRUE);
      if (DpText != NULL) {
        AgentUcs2ToUtf8 (DpText, &DpUtf8);
        FreePool (DpText);
      }
    }

    AgentStrBufAppendFmt (ResultJson, "{\"volume\":%u,\"name\":\"fs%u:\",\"label\":", (UINT32)Idx, (UINT32)Idx);
    JsonEscapeAppend (ResultJson, (LblUtf8 != NULL) ? LblUtf8 : "");
    AgentStrBufAppendFmt (ResultJson, ",\"total_mb\":%lu,\"free_mb\":%lu,\"device_path\":", TotalMb, FreeMb);
    JsonEscapeAppend (ResultJson, (DpUtf8 != NULL) ? DpUtf8 : "");
    AgentStrBufAppendChar (ResultJson, '}');

    if (LblUtf8 != NULL) FreePool (LblUtf8);
    if (DpUtf8 != NULL) FreePool (DpUtf8);
  }

  FreePool (Handles);
  AgentStrBufAppend (ResultJson, "]}");
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecFsList (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8        *PathUtf8;
  CHAR8              *NormPath;
  INTN               VolIdx = -1;
  UINTN              VolCount = 0;
  CHAR16             *PathUcs2;
  EFI_FILE_PROTOCOL  *Root;
  EFI_FILE_PROTOCOL  *Dir;
  EFI_FILE_INFO      *Info;
  UINTN              InfoSize;
  UINTN              ReadSize;
  EFI_STATUS         Status;
  UINTN              Count;
  CHAR8              *NameUtf8;

  PathUtf8 = JsonGetString (JsonGetObjectField (Args, "path"));
  if ((PathUtf8 != NULL) && (AgentAsciiStriCmp (PathUtf8, "volumes") == 0)) {
    return ListAllVolumesJson (ResultJson);
  }

  if ((PathUtf8 == NULL) || (*PathUtf8 == '\0')) {
    PathUtf8 = "\\";
  }

  NormPath = NULL;
  Status   = NormalizeFsPathAndVol (Args, PathUtf8, &VolIdx, &NormPath);
  if (EFI_ERROR (Status)) {
    return (Status == EFI_OUT_OF_RESOURCES)
      ? EFI_OUT_OF_RESOURCES
      : AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid path\"}");
  }

  PathUcs2 = NULL;
  Status   = AgentUtf8ToUcs2 (NormPath, &PathUcs2);
  if (EFI_ERROR (Status)) {
    FreePool (NormPath);
    return Status;
  }

  Root = NULL;
  Dir  = NULL;
  Info = NULL;

  Status = OpenVolumeByIndex (VolIdx, &Root, &VolCount);
  if (EFI_ERROR (Status)) {
    FreePool (PathUcs2);
    FreePool (NormPath);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Open volume failed: %r\"}", Status);
  }

  Status = Root->Open (Root, &Dir, PathUcs2, EFI_FILE_MODE_READ, 0);
  FreePool (PathUcs2);
  if (EFI_ERROR (Status)) {
    Root->Close (Root);
    FreePool (NormPath);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Open dir failed: %r\"}", Status);
  }

  InfoSize = sizeof (EFI_FILE_INFO) + 512;
  Info     = AllocateZeroPool (InfoSize);
  if (Info == NULL) {
    Dir->Close (Dir);
    Root->Close (Root);
    FreePool (NormPath);
    return EFI_OUT_OF_RESOURCES;
  }

  AgentStrBufAppendFmt (ResultJson, "{\"volume\":%ld,\"volume_count\":%u,\"path\":", (INT64)VolIdx, (UINT32)VolCount);
  JsonEscapeAppend (ResultJson, NormPath);
  FreePool (NormPath);
  AgentStrBufAppend (ResultJson, ",\"entries\":[");

  Count = 0;
  while (Count < 64) {
    ReadSize = InfoSize;
    Status   = Dir->Read (Dir, &ReadSize, Info);
    if (EFI_ERROR (Status) || (ReadSize == 0)) {
      break;
    }

    NameUtf8 = NULL;
    if (!EFI_ERROR (AgentUcs2ToUtf8 (Info->FileName, &NameUtf8))) {
      if (Count > 0) {
        AgentStrBufAppendChar (ResultJson, ',');
      }

      Count++;
      AgentStrBufAppend (ResultJson, "{\"name\":");
      JsonEscapeAppend (ResultJson, NameUtf8);
      AgentStrBufAppendFmt (
        ResultJson,
        ",\"size\":%lu,\"dir\":%a}",
        Info->FileSize,
        ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) ? "true" : "false"
        );
      FreePool (NameUtf8);
    }
  }

  AgentStrBufAppend (ResultJson, "]}");
  FreePool (Info);
  Dir->Close (Dir);
  Root->Close (Root);
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecFsRead (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8        *PathUtf8;
  CONST CHAR8        *EncStr;
  BOOLEAN            HexMode;
  INTN               VolIdx = -1;
  CHAR8              *NormPath;
  CHAR16             *PathUcs2;
  UINT64             Offset = 0;
  UINT64             ReqLen = 0;
  UINTN              MaxRead;
  UINTN              ReadSize;
  EFI_FILE_PROTOCOL  *Root = NULL;
  EFI_FILE_PROTOCOL  *File = NULL;
  EFI_FILE_INFO      *Info = NULL;
  UINTN              InfoSize;
  UINT64             FileSize = 0;
  UINT8              *Buf = NULL;
  EFI_STATUS         Status;
  UINTN              Idx;

  PathUtf8 = JsonGetString (JsonGetObjectField (Args, "path"));
  EncStr   = JsonGetString (JsonGetObjectField (Args, "encoding"));
  HexMode  = (EncStr != NULL) && (AgentAsciiStriCmp (EncStr, "hex") == 0);
  AgentToolGetUint64 (Args, "offset", &Offset);
  AgentToolGetUint64 (Args, "length", &ReqLen);

  MaxRead = HexMode ? 2048U : (16U * 1024U);
  if ((ReqLen == 0) || (ReqLen > MaxRead)) {
    ReqLen = MaxRead;
  }

  NormPath = NULL;
  Status   = NormalizeFsPathAndVol (Args, PathUtf8, &VolIdx, &NormPath);
  if (EFI_ERROR (Status)) {
    return (Status == EFI_OUT_OF_RESOURCES)
      ? EFI_OUT_OF_RESOURCES
      : AgentStrBufAppend (ResultJson, "{\"error\":\"Missing or invalid path\"}");
  }

  PathUcs2 = NULL;
  Status   = AgentUtf8ToUcs2 (NormPath, &PathUcs2);
  if (EFI_ERROR (Status)) {
    FreePool (NormPath);
    return Status;
  }

  Status = OpenVolumeByIndex (VolIdx, &Root, NULL);
  if (EFI_ERROR (Status) || (Root == NULL)) {
    FreePool (PathUcs2);
    FreePool (NormPath);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Open volume failed: %r\"}", Status);
  }

  Status = Root->Open (Root, &File, PathUcs2, EFI_FILE_MODE_READ, 0);
  FreePool (PathUcs2);
  if (EFI_ERROR (Status) || (File == NULL)) {
    Root->Close (Root);
    FreePool (NormPath);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Open file failed: %r\"}", Status);
  }

  InfoSize = sizeof (EFI_FILE_INFO) + 512;
  Info     = AllocateZeroPool (InfoSize);
  if (Info != NULL) {
    if (!EFI_ERROR (File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info))) {
      if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) {
        FreePool (Info);
        File->Close (File);
        Root->Close (Root);
        FreePool (NormPath);
        return AgentStrBufAppend (ResultJson, "{\"error\":\"Path is a directory\"}");
      }

      FileSize = Info->FileSize;
    }

    FreePool (Info);
  }

  if (Offset > FileSize) {
    Offset = FileSize;
  }

  ReadSize = (UINTN)ReqLen;
  if (Offset + ReadSize > FileSize) {
    ReadSize = (UINTN)(FileSize - Offset);
  }

  Buf = AllocateZeroPool (ReadSize + 1);
  if (Buf == NULL) {
    File->Close (File);
    Root->Close (Root);
    FreePool (NormPath);
    return EFI_OUT_OF_RESOURCES;
  }

  if (ReadSize > 0) {
    Status = File->SetPosition (File, Offset);
    if (!EFI_ERROR (Status)) {
      Status = File->Read (File, &ReadSize, Buf);
    }
  }

  File->Close (File);
  Root->Close (Root);

  if (EFI_ERROR (Status)) {
    FreePool (Buf);
    FreePool (NormPath);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Read failed: %r\"}", Status);
  }

  AgentStrBufAppendFmt (ResultJson, "{\"volume\":%ld,\"path\":", (INT64)VolIdx);
  JsonEscapeAppend (ResultJson, NormPath);
  FreePool (NormPath);
  AgentStrBufAppendFmt (
    ResultJson,
    ",\"file_size\":%lu,\"offset\":%lu,\"bytes_read\":%u,\"eof\":%a,\"encoding\":\"%a\"",
    FileSize,
    Offset,
    (UINT32)ReadSize,
    (Offset + ReadSize >= FileSize) ? "true" : "false",
    HexMode ? "hex" : "text"
    );

  if (HexMode) {
    CHAR8  *AsciiBuf = AllocateZeroPool (ReadSize + 1);
    AgentStrBufAppend (ResultJson, ",\"hex\":\"");
    for (Idx = 0; Idx < ReadSize; Idx++) {
      AgentStrBufAppendFmt (ResultJson, "%02X", Buf[Idx]);
      if (AsciiBuf != NULL) {
        AsciiBuf[Idx] = ((Buf[Idx] >= 0x20) && (Buf[Idx] <= 0x7E)) ? (CHAR8)Buf[Idx] : '.';
      }
    }

    AgentStrBufAppendChar (ResultJson, '"');
    if (AsciiBuf != NULL) {
      AsciiBuf[ReadSize] = '\0';
      AgentStrBufAppend (ResultJson, ",\"ascii\":");
      JsonEscapeAppend (ResultJson, AsciiBuf);
      FreePool (AsciiBuf);
    }
  } else {
    CHAR8  *Text = (CHAR8 *)Buf;
    for (Idx = 0; Idx < ReadSize; Idx++) {
      UINT8  B = (UINT8)Text[Idx];
      if ((B < 0x20) && (B != '\n') && (B != '\r') && (B != '\t')) {
        Text[Idx] = '.';
      }
    }

    Text[ReadSize] = '\0';
    AgentStrBufAppend (ResultJson, ",\"content\":");
    JsonEscapeAppend (ResultJson, Text);
  }

  AgentStrBufAppendChar (ResultJson, '}');
  FreePool (Buf);
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecFsWrite (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8  *PathUtf8;
  CHAR8        *NormPath;
  CONST CHAR8  *Content;
  CONST CHAR8  *Encoding;
  CHAR16       *PathUcs2;
  EFI_STATUS   Status;
  UINT64       FromAddr   = 0;
  UINT64       DumpLen    = 0;
  BOOLEAN      HasFromAddr;
  BOOLEAN      HexMode;
  UINT8        *WriteBuf  = NULL;
  UINTN        WriteLen   = 0;
  BOOLEAN      FreeWrite  = FALSE;
  VOID         *OldData   = NULL;
  UINTN        OldSize    = 0;
  BOOLEAN      Existed    = FALSE;
  CONST CHAR8  *ModeName  = "text";

  PathUtf8    = JsonGetString (JsonGetObjectField (Args, "path"));
  Content     = JsonGetString (JsonGetObjectField (Args, "content"));
  Encoding    = JsonGetString (JsonGetObjectField (Args, "encoding"));
  HasFromAddr = AgentToolGetUint64 (Args, "from_addr", &FromAddr);
  HexMode     = (Encoding != NULL) && (AgentAsciiStriCmp (Encoding, "hex") == 0);

  NormPath = NULL;
  Status   = NormalizeEspPath (PathUtf8, &NormPath);
  if (EFI_ERROR (Status)) {
    return (Status == EFI_OUT_OF_RESOURCES)
      ? EFI_OUT_OF_RESOURCES
      : AgentStrBufAppend (ResultJson, "{\"error\":\"Missing or invalid path\"}");
  }

  if (HasFromAddr) {
    UINTN   Off;
    UINT32  FaultVec = 0;
    UINT64  ErrCode  = 0;

    if ((FromAddr == 0) ||
        !AgentToolGetUint64 (Args, "length", &DumpLen) ||
        (DumpLen == 0) ||
        (DumpLen > (4U * 1024U * 1024U)))
    {
      FreePool (NormPath);
      return AgentStrBufAppend (ResultJson, "{\"error\":\"from_addr mode requires non-zero from_addr and length in 1..4194304\"}");
    }

    WriteBuf = AllocatePool ((UINTN)DumpLen);
    if (WriteBuf == NULL) {
      FreePool (NormPath);
      return EFI_OUT_OF_RESOURCES;
    }

    FreeWrite = TRUE;
    Off       = 0;
    while (Off < (UINTN)DumpLen) {
      UINTN   Cur = (UINTN)(FromAddr + (UINT64)Off);
      UINT64  Val = 0;

      if (((Cur & 7U) == 0) && (((UINTN)DumpLen - Off) >= 8U)) {
        if (!AgentSafeMemRead (Cur, 64, &Val, &FaultVec, &ErrCode)) {
          FreePool (WriteBuf);
          FreePool (NormPath);
          return AgentStrBufAppendFmt (
                   ResultJson,
                   "{\"error\":\"CPU exception #%a (vec=%u err=0x%lx) reading address 0x%lx\"}",
                   AgentSafeFaultName (FaultVec),
                   FaultVec,
                   ErrCode,
                   (UINT64)Cur
                   );
        }

        CopyMem (WriteBuf + Off, &Val, 8);
        Off += 8U;
      } else {
        if (!AgentSafeMemRead (Cur, 8, &Val, &FaultVec, &ErrCode)) {
          FreePool (WriteBuf);
          FreePool (NormPath);
          return AgentStrBufAppendFmt (
                   ResultJson,
                   "{\"error\":\"CPU exception #%a (vec=%u err=0x%lx) reading address 0x%lx\"}",
                   AgentSafeFaultName (FaultVec),
                   FaultVec,
                   ErrCode,
                   (UINT64)Cur
                   );
        }

        WriteBuf[Off] = (UINT8)Val;
        Off++;
      }
    }

    WriteLen = (UINTN)DumpLen;
    ModeName = "mem_dump";
  } else if (HexMode) {
    if (Content == NULL) {
      FreePool (NormPath);
      return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing content for hex encoding\"}");
    }

    Status = AgentHexStringToBytes (Content, &WriteBuf, &WriteLen);
    if (EFI_ERROR (Status) || (WriteBuf == NULL) || (WriteLen == 0)) {
      if (WriteBuf != NULL) {
        FreePool (WriteBuf);
      }

      FreePool (NormPath);
      return AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid or empty hex content\"}");
    }

    if (WriteLen > (1024U * 1024U)) {
      FreePool (WriteBuf);
      FreePool (NormPath);
      return AgentStrBufAppend (ResultJson, "{\"error\":\"Hex binary exceeds 1MB limit\"}");
    }

    FreeWrite = TRUE;
    ModeName  = "hex";
  } else {
    if (Content == NULL) {
      FreePool (NormPath);
      return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing path or content\"}");
    }

    WriteLen = AsciiStrLen (Content);
    if (WriteLen > (128 * 1024)) {
      FreePool (NormPath);
      return AgentStrBufAppend (ResultJson, "{\"error\":\"Content exceeds 128KB limit\"}");
    }

    WriteBuf = (UINT8 *)Content;
    ModeName = "text";
  }

  PathUcs2 = NULL;
  Status   = AgentUtf8ToUcs2 (NormPath, &PathUcs2);
  if (EFI_ERROR (Status)) {
    if (FreeWrite && (WriteBuf != NULL)) {
      FreePool (WriteBuf);
    }

    FreePool (NormPath);
    return Status;
  }

  if (!EFI_ERROR (AgentReadFileFromEsp (PathUcs2, 64U * 1024U, &OldData, &OldSize))) {
    Existed = TRUE;
  }

  Status = AgentWriteFileToEsp (PathUcs2, WriteBuf, WriteLen);
  AgentAuditRecordFsWrite (PathUcs2, Existed, (CONST UINT8 *)OldData, OldSize, WriteLen, !EFI_ERROR (Status));
  if (OldData != NULL) {
    FreePool (OldData);
  }

  if (FreeWrite && (WriteBuf != NULL)) {
    FreePool (WriteBuf);
  }

  FreePool (PathUcs2);

  if (EFI_ERROR (Status)) {
    FreePool (NormPath);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Write failed: %r\"}", Status);
  }

  AgentStrBufAppend (ResultJson, "{\"status\":\"ok\",\"path\":");
  JsonEscapeAppend (ResultJson, NormPath);
  FreePool (NormPath);
  if (HasFromAddr) {
    AgentStrBufAppendFmt (ResultJson, ",\"mode\":\"%a\",\"from_addr\":\"0x%lx\",\"bytes_written\":%u}", ModeName, FromAddr, (UINT32)WriteLen);
  } else {
    AgentStrBufAppendFmt (ResultJson, ",\"mode\":\"%a\",\"bytes_written\":%u}", ModeName, (UINT32)WriteLen);
  }

  return EFI_SUCCESS;
}
