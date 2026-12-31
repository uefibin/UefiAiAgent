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

  {
    UINTN  RawLen = AsciiStrLen (P);
    UINTN  OutIdx = 0;

    Norm = AllocateZeroPool (RawLen + 2U);
    if (Norm == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    if (*P == '\0') {
      Norm[OutIdx++] = '\\';
    } else {
      if ((*P != '\\') && (*P != '/')) {
        Norm[OutIdx++] = '\\';
      }

      for (Idx = 0; P[Idx] != '\0'; Idx++) {
        CHAR8  Ch = (P[Idx] == '/') ? '\\' : P[Idx];
        if ((Ch == '\\') && (OutIdx > 0) && (Norm[OutIdx - 1] == '\\')) {
          continue;
        }

        Norm[OutIdx++] = Ch;
      }

      while ((OutIdx > 1) && (Norm[OutIdx - 1] == '\\')) {
        OutIdx--;
      }
    }

    Norm[OutIdx] = '\0';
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

  {
    UINTN  RawLen = AsciiStrLen (P);
    UINTN  OutIdx = 0;

    Norm = AllocateZeroPool (RawLen + 2U);
    if (Norm == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    if (*P == '\0') {
      Norm[OutIdx++] = '\\';
    } else {
      if ((*P != '\\') && (*P != '/')) {
        Norm[OutIdx++] = '\\';
      }

      for (Idx = 0; P[Idx] != '\0'; Idx++) {
        CHAR8  Ch = (P[Idx] == '/') ? '\\' : P[Idx];
        if ((Ch == '\\') && (OutIdx > 0) && (Norm[OutIdx - 1] == '\\')) {
          continue;
        }

        Norm[OutIdx++] = Ch;
      }

      while ((OutIdx > 1) && (Norm[OutIdx - 1] == '\\')) {
        OutIdx--;
      }
    }

    Norm[OutIdx] = '\0';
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

STATIC
EFI_STATUS
OpenPathRobustFs (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CONST CHAR16       *Path16,
  OUT EFI_FILE_PROTOCOL  **OutFile
  )
{
  EFI_STATUS         St;
  CHAR16             *Copy;
  CHAR16             *P;
  EFI_FILE_PROTOCOL  *Cur;
  EFI_FILE_PROTOCOL  *Next;

  *OutFile = NULL;
  if ((Root == NULL) || (Path16 == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  St = Root->Open (Root, OutFile, (CHAR16 *)Path16, EFI_FILE_MODE_READ, 0);
  if (!EFI_ERROR (St) && (*OutFile != NULL)) {
    return EFI_SUCCESS;
  }

  if ((StrCmp (Path16, L"\\") == 0) || (Path16[0] == L'\0')) {
    return St;
  }

  Copy = AllocateCopyPool ((StrLen (Path16) + 1U) * sizeof (CHAR16), Path16);
  if (Copy == NULL) {
    return St;
  }

  P   = Copy;
  Cur = Root;
  while (*P == L'\\') {
    P++;
  }

  while (*P != L'\0') {
    CHAR16   *Seg = P;
    BOOLEAN  IsLast;

    while ((*P != L'\0') && (*P != L'\\')) {
      P++;
    }

    if (*P == L'\\') {
      *P++ = L'\0';
      while (*P == L'\\') {
        P++;
      }

      IsLast = (*P == L'\0');
    } else {
      IsLast = TRUE;
    }

    if (*Seg == L'\0') {
      break;
    }

    Next = NULL;
    St   = Cur->Open (Cur, &Next, Seg, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR (St) || (Next == NULL)) {
      if (Cur != Root) {
        Cur->Close (Cur);
      }

      FreePool (Copy);
      return EFI_ERROR (St) ? St : EFI_NOT_FOUND;
    }

    if (Cur != Root) {
      Cur->Close (Cur);
    }

    Cur = Next;
    if (IsLast) {
      FreePool (Copy);
      *OutFile = Cur;
      return EFI_SUCCESS;
    }
  }

  if (Cur != Root) {
    Cur->Close (Cur);
  }

  FreePool (Copy);
  return St;
}

STATIC
CHAR8
ToLowerCh (
  IN CHAR8  Ch
  )
{
  if ((Ch >= 'A') && (Ch <= 'Z')) {
    return (CHAR8)(Ch + ('a' - 'A'));
  }

  return Ch;
}

STATIC
BOOLEAN
FsGlobMatchCi (
  IN CONST CHAR8  *Pattern,
  IN CONST CHAR8  *Text
  )
{
  CONST CHAR8  *P;
  CONST CHAR8  *T;
  CONST CHAR8  *StarP = NULL;
  CONST CHAR8  *StarT = NULL;
  BOOLEAN      HasWild = FALSE;

  if ((Pattern == NULL) || (*Pattern == '\0')) {
    return TRUE;
  }

  if (Text == NULL) {
    return FALSE;
  }

  for (P = Pattern; *P != '\0'; P++) {
    if ((*P == '*') || (*P == '?')) {
      HasWild = TRUE;
      break;
    }
  }

  if (!HasWild) {
    return (AgentAsciiStriStr (Text, Pattern) != NULL);
  }

  P = Pattern;
  T = Text;
  while (*T != '\0') {
    if ((*P == '?') || (ToLowerCh (*P) == ToLowerCh (*T))) {
      P++;
      T++;
    } else if (*P == '*') {
      StarP = P++;
      StarT = T;
    } else if (StarP != NULL) {
      P = StarP + 1;
      T = ++StarT;
    } else {
      return FALSE;
    }
  }

  while (*P == '*') {
    P++;
  }

  return (*P == '\0');
}

STATIC
BOOLEAN
FsExtMatchesCsv (
  IN CONST CHAR8  *Name,
  IN CONST CHAR8  *ExtCsv
  )
{
  CONST CHAR8  *Dot;
  CONST CHAR8  *P;
  UINTN        ExtLen;

  if ((ExtCsv == NULL) || (*ExtCsv == '\0')) {
    return TRUE;
  }

  if (Name == NULL) {
    return FALSE;
  }

  Dot = NULL;
  for (P = Name; *P != '\0'; P++) {
    if (*P == '.') {
      Dot = P;
    }
  }

  if (Dot == NULL) {
    return FALSE;
  }

  ExtLen = AsciiStrLen (Dot);
  P      = ExtCsv;
  while (*P != '\0') {
    CONST CHAR8  *Start;
    UINTN        TokLen;
    CHAR8        Tok[32];

    while ((*P == ' ') || (*P == ',') || (*P == ';')) {
      P++;
    }

    if (*P == '\0') {
      break;
    }

    Start = P;
    while ((*P != '\0') && (*P != ',') && (*P != ';') && (*P != ' ')) {
      P++;
    }

    TokLen = (UINTN)(P - Start);
    if (TokLen >= sizeof (Tok) - 1U) {
      TokLen = sizeof (Tok) - 2U;
    }

    if (Start[0] != '.') {
      Tok[0] = '.';
      CopyMem (Tok + 1, Start, TokLen);
      Tok[TokLen + 1] = '\0';
      TokLen++;
    } else {
      CopyMem (Tok, Start, TokLen);
      Tok[TokLen] = '\0';
    }

    if ((TokLen == ExtLen) && (AgentAsciiStrniCmp (Dot, Tok, ExtLen) == 0)) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
UINT64
FsGetNowSeconds (
  VOID
  )
{
  EFI_TIME  Now;

  ZeroMem (&Now, sizeof (Now));
  if (EFI_ERROR (gRT->GetTime (&Now, NULL))) {
    return 0;
  }

  return (UINT64)Now.Hour * 3600ULL + (UINT64)Now.Minute * 60ULL + (UINT64)Now.Second;
}

STATIC
BOOLEAN
FsSearchShouldStop (
  IN  UINT64   StartSec,
  IN  UINT32   TimeoutSec,
  OUT BOOLEAN  *OutTimedOut,
  OUT BOOLEAN  *OutCancelled
  )
{
  if ((gST != NULL) && (gST->ConIn != NULL)) {
    UINTN          I;
    EFI_INPUT_KEY  Key;

    for (I = 0; I < 4U; I++) {
      ZeroMem (&Key, sizeof (Key));
      if (EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
        break;
      }

      if (Key.ScanCode == SCAN_ESC) {
        if (OutCancelled != NULL) {
          *OutCancelled = TRUE;
        }

        return TRUE;
      }
    }
  }

  if (TimeoutSec > 0U) {
    UINT64  NowSec = FsGetNowSeconds ();
    UINT64  Elapsed;

    if (NowSec >= StartSec) {
      Elapsed = NowSec - StartSec;
    } else {
      Elapsed = (86400ULL - StartSec) + NowSec;
    }

    if ((Elapsed < 43200ULL) && (Elapsed >= (UINT64)TimeoutSec)) {
      if (OutTimedOut != NULL) {
        *OutTimedOut = TRUE;
      }

      return TRUE;
    }
  }

  return FALSE;
}

typedef struct {
  CONST CHAR8   *Pattern;
  UINT32        MaxDepth;
  UINT32        MaxResults;
  UINT32        TimeoutSec;
  UINT64        StartSec;
  UINT32        ScannedDirs;
  UINT32        ScannedFiles;
  UINT32        Matched;
  UINT32        PollCounter;
  BOOLEAN       Truncated;
  BOOLEAN       TimedOut;
  BOOLEAN       Cancelled;
  UINT8         *InfoBuf;
  UINTN         InfoCap;
  AGENT_STRBUF  *EntriesJson;
} FS_FIND_CTX;

STATIC
VOID
FsFindWalk (
  IN OUT FS_FIND_CTX        *Ctx,
  IN     EFI_FILE_PROTOCOL  *Dir,
  IN     CONST CHAR8        *CurPath,
  IN     UINT32             Depth
  )
{
  EFI_FILE_INFO  *Fi;
  UINTN          ReadSz;
  EFI_STATUS     St;

  if (Ctx->Truncated || Ctx->TimedOut || Ctx->Cancelled || (Depth > Ctx->MaxDepth)) {
    return;
  }

  Ctx->ScannedDirs++;
  for (;;) {
    CHAR8    *NameUtf8 = NULL;
    CHAR8    ChildPath[512];
    BOOLEAN  IsDir;

    if ((++Ctx->PollCounter & 15U) == 0U) {
      if (FsSearchShouldStop (Ctx->StartSec, Ctx->TimeoutSec, &Ctx->TimedOut, &Ctx->Cancelled)) {
        return;
      }
    }

    ReadSz = Ctx->InfoCap;
    St     = Dir->Read (Dir, &ReadSz, Ctx->InfoBuf);
    if (St == EFI_BUFFER_TOO_SMALL) {
      UINT8  *NewBuf = AllocateZeroPool (ReadSz + 64U);
      if (NewBuf == NULL) {
        Ctx->Truncated = TRUE;
        return;
      }

      FreePool (Ctx->InfoBuf);
      Ctx->InfoBuf = NewBuf;
      Ctx->InfoCap = ReadSz + 64U;
      ReadSz       = Ctx->InfoCap;
      St           = Dir->Read (Dir, &ReadSz, Ctx->InfoBuf);
    }

    if (EFI_ERROR (St) || (ReadSz == 0)) {
      break;
    }

    Fi = (EFI_FILE_INFO *)Ctx->InfoBuf;
    if ((StrCmp (Fi->FileName, L".") == 0) || (StrCmp (Fi->FileName, L"..") == 0)) {
      continue;
    }

    if (EFI_ERROR (AgentUcs2ToUtf8 (Fi->FileName, &NameUtf8)) || (NameUtf8 == NULL)) {
      continue;
    }

    if (AsciiStrCmp (CurPath, "\\") == 0) {
      AsciiSPrint (ChildPath, sizeof (ChildPath), "\\%a", NameUtf8);
    } else {
      AsciiSPrint (ChildPath, sizeof (ChildPath), "%a\\%a", CurPath, NameUtf8);
    }

    IsDir = ((Fi->Attribute & EFI_FILE_DIRECTORY) != 0);
    if (!IsDir) {
      Ctx->ScannedFiles++;
    }

    if (FsGlobMatchCi (Ctx->Pattern, NameUtf8)) {
      if (Ctx->Matched >= Ctx->MaxResults) {
        Ctx->Truncated = TRUE;
        FreePool (NameUtf8);
        return;
      }

      if (Ctx->Matched > 0U) {
        AgentStrBufAppendChar (Ctx->EntriesJson, ',');
      }

      AgentStrBufAppend (Ctx->EntriesJson, "{\"path\":");
      JsonEscapeAppend (Ctx->EntriesJson, ChildPath);
      AgentStrBufAppendFmt (Ctx->EntriesJson, ",\"dir\":%a,\"size\":%lu}", IsDir ? "true" : "false", Fi->FileSize);
      Ctx->Matched++;
    }

    FreePool (NameUtf8);

    if (IsDir && (Depth < Ctx->MaxDepth)) {
      EFI_FILE_PROTOCOL  *SubDir = NULL;
      if (!EFI_ERROR (Dir->Open (Dir, &SubDir, Fi->FileName, EFI_FILE_MODE_READ, 0)) && (SubDir != NULL)) {
        FsFindWalk (Ctx, SubDir, ChildPath, Depth + 1U);
        SubDir->Close (SubDir);
        if (Ctx->Truncated || Ctx->TimedOut || Ctx->Cancelled) {
          return;
        }
      }
    }
  }
}

EFI_STATUS
EFIAPI
ToolExecFsFind (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8        *PathUtf8;
  CONST CHAR8        *Pattern;
  UINT64             TmpVal;
  INTN               VolIdx = -1;
  CHAR8              *NormPath = NULL;
  CHAR16             *Path16 = NULL;
  EFI_FILE_PROTOCOL  *Root = NULL;
  EFI_FILE_PROTOCOL  *StartDir = NULL;
  FS_FIND_CTX        Ctx;
  AGENT_STRBUF       EntriesJson;
  EFI_STATUS         Status;

  PathUtf8 = JsonGetString (JsonGetObjectField (Args, "path"));
  if ((PathUtf8 == NULL) || (*PathUtf8 == '\0')) {
    PathUtf8 = "\\";
  }

  Pattern = JsonGetString (JsonGetObjectField (Args, "pattern"));
  ZeroMem (&Ctx, sizeof (Ctx));
  Ctx.Pattern    = Pattern;
  Ctx.MaxDepth   = 6U;
  Ctx.MaxResults = 100U;
  Ctx.TimeoutSec = 15U;

  if (AgentToolGetUint64 (Args, "max_depth", &TmpVal)) {
    Ctx.MaxDepth = (TmpVal < 1ULL) ? 1U : ((TmpVal > 16ULL) ? 16U : (UINT32)TmpVal);
  }

  if (AgentToolGetUint64 (Args, "max_results", &TmpVal)) {
    Ctx.MaxResults = (TmpVal < 1ULL) ? 1U : ((TmpVal > 500ULL) ? 500U : (UINT32)TmpVal);
  }

  if (AgentToolGetUint64 (Args, "timeout_sec", &TmpVal)) {
    Ctx.TimeoutSec = (TmpVal < 1ULL) ? 1U : ((TmpVal > 60ULL) ? 60U : (UINT32)TmpVal);
  }

  Status = NormalizeFsPathAndVol (Args, PathUtf8, &VolIdx, &NormPath);
  if (EFI_ERROR (Status)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid path\"}");
  }

  Status = AgentUtf8ToUcs2 (NormPath, &Path16);
  if (EFI_ERROR (Status) || (Path16 == NULL)) {
    FreePool (NormPath);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = OpenVolumeByIndex (VolIdx, &Root, NULL);
  if (EFI_ERROR (Status) || (Root == NULL)) {
    FreePool (Path16);
    FreePool (NormPath);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Open volume failed: %r\"}", Status);
  }

  if (StrCmp (Path16, L"\\") == 0) {
    StartDir = Root;
  } else {
    Status = OpenPathRobustFs (Root, Path16, &StartDir);
    if (EFI_ERROR (Status) || (StartDir == NULL)) {
      Root->Close (Root);
      FreePool (Path16);
      FreePool (NormPath);
      return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Open dir failed: %r\"}", Status);
    }
  }

  FreePool (Path16);
  Ctx.InfoCap = sizeof (EFI_FILE_INFO) + 512U;
  Ctx.InfoBuf = AllocateZeroPool (Ctx.InfoCap);
  if ((Ctx.InfoBuf == NULL) || EFI_ERROR (AgentStrBufInit (&EntriesJson, 512))) {
    if (Ctx.InfoBuf != NULL) FreePool (Ctx.InfoBuf);
    if (StartDir != Root) StartDir->Close (StartDir);
    Root->Close (Root);
    FreePool (NormPath);
    return EFI_OUT_OF_RESOURCES;
  }

  Ctx.EntriesJson = &EntriesJson;
  Ctx.StartSec    = FsGetNowSeconds ();
  FsFindWalk (&Ctx, StartDir, NormPath, 1U);

  FreePool (Ctx.InfoBuf);
  if (StartDir != Root) {
    StartDir->Close (StartDir);
  }

  Root->Close (Root);

  AgentStrBufAppendFmt (ResultJson, "{\"volume\":%ld,\"path\":", (INT64)VolIdx);
  JsonEscapeAppend (ResultJson, NormPath);
  FreePool (NormPath);
  AgentStrBufAppendFmt (
    ResultJson,
    ",\"scanned_dirs\":%u,\"scanned_files\":%u,\"matched\":%u,\"truncated\":%a,\"timed_out\":%a,\"cancelled\":%a,\"entries\":[%a]}",
    Ctx.ScannedDirs,
    Ctx.ScannedFiles,
    Ctx.Matched,
    Ctx.Truncated ? "true" : "false",
    Ctx.TimedOut ? "true" : "false",
    Ctx.Cancelled ? "true" : "false",
    (EntriesJson.Data != NULL) ? EntriesJson.Data : ""
    );
  AgentStrBufFree (&EntriesJson);
  return EFI_SUCCESS;
}

typedef struct {
  CONST CHAR8   *Query;
  UINTN         QueryLen;
  BOOLEAN       IgnoreCase;
  CONST CHAR8   *ExtCsv;
  BOOLEAN       IncludeBinary;
  UINT32        MaxDepth;
  UINT32        MaxHits;
  UINT64        MaxFileBytes;
  UINT32        ContextChars;
  UINT32        TimeoutSec;
  UINT64        StartSec;
  UINT32        ScannedFiles;
  UINT64        ScannedBytes;
  UINT32        HitCount;
  UINT32        PollCounter;
  BOOLEAN       Truncated;
  BOOLEAN       TimedOut;
  BOOLEAN       Cancelled;
  UINT8         *ChunkBuf;
  UINTN         ChunkCap;
  AGENT_STRBUF  *HitsJson;
} FS_GREP_CTX;

STATIC
BOOLEAN
FsMatchAt (
  IN CONST UINT8  *Hay,
  IN CONST CHAR8  *Needle,
  IN UINTN        Len,
  IN BOOLEAN      IgnoreCase
  )
{
  UINTN  I;

  if (IgnoreCase) {
    for (I = 0; I < Len; I++) {
      if (ToLowerCh ((CHAR8)Hay[I]) != ToLowerCh (Needle[I])) {
        return FALSE;
      }
    }

    return TRUE;
  }

  for (I = 0; I < Len; I++) {
    if ((CHAR8)Hay[I] != Needle[I]) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
VOID
FsGrepFile (
  IN OUT FS_GREP_CTX        *Ctx,
  IN     EFI_FILE_PROTOCOL  *File,
  IN     CONST CHAR8        *FilePath
  )
{
  UINTN          Carry     = 0;
  UINTN          LineBase  = 1U;
  BOOLEAN        FirstChunk = TRUE;
  UINT64         FileBytes = 0;
  UINTN          ReadSz;
  EFI_STATUS     St;

  Ctx->ScannedFiles++;
  for (;;) {
    UINTN  Total;
    UINTN  ScanEnd;
    UINTN  I;

    if (FsSearchShouldStop (Ctx->StartSec, Ctx->TimeoutSec, &Ctx->TimedOut, &Ctx->Cancelled)) {
      return;
    }

    if (FileBytes >= Ctx->MaxFileBytes) {
      break;
    }

    ReadSz = Ctx->ChunkCap - Carry;
    if ((UINT64)ReadSz > (Ctx->MaxFileBytes - FileBytes)) {
      ReadSz = (UINTN)(Ctx->MaxFileBytes - FileBytes);
    }

    if (ReadSz == 0) {
      break;
    }

    St = File->Read (File, &ReadSz, Ctx->ChunkBuf + Carry);
    if (EFI_ERROR (St) || (ReadSz == 0)) {
      break;
    }

    FileBytes         += ReadSz;
    Ctx->ScannedBytes += ReadSz;
    Total              = Carry + ReadSz;

    if (FirstChunk && !Ctx->IncludeBinary) {
      UINTN  ProbeLen = (Total < 512U) ? Total : 512U;
      for (I = 0; I < ProbeLen; I++) {
        if (Ctx->ChunkBuf[I] == 0) {
          return;
        }
      }
    }

    FirstChunk = FALSE;
    if (Total < Ctx->QueryLen) {
      Carry = Total;
      continue;
    }

    ScanEnd = Total - Ctx->QueryLen;
    for (I = 0; I <= ScanEnd; I++) {
      if (!FsMatchAt (Ctx->ChunkBuf + I, Ctx->Query, Ctx->QueryLen, Ctx->IgnoreCase)) {
        continue;
      }

      {
        UINTN  LineNo = LineBase;
        UINTN  J;
        UINTN  S;
        UINTN  E;
        CHAR8  Snippet[512];
        UINTN  SnipLen = 0;

        if (I >= Carry) {
          for (J = Carry; J < I; J++) {
            if (Ctx->ChunkBuf[J] == '\n') {
              LineNo++;
            }
          }
        } else {
          for (J = I; J < Carry; J++) {
            if ((Ctx->ChunkBuf[J] == '\n') && (LineNo > 1U)) {
              LineNo--;
            }
          }
        }

        S = (I > Ctx->ContextChars) ? (I - Ctx->ContextChars) : 0;
        E = I + Ctx->QueryLen + Ctx->ContextChars;
        if (E > Total) {
          E = Total;
        }

        for (J = S; (J < E) && (SnipLen + 1U < sizeof (Snippet)); J++) {
          CHAR8  C = (CHAR8)Ctx->ChunkBuf[J];
          if ((C == '\r') || (C == '\n') || (C == '\t')) {
            C = ' ';
          } else if ((UINT8)C < 0x20U) {
            C = '.';
          }

          Snippet[SnipLen++] = C;
        }

        Snippet[SnipLen] = '\0';

        if (Ctx->HitCount >= Ctx->MaxHits) {
          Ctx->Truncated = TRUE;
          return;
        }

        if (Ctx->HitCount > 0U) {
          AgentStrBufAppendChar (Ctx->HitsJson, ',');
        }

        AgentStrBufAppend (Ctx->HitsJson, "{\"path\":");
        JsonEscapeAppend (Ctx->HitsJson, FilePath);
        AgentStrBufAppendFmt (Ctx->HitsJson, ",\"line\":%u,\"snippet\":", (UINT32)LineNo);
        JsonEscapeAppend (Ctx->HitsJson, Snippet);
        AgentStrBufAppendChar (Ctx->HitsJson, '}');
        Ctx->HitCount++;
        I += Ctx->QueryLen - 1U;
      }
    }

    for (I = Carry; I < Total; I++) {
      if (Ctx->ChunkBuf[I] == '\n') {
        LineBase++;
      }
    }

    Carry = (Ctx->QueryLen > 1U) ? (Ctx->QueryLen - 1U) : 0U;
    if (Carry > Total) {
      Carry = Total;
    }

    if (Carry > 0U) {
      CopyMem (Ctx->ChunkBuf, Ctx->ChunkBuf + (Total - Carry), Carry);
    }
  }
}

STATIC
VOID
FsGrepWalk (
  IN OUT FS_GREP_CTX        *Ctx,
  IN     EFI_FILE_PROTOCOL  *Dir,
  IN     CONST CHAR8        *CurPath,
  IN     UINT32             Depth
  )
{
  UINT8          *InfoBuf;
  UINTN          InfoCap;
  EFI_FILE_INFO  *Fi;
  UINTN          ReadSz;
  EFI_STATUS     St;

  if (Ctx->Truncated || Ctx->TimedOut || Ctx->Cancelled || (Depth > Ctx->MaxDepth)) {
    return;
  }

  InfoCap = sizeof (EFI_FILE_INFO) + 512U;
  InfoBuf = AllocateZeroPool (InfoCap);
  if (InfoBuf == NULL) {
    Ctx->Truncated = TRUE;
    return;
  }

  for (;;) {
    CHAR8    *NameUtf8 = NULL;
    CHAR8    ChildPath[512];
    BOOLEAN  IsDir;

    if ((++Ctx->PollCounter & 7U) == 0U) {
      if (FsSearchShouldStop (Ctx->StartSec, Ctx->TimeoutSec, &Ctx->TimedOut, &Ctx->Cancelled)) {
        break;
      }
    }

    ReadSz = InfoCap;
    St     = Dir->Read (Dir, &ReadSz, InfoBuf);
    if (St == EFI_BUFFER_TOO_SMALL) {
      UINT8  *NewBuf = AllocateZeroPool (ReadSz + 64U);
      if (NewBuf == NULL) {
        Ctx->Truncated = TRUE;
        break;
      }

      FreePool (InfoBuf);
      InfoBuf = NewBuf;
      InfoCap = ReadSz + 64U;
      ReadSz  = InfoCap;
      St      = Dir->Read (Dir, &ReadSz, InfoBuf);
    }

    if (EFI_ERROR (St) || (ReadSz == 0)) {
      break;
    }

    Fi = (EFI_FILE_INFO *)InfoBuf;
    if ((StrCmp (Fi->FileName, L".") == 0) || (StrCmp (Fi->FileName, L"..") == 0)) {
      continue;
    }

    if (EFI_ERROR (AgentUcs2ToUtf8 (Fi->FileName, &NameUtf8)) || (NameUtf8 == NULL)) {
      continue;
    }

    if (AsciiStrCmp (CurPath, "\\") == 0) {
      AsciiSPrint (ChildPath, sizeof (ChildPath), "\\%a", NameUtf8);
    } else {
      AsciiSPrint (ChildPath, sizeof (ChildPath), "%a\\%a", CurPath, NameUtf8);
    }

    IsDir = ((Fi->Attribute & EFI_FILE_DIRECTORY) != 0);
    if (IsDir) {
      FreePool (NameUtf8);
      if (Depth < Ctx->MaxDepth) {
        EFI_FILE_PROTOCOL  *SubDir = NULL;
        if (!EFI_ERROR (Dir->Open (Dir, &SubDir, Fi->FileName, EFI_FILE_MODE_READ, 0)) && (SubDir != NULL)) {
          FsGrepWalk (Ctx, SubDir, ChildPath, Depth + 1U);
          SubDir->Close (SubDir);
          if (Ctx->Truncated || Ctx->TimedOut || Ctx->Cancelled) {
            break;
          }
        }
      }
    } else {
      BOOLEAN  Want = FsExtMatchesCsv (NameUtf8, Ctx->ExtCsv);
      FreePool (NameUtf8);
      if (Want) {
        EFI_FILE_PROTOCOL  *File = NULL;
        if (!EFI_ERROR (Dir->Open (Dir, &File, Fi->FileName, EFI_FILE_MODE_READ, 0)) && (File != NULL)) {
          FsGrepFile (Ctx, File, ChildPath);
          File->Close (File);
          if (Ctx->Truncated || Ctx->TimedOut || Ctx->Cancelled) {
            break;
          }
        }
      }
    }
  }

  FreePool (InfoBuf);
}

EFI_STATUS
EFIAPI
ToolExecFsGrep (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8        *PathUtf8;
  CONST CHAR8        *Query;
  UINT64             TmpVal;
  INTN               VolIdx = -1;
  CHAR8              *NormPath = NULL;
  CHAR16             *Path16 = NULL;
  EFI_FILE_PROTOCOL  *Root = NULL;
  EFI_FILE_PROTOCOL  *Target = NULL;
  BOOLEAN            IsDir = TRUE;
  FS_GREP_CTX        Ctx;
  AGENT_STRBUF       HitsJson;
  EFI_STATUS         Status;

  Query = JsonGetString (JsonGetObjectField (Args, "query"));
  if ((Query == NULL) || (*Query == '\0')) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing required 'query' argument\"}");
  }

  PathUtf8 = JsonGetString (JsonGetObjectField (Args, "path"));
  if ((PathUtf8 == NULL) || (*PathUtf8 == '\0')) {
    PathUtf8 = "\\";
  }

  ZeroMem (&Ctx, sizeof (Ctx));
  Ctx.Query        = Query;
  Ctx.QueryLen     = AsciiStrLen (Query);
  Ctx.IgnoreCase   = TRUE;
  Ctx.ExtCsv       = JsonGetString (JsonGetObjectField (Args, "ext"));
  Ctx.MaxDepth     = 8U;
  Ctx.MaxHits      = 30U;
  Ctx.MaxFileBytes = 1024ULL * 1024ULL;
  Ctx.ContextChars = 120U;
  Ctx.TimeoutSec   = 20U;

  JsonGetBool (JsonGetObjectField (Args, "ignore_case"), &Ctx.IgnoreCase);
  JsonGetBool (JsonGetObjectField (Args, "include_binary"), &Ctx.IncludeBinary);
  if (AgentToolGetUint64 (Args, "max_depth", &TmpVal)) {
    Ctx.MaxDepth = (TmpVal < 1ULL) ? 1U : ((TmpVal > 16ULL) ? 16U : (UINT32)TmpVal);
  }

  if (AgentToolGetUint64 (Args, "max_hits", &TmpVal)) {
    Ctx.MaxHits = (TmpVal < 1ULL) ? 1U : ((TmpVal > 100ULL) ? 100U : (UINT32)TmpVal);
  }

  if (AgentToolGetUint64 (Args, "max_file_kb", &TmpVal)) {
    UINT64  Kb = (TmpVal < 1ULL) ? 1ULL : ((TmpVal > 8192ULL) ? 8192ULL : TmpVal);
    Ctx.MaxFileBytes = Kb * 1024ULL;
  }

  if (AgentToolGetUint64 (Args, "context_chars", &TmpVal)) {
    Ctx.ContextChars = (TmpVal > 400ULL) ? 400U : (UINT32)TmpVal;
  }

  if (AgentToolGetUint64 (Args, "timeout_sec", &TmpVal)) {
    Ctx.TimeoutSec = (TmpVal < 1ULL) ? 1U : ((TmpVal > 60ULL) ? 60U : (UINT32)TmpVal);
  }

  Status = NormalizeFsPathAndVol (Args, PathUtf8, &VolIdx, &NormPath);
  if (EFI_ERROR (Status)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid path\"}");
  }

  Status = AgentUtf8ToUcs2 (NormPath, &Path16);
  if (EFI_ERROR (Status) || (Path16 == NULL)) {
    FreePool (NormPath);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = OpenVolumeByIndex (VolIdx, &Root, NULL);
  if (EFI_ERROR (Status) || (Root == NULL)) {
    FreePool (Path16);
    FreePool (NormPath);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Open volume failed: %r\"}", Status);
  }

  if (StrCmp (Path16, L"\\") == 0) {
    Target = Root;
    IsDir  = TRUE;
  } else {
    UINTN          InfoSz = sizeof (EFI_FILE_INFO) + 512U;
    EFI_FILE_INFO  *Info;

    Status = OpenPathRobustFs (Root, Path16, &Target);
    if (EFI_ERROR (Status) || (Target == NULL)) {
      Root->Close (Root);
      FreePool (Path16);
      FreePool (NormPath);
      return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Open path failed: %r\"}", Status);
    }

    Info = AllocateZeroPool (InfoSz);
    if (Info != NULL) {
      if (!EFI_ERROR (Target->GetInfo (Target, &gEfiFileInfoGuid, &InfoSz, Info))) {
        IsDir = ((Info->Attribute & EFI_FILE_DIRECTORY) != 0);
      }

      FreePool (Info);
    }
  }

  FreePool (Path16);
  Ctx.ChunkCap = 65536U;
  if (Ctx.QueryLen >= Ctx.ChunkCap) {
    if (Target != Root) Target->Close (Target);
    Root->Close (Root);
    FreePool (NormPath);
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Query too long\"}");
  }

  Ctx.ChunkBuf = AllocatePool (Ctx.ChunkCap);
  if ((Ctx.ChunkBuf == NULL) || EFI_ERROR (AgentStrBufInit (&HitsJson, 512))) {
    if (Ctx.ChunkBuf != NULL) FreePool (Ctx.ChunkBuf);
    if (Target != Root) Target->Close (Target);
    Root->Close (Root);
    FreePool (NormPath);
    return EFI_OUT_OF_RESOURCES;
  }

  Ctx.HitsJson = &HitsJson;
  Ctx.StartSec = FsGetNowSeconds ();
  if (IsDir) {
    FsGrepWalk (&Ctx, Target, NormPath, 1U);
  } else {
    FsGrepFile (&Ctx, Target, NormPath);
  }

  FreePool (Ctx.ChunkBuf);
  if (Target != Root) {
    Target->Close (Target);
  }

  Root->Close (Root);

  AgentStrBufAppendFmt (ResultJson, "{\"volume\":%ld,\"path\":", (INT64)VolIdx);
  JsonEscapeAppend (ResultJson, NormPath);
  FreePool (NormPath);
  AgentStrBufAppend (ResultJson, ",\"query\":");
  JsonEscapeAppend (ResultJson, Query);
  AgentStrBufAppendFmt (
    ResultJson,
    ",\"scanned_files\":%u,\"scanned_bytes\":%lu,\"hit_count\":%u,\"truncated\":%a,\"timed_out\":%a,\"cancelled\":%a,\"hits\":[%a]}",
    Ctx.ScannedFiles,
    Ctx.ScannedBytes,
    Ctx.HitCount,
    Ctx.Truncated ? "true" : "false",
    Ctx.TimedOut ? "true" : "false",
    Ctx.Cancelled ? "true" : "false",
    (HitsJson.Data != NULL) ? HitsJson.Data : ""
    );
  AgentStrBufFree (&HitsJson);
  return EFI_SUCCESS;
}
