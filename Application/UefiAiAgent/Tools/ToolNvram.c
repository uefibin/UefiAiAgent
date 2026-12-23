/** @file
  NVRAM variable enumeration, inspection, and BootNext control tools.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include "AgentPolicy.h"
#include <Guid/GlobalVariable.h>
#include <Protocol/DevicePath.h>
#include <Protocol/DevicePathToText.h>
#include <Library/DevicePathLib.h>

STATIC
BOOLEAN
IsProtectedSecurityVar (
  IN CONST CHAR8  *Name
  )
{
  if (Name == NULL) {
    return TRUE;
  }

  if ((AgentAsciiStriCmp (Name, "PK") == 0) ||
      (AgentAsciiStriCmp (Name, "KEK") == 0) ||
      (AgentAsciiStriCmp (Name, "db") == 0) ||
      (AgentAsciiStriCmp (Name, "dbx") == 0) ||
      (AgentAsciiStriCmp (Name, "SecureBoot") == 0) ||
      (AgentAsciiStriCmp (Name, "SetupMode") == 0) ||
      (AgentAsciiStriCmp (Name, "AuditMode") == 0) ||
      (AgentAsciiStriCmp (Name, "DeployedMode") == 0) ||
      (AgentAsciiStriCmp (Name, "VendorKeys") == 0))
  {
    return TRUE;
  }

  return FALSE;
}

STATIC
VOID
FormatGuidAscii (
  IN  CONST EFI_GUID  *Guid,
  OUT CHAR8           *Buf,
  IN  UINTN           BufSize
  )
{
  if ((Guid == NULL) || (Buf == NULL) || (BufSize == 0)) {
    return;
  }

  AsciiSPrint (
    Buf,
    BufSize,
    "%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
    (UINT32)Guid->Data1,
    (UINT32)Guid->Data2,
    (UINT32)Guid->Data3,
    (UINT32)Guid->Data4[0],
    (UINT32)Guid->Data4[1],
    (UINT32)Guid->Data4[2],
    (UINT32)Guid->Data4[3],
    (UINT32)Guid->Data4[4],
    (UINT32)Guid->Data4[5],
    (UINT32)Guid->Data4[6],
    (UINT32)Guid->Data4[7]
    );
}

STATIC
BOOLEAN
ParseHexNibble (
  IN  CHAR8  Ch,
  OUT UINT8  *OutVal
  )
{
  if ((Ch >= '0') && (Ch <= '9')) {
    *OutVal = (UINT8)(Ch - '0');
    return TRUE;
  }

  if ((Ch >= 'a') && (Ch <= 'f')) {
    *OutVal = (UINT8)(Ch - 'a' + 10);
    return TRUE;
  }

  if ((Ch >= 'A') && (Ch <= 'F')) {
    *OutVal = (UINT8)(Ch - 'A' + 10);
    return TRUE;
  }

  return FALSE;
}

STATIC
BOOLEAN
ParseHexUint32 (
  IN  CONST CHAR8  *Str,
  IN  UINTN        Digits,
  OUT UINT32       *OutVal
  )
{
  UINTN   Idx;
  UINT32  Acc = 0;
  UINT8   Nib;

  for (Idx = 0; Idx < Digits; Idx++) {
    if (!ParseHexNibble (Str[Idx], &Nib)) {
      return FALSE;
    }

    Acc = (Acc << 4) | (UINT32)Nib;
  }

  *OutVal = Acc;
  return TRUE;
}

STATIC
BOOLEAN
ParseGuidAscii (
  IN  CONST CHAR8  *Str,
  OUT EFI_GUID     *OutGuid
  )
{
  EFI_GUID  Tmp;
  UINT32    V1;
  UINT32    V2;
  UINT32    V3;
  UINTN     Idx;

  if ((Str == NULL) || (OutGuid == NULL) || (AsciiStrLen (Str) != 36)) {
    return FALSE;
  }

  if ((Str[8] != '-') || (Str[13] != '-') || (Str[18] != '-') || (Str[23] != '-')) {
    return FALSE;
  }

  if (!ParseHexUint32 (Str, 8, &V1) ||
      !ParseHexUint32 (Str + 9, 4, &V2) ||
      !ParseHexUint32 (Str + 14, 4, &V3))
  {
    return FALSE;
  }

  Tmp.Data1 = V1;
  Tmp.Data2 = (UINT16)V2;
  Tmp.Data3 = (UINT16)V3;

  for (Idx = 0; Idx < 2; Idx++) {
    UINT32  ByteVal = 0;
    if (!ParseHexUint32 (Str + 19 + Idx * 2, 2, &ByteVal)) {
      return FALSE;
    }

    Tmp.Data4[Idx] = (UINT8)ByteVal;
  }

  for (Idx = 0; Idx < 6; Idx++) {
    UINT32  ByteVal = 0;
    if (!ParseHexUint32 (Str + 24 + Idx * 2, 2, &ByteVal)) {
      return FALSE;
    }

    Tmp.Data4[2 + Idx] = (UINT8)ByteVal;
  }

  CopyMem (OutGuid, &Tmp, sizeof (EFI_GUID));
  return TRUE;
}

STATIC
BOOLEAN
FindVariableGuidByName (
  IN  CONST CHAR16  *TargetName,
  OUT EFI_GUID      *OutGuid
  )
{
  CHAR16      *VarName;
  UINTN       VarBufBytes;
  UINTN       NameSize;
  EFI_GUID    VendorGuid;
  EFI_STATUS  Status;
  UINTN       Scanned;

  if ((TargetName == NULL) || (OutGuid == NULL)) {
    return FALSE;
  }

  VarBufBytes = 512;
  VarName     = AllocateZeroPool (VarBufBytes);
  if (VarName == NULL) {
    return FALSE;
  }

  ZeroMem (&VendorGuid, sizeof (VendorGuid));
  for (Scanned = 0; Scanned < 2048; Scanned++) {
    NameSize = VarBufBytes;
    Status   = gRT->GetNextVariableName (&NameSize, VarName, &VendorGuid);
    if (Status == EFI_BUFFER_TOO_SMALL) {
      CHAR16  *NewBuf = AllocateZeroPool (NameSize + 64);
      if (NewBuf == NULL) {
        break;
      }

      CopyMem (NewBuf, VarName, VarBufBytes);
      FreePool (VarName);
      VarName     = NewBuf;
      VarBufBytes = NameSize + 64;
      NameSize    = VarBufBytes;
      Status      = gRT->GetNextVariableName (&NameSize, VarName, &VendorGuid);
    }

    if (EFI_ERROR (Status)) {
      break;
    }

    if (StrCmp (VarName, TargetName) == 0) {
      CopyMem (OutGuid, &VendorGuid, sizeof (EFI_GUID));
      FreePool (VarName);
      return TRUE;
    }
  }

  FreePool (VarName);
  return FALSE;
}

EFI_STATUS
EFIAPI
ToolExecNvramList (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8  *Prefix;
  CHAR16       *VarName;
  UINTN        VarBufBytes;
  UINTN        NameSize;
  EFI_GUID     VendorGuid;
  EFI_STATUS   Status;
  UINTN        Count;
  CHAR8        *NameUtf8;
  UINTN        DataSize;
  UINT32       Attr;

  Prefix      = JsonGetString (JsonGetObjectField (Args, "prefix"));
  VarBufBytes = 512;
  VarName     = AllocateZeroPool (VarBufBytes);
  if (VarName == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  AgentStrBufAppend (ResultJson, "{\"variables\":[");
  Count = 0;

  while (Count < 64) {
    NameSize = VarBufBytes;
    Status   = gRT->GetNextVariableName (&NameSize, VarName, &VendorGuid);
    if (Status == EFI_BUFFER_TOO_SMALL) {
      CHAR16  *NewBuf = AllocateZeroPool (NameSize + 64);
      if (NewBuf == NULL) {
        break;
      }

      CopyMem (NewBuf, VarName, VarBufBytes);
      FreePool (VarName);
      VarName     = NewBuf;
      VarBufBytes = NameSize + 64;
      NameSize    = VarBufBytes;
      Status      = gRT->GetNextVariableName (&NameSize, VarName, &VendorGuid);
    }

    if (EFI_ERROR (Status)) {
      break;
    }

    NameUtf8 = NULL;
    if (EFI_ERROR (AgentUcs2ToUtf8 (VarName, &NameUtf8))) {
      continue;
    }

    if ((Prefix != NULL) && (Prefix[0] != '\0') &&
        (AgentAsciiStrniCmp (NameUtf8, Prefix, AsciiStrLen (Prefix)) != 0))
    {
      FreePool (NameUtf8);
      continue;
    }

    DataSize = 0;
    Attr     = 0;
    gRT->GetVariable (VarName, &VendorGuid, &Attr, &DataSize, NULL);

    if (Count > 0) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    Count++;
    {
      CHAR8  GuidStr[40];
      FormatGuidAscii (&VendorGuid, GuidStr, sizeof (GuidStr));
      AgentStrBufAppend (ResultJson, "{\"name\":");
      JsonEscapeAppend (ResultJson, NameUtf8);
      AgentStrBufAppendFmt (ResultJson, ",\"guid\":\"%a\",\"size\":%u,\"attr\":\"0x%x\"}", GuidStr, (UINT32)DataSize, Attr);
    }
    FreePool (NameUtf8);
  }

  FreePool (VarName);
  AgentStrBufAppend (ResultJson, "]}");
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecNvramGet (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8  *NameUtf8;
  CONST CHAR8  *NsUtf8;
  CONST CHAR8  *GuidArg;
  EFI_GUID     ExplicitGuid;
  EFI_GUID     MatchedGuid;
  EFI_GUID     *TargetGuid;
  CHAR16       *NameUcs2;
  UINTN        DataSize;
  UINT32       Attr;
  UINT8        *Data;
  EFI_STATUS   Status;
  UINTN        Idx;
  CHAR8        GuidStr[40];

  NameUtf8 = JsonGetString (JsonGetObjectField (Args, "name"));
  if ((NameUtf8 == NULL) || (*NameUtf8 == '\0')) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing variable name\"}");
  }

  NsUtf8  = JsonGetString (JsonGetObjectField (Args, "namespace"));
  GuidArg = JsonGetString (JsonGetObjectField (Args, "guid"));

  if ((GuidArg != NULL) && (*GuidArg != '\0')) {
    if (!ParseGuidAscii (GuidArg, &ExplicitGuid)) {
      return AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid guid format\"}");
    }

    TargetGuid = &ExplicitGuid;
  } else {
    TargetGuid = ((NsUtf8 != NULL) && (AgentAsciiStriCmp (NsUtf8, "agent") == 0))
                 ? &gUefiAiAgentPkgTokenSpaceGuid
                 : &gEfiGlobalVariableGuid;
  }

  NameUcs2 = NULL;
  Status   = AgentUtf8ToUcs2 (NameUtf8, &NameUcs2);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DataSize = 0;
  Attr     = 0;
  Status   = gRT->GetVariable (NameUcs2, TargetGuid, &Attr, &DataSize, NULL);
  if ((Status == EFI_NOT_FOUND) && ((GuidArg == NULL) || (*GuidArg == '\0'))) {
    if (FindVariableGuidByName (NameUcs2, &MatchedGuid)) {
      TargetGuid = &MatchedGuid;
      DataSize   = 0;
      Attr       = 0;
      Status     = gRT->GetVariable (NameUcs2, TargetGuid, &Attr, &DataSize, NULL);
    }
  }

  if (Status != EFI_BUFFER_TOO_SMALL) {
    FreePool (NameUcs2);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Variable not found: %r\"}", Status);
  }

  FormatGuidAscii (TargetGuid, GuidStr, sizeof (GuidStr));
  if (DataSize > (512 * 1024)) {
    FreePool (NameUcs2);
    AgentStrBufAppend (ResultJson, "{\"name\":");
    JsonEscapeAppend (ResultJson, NameUtf8);
    AgentStrBufAppendFmt (
      ResultJson,
      ",\"guid\":\"%a\",\"size\":%u,\"attr\":\"0x%x\",\"note\":\"value >512KB skipped\"}",
      GuidStr,
      (UINT32)DataSize,
      Attr
      );
    return EFI_SUCCESS;
  }

  Data = AllocateZeroPool (DataSize + 2);
  if (Data == NULL) {
    FreePool (NameUcs2);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = gRT->GetVariable (NameUcs2, TargetGuid, &Attr, &DataSize, Data);
  FreePool (NameUcs2);
  if (EFI_ERROR (Status)) {
    FreePool (Data);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"GetVariable failed: %r\"}", Status);
  }

  AgentStrBufAppend (ResultJson, "{\"name\":");
  JsonEscapeAppend (ResultJson, NameUtf8);
  AgentStrBufAppendFmt (ResultJson, ",\"guid\":\"%a\",\"size\":%u,\"attr\":\"0x%x\"", GuidStr, (UINT32)DataSize, Attr);

  if ((AgentAsciiStriCmp (NameUtf8, "BootOrder") == 0) && ((DataSize % 2) == 0)) {
    UINT16  *Order = (UINT16 *)Data;
    UINTN   Items  = DataSize / 2;
    AgentStrBufAppend (ResultJson, ",\"boot_order\":[");
    for (Idx = 0; Idx < Items; Idx++) {
      if (Idx > 0) {
        AgentStrBufAppendChar (ResultJson, ',');
      }

      AgentStrBufAppendFmt (ResultJson, "\"Boot%04X\"", Order[Idx]);
    }

    AgentStrBufAppendChar (ResultJson, ']');
  } else if ((AgentAsciiStrniCmp (NameUtf8, "Boot", 4) == 0) && (AsciiStrLen (NameUtf8) == 8) && (DataSize > 6)) {
    UINT32  LoadAttr = *(UINT32 *)Data;
    CHAR16  *Desc    = (CHAR16 *)(Data + 6);
    CHAR8   *DescUtf8 = NULL;
    AgentUcs2ToUtf8 (Desc, &DescUtf8);
    AgentStrBufAppendFmt (ResultJson, ",\"active\":%a,\"description\":", ((LoadAttr & 0x1) != 0) ? "true" : "false");
    JsonEscapeAppend (ResultJson, (DescUtf8 != NULL) ? DescUtf8 : "");
    if (DescUtf8 != NULL) {
      FreePool (DescUtf8);
    }
  } else if (DataSize == 1) {
    AgentStrBufAppendFmt (ResultJson, ",\"uint8\":%u", Data[0]);
  } else if (DataSize == 2) {
    AgentStrBufAppendFmt (ResultJson, ",\"uint16\":%u", *(UINT16 *)Data);
  } else {
    UINT64   Offset     = 0;
    UINT64   ReqLen     = 64;
    UINTN    PreviewLen;
    BOOLEAN  Truncated;

    AgentToolGetUint64 (Args, "offset", &Offset);
    AgentToolGetUint64 (Args, "length", &ReqLen);
    if ((ReqLen == 0) || (ReqLen > 512)) {
      ReqLen = 64;
    }

    if (Offset >= DataSize) {
      Offset = 0;
    }

    PreviewLen = (UINTN)ReqLen;
    if (Offset + PreviewLen > DataSize) {
      PreviewLen = DataSize - (UINTN)Offset;
    }

    Truncated = (Offset + PreviewLen < DataSize);
    AgentStrBufAppendFmt (ResultJson, ",\"offset\":%lu,\"truncated\":%a,\"hex_preview\":\"", Offset, Truncated ? "true" : "false");
    for (Idx = 0; Idx < PreviewLen; Idx++) {
      AgentStrBufAppendFmt (ResultJson, "%02X", Data[(UINTN)Offset + Idx]);
    }

    AgentStrBufAppendChar (ResultJson, '"');
  }

  AgentStrBufAppendChar (ResultJson, '}');
  FreePool (Data);
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
ParseHex4Strict (
  IN  CONST CHAR8  *Str,
  OUT UINT16       *OutVal
  )
{
  UINTN   Idx;
  UINT16  Acc;
  CHAR8   C;

  if ((Str == NULL) || (AsciiStrLen (Str) != 4)) {
    return FALSE;
  }

  Acc = 0;
  for (Idx = 0; Idx < 4; Idx++) {
    C    = Str[Idx];
    Acc <<= 4;
    if ((C >= '0') && (C <= '9')) {
      Acc |= (UINT16)(C - '0');
    } else if ((C >= 'a') && (C <= 'f')) {
      Acc |= (UINT16)(C - 'a' + 10);
    } else if ((C >= 'A') && (C <= 'F')) {
      Acc |= (UINT16)(C - 'A' + 10);
    } else {
      return FALSE;
    }
  }

  *OutVal = Acc;
  return TRUE;
}

EFI_STATUS
EFIAPI
ToolExecSetBootNext (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8  *BootNumStr;
  UINT16       BootNum;
  CHAR16       BootVarName[16];
  UINTN        CheckSize;
  EFI_STATUS   Status;

  BootNumStr = JsonGetString (JsonGetObjectField (Args, "boot_num"));
  if (IsProtectedSecurityVar (BootNumStr) || !ParseHex4Strict (BootNumStr, &BootNum)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"boot_num must be 4 hex digits like '0001'\"}");
  }

  UnicodeSPrint (BootVarName, sizeof (BootVarName), L"Boot%04X", BootNum);
  CheckSize = 0;
  Status    = gRT->GetVariable (BootVarName, &gEfiGlobalVariableGuid, NULL, &CheckSize, NULL);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Boot%04X does not exist\"}", BootNum);
  }

  {
    UINT16   OldNext = 0;
    UINTN    OldSize = sizeof (OldNext);
    UINT32   OldAttr = 0;
    BOOLEAN  Existed = !EFI_ERROR (gRT->GetVariable (L"BootNext", &gEfiGlobalVariableGuid, &OldAttr, &OldSize, &OldNext));

    Status = gRT->SetVariable (
                    L"BootNext",
                    &gEfiGlobalVariableGuid,
                    EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                    sizeof (BootNum),
                    &BootNum
                    );
    AgentAuditRecordNvramWrite (
      "set_boot_next",
      L"BootNext",
      &gEfiGlobalVariableGuid,
      Existed,
      OldAttr,
      Existed ? (CONST UINT8 *)&OldNext : NULL,
      Existed ? OldSize : 0,
      sizeof (BootNum),
      !EFI_ERROR (Status)
      );
  }
  if (EFI_ERROR (Status)) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"SetVariable(BootNext) failed: %r\"}", Status);
  }

  return AgentStrBufAppendFmt (ResultJson, "{\"status\":\"ok\",\"boot_next\":\"Boot%04X\"}", BootNum);
}

STATIC
VOID
BackupNvramToEsp (
  IN CONST CHAR8  *NameUtf8,
  IN CONST UINT8  *Data,
  IN UINTN        Size
  )
{
  CHAR8   SafeName[64];
  UINTN   Idx = 0;
  CHAR16  BackupPath[128];

  if ((NameUtf8 == NULL) || (Data == NULL) || (Size == 0)) {
    return;
  }

  while ((NameUtf8[Idx] != '\0') && (Idx + 1 < sizeof (SafeName))) {
    CHAR8  C = NameUtf8[Idx];
    if (((C >= 'a') && (C <= 'z')) || ((C >= 'A') && (C <= 'Z')) || ((C >= '0') && (C <= '9')) || (C == '_') || (C == '-')) {
      SafeName[Idx] = C;
    } else {
      SafeName[Idx] = '_';
    }

    Idx++;
  }

  SafeName[Idx] = '\0';
  UnicodeSPrint (BackupPath, sizeof (BackupPath), L"\\EFI\\AiAgent\\backups\\nvram_%a.bin", SafeName);
  (VOID)AgentWriteFileToEsp (BackupPath, Data, Size);
}

EFI_STATUS
EFIAPI
ToolExecNvramSet (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8  *NameUtf8;
  CONST CHAR8  *HexData;
  CONST CHAR8  *NsUtf8;
  CONST CHAR8  *GuidArg;
  BOOLEAN      IsVolatile;
  BOOLEAN      DoBackup = TRUE;
  BOOLEAN      HasOffset;
  UINT64       Offset   = 0;
  EFI_GUID     ExplicitGuid;
  EFI_GUID     MatchedGuid;
  EFI_GUID     *TargetGuid;
  CHAR16       *NameUcs2;
  UINT8        *Bytes      = NULL;
  UINTN        ByteLen     = 0;
  UINT8        *OldData    = NULL;
  UINTN        OldSize     = 0;
  UINT32       OldAttr     = 0;
  BOOLEAN      Existed     = FALSE;
  UINT8        *WriteBuf   = NULL;
  UINTN        WriteLen    = 0;
  UINT32       Attr;
  CHAR8        GuidOut[40];
  EFI_STATUS   Status;

  NameUtf8 = JsonGetString (JsonGetObjectField (Args, "name"));
  HexData  = JsonGetString (JsonGetObjectField (Args, "hex_data"));
  if ((NameUtf8 == NULL) || (*NameUtf8 == '\0') || (HexData == NULL)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing name or hex_data\"}");
  }

  if (IsProtectedSecurityVar (NameUtf8)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Modification of protected security variables is blocked\"}");
  }

  IsVolatile = TRUE;
  JsonGetBool (JsonGetObjectField (Args, "volatile"), &IsVolatile);
  JsonGetBool (JsonGetObjectField (Args, "backup"), &DoBackup);
  HasOffset = AgentToolGetUint64 (Args, "offset", &Offset);

  NsUtf8  = JsonGetString (JsonGetObjectField (Args, "namespace"));
  GuidArg = JsonGetString (JsonGetObjectField (Args, "guid"));

  NameUcs2 = NULL;
  Status   = AgentUtf8ToUcs2 (NameUtf8, &NameUcs2);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((GuidArg != NULL) && (*GuidArg != '\0')) {
    if (!ParseGuidAscii (GuidArg, &ExplicitGuid)) {
      FreePool (NameUcs2);
      return AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid guid format\"}");
    }

    TargetGuid = &ExplicitGuid;
  } else if ((NsUtf8 != NULL) && (*NsUtf8 != '\0')) {
    TargetGuid = (AgentAsciiStriCmp (NsUtf8, "global") == 0)
                 ? &gEfiGlobalVariableGuid
                 : &gUefiAiAgentPkgTokenSpaceGuid;
  } else {
    if (FindVariableGuidByName (NameUcs2, &MatchedGuid)) {
      TargetGuid = &MatchedGuid;
    } else {
      TargetGuid = &gUefiAiAgentPkgTokenSpaceGuid;
    }
  }

  Status = AgentHexStringToBytes (HexData, &Bytes, &ByteLen);
  if (EFI_ERROR (Status) || (ByteLen > 4096)) {
    if (Bytes != NULL) {
      FreePool (Bytes);
    }

    FreePool (NameUcs2);
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid hex_data (or > 4096 bytes)\"}");
  }

  // Read existing variable for backup, audit snapshot, and optional offset patching.
  if (gRT->GetVariable (NameUcs2, TargetGuid, &OldAttr, &OldSize, NULL) == EFI_BUFFER_TOO_SMALL) {
    if (OldSize <= (16U * 1024U)) {
      OldData = AllocateZeroPool (OldSize);
      if (OldData != NULL) {
        if (!EFI_ERROR (gRT->GetVariable (NameUcs2, TargetGuid, &OldAttr, &OldSize, OldData))) {
          Existed = TRUE;
        }
      }
    }
  }

  if (HasOffset) {
    if (!Existed || (OldData == NULL)) {
      if (OldData != NULL) FreePool (OldData);
      if (Bytes != NULL) FreePool (Bytes);
      FreePool (NameUcs2);
      return AgentStrBufAppend (ResultJson, "{\"error\":\"offset patch requires an existing variable (<=16KB)\"}");
    }

    if ((Offset > OldSize) || (ByteLen > OldSize - (UINTN)Offset) || (ByteLen == 0)) {
      FreePool (OldData);
      if (Bytes != NULL) FreePool (Bytes);
      FreePool (NameUcs2);
      return AgentStrBufAppend (ResultJson, "{\"error\":\"offset + hex_data length exceeds existing variable size\"}");
    }

    WriteBuf = AllocateZeroPool (OldSize);
    if (WriteBuf == NULL) {
      FreePool (OldData);
      if (Bytes != NULL) FreePool (Bytes);
      FreePool (NameUcs2);
      return EFI_OUT_OF_RESOURCES;
    }

    CopyMem (WriteBuf, OldData, OldSize);
    CopyMem (WriteBuf + (UINTN)Offset, Bytes, ByteLen);
    WriteLen = OldSize;
    Attr     = OldAttr;
  } else {
    WriteBuf = Bytes;
    WriteLen = ByteLen;
    if (Existed && (WriteLen > 0) && (OldAttr != 0)) {
      Attr = OldAttr;
    } else {
      Attr = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
      if (!IsVolatile) {
        Attr |= EFI_VARIABLE_NON_VOLATILE;
      }
    }
  }

  if (Existed && DoBackup && (OldData != NULL) && (OldSize > 0)) {
    BackupNvramToEsp (NameUtf8, OldData, OldSize);
  }

  Status = gRT->SetVariable (NameUcs2, TargetGuid, (WriteLen == 0) ? 0 : Attr, WriteLen, (WriteLen == 0) ? NULL : WriteBuf);
  AgentAuditRecordNvramWrite (
    "nvram_set",
    NameUcs2,
    TargetGuid,
    Existed,
    OldAttr,
    OldData,
    Existed ? OldSize : 0,
    WriteLen,
    !EFI_ERROR (Status)
    );

  if (HasOffset && (WriteBuf != NULL)) {
    FreePool (WriteBuf);
  }

  if (OldData != NULL) {
    FreePool (OldData);
  }

  FreePool (NameUcs2);
  if (Bytes != NULL) {
    FreePool (Bytes);
  }

  if (EFI_ERROR (Status)) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"SetVariable failed: %r\"}", Status);
  }

  FormatGuidAscii (TargetGuid, GuidOut, sizeof (GuidOut));
  return AgentStrBufAppendFmt (
           ResultJson,
           "{\"status\":\"ok\",\"name\":\"%a\",\"guid\":\"%a\",\"bytes_written\":%u,\"patched_offset\":%a,\"backed_up\":%a,\"volatile\":%a}",
           NameUtf8,
           GuidOut,
           (UINT32)WriteLen,
           HasOffset ? "true" : "false",
           (Existed && DoBackup) ? "true" : "false",
           ((Attr & EFI_VARIABLE_NON_VOLATILE) == 0) ? "true" : "false"
           );
}

STATIC
VOID
AppendBootEntryJson (
  IN     UINT16                             BootNum,
  IN     BOOLEAN                            InOrder,
  IN     EFI_DEVICE_PATH_TO_TEXT_PROTOCOL   *DpToText OPTIONAL,
  IN OUT AGENT_STRBUF                       *Out
  )
{
  CHAR16      VarName[16];
  UINTN       Size = 0;
  UINT8       *Data;
  EFI_STATUS  Status;
  UINT32      LoadAttr;
  UINT16      FpLen;
  CHAR16      *Desc;
  CHAR8       *DescUtf8 = NULL;
  CHAR8       *DpUtf8   = NULL;
  UINTN       DescBytes;
  UINTN       DpOff;

  UnicodeSPrint (VarName, sizeof (VarName), L"Boot%04X", BootNum);
  Status = gRT->GetVariable (VarName, &gEfiGlobalVariableGuid, NULL, &Size, NULL);
  if ((Status != EFI_BUFFER_TOO_SMALL) || (Size < 8) || (Size > 8192)) {
    return;
  }

  Data = AllocateZeroPool (Size + 2);
  if (Data == NULL) {
    return;
  }

  if (EFI_ERROR (gRT->GetVariable (VarName, &gEfiGlobalVariableGuid, NULL, &Size, Data))) {
    FreePool (Data);
    return;
  }

  LoadAttr  = *(UINT32 *)Data;
  FpLen     = *(UINT16 *)(Data + 4);
  Desc      = (CHAR16 *)(Data + 6);
  DescBytes = StrSize (Desc);
  if (6 + DescBytes <= Size) {
    AgentUcs2ToUtf8 (Desc, &DescUtf8);
    DpOff = 6 + DescBytes;
    if ((DpToText != NULL) && (FpLen > 0) && (DpOff + FpLen <= Size)) {
      CHAR16  *DpText = DpToText->ConvertDevicePathToText ((EFI_DEVICE_PATH_PROTOCOL *)(Data + DpOff), TRUE, TRUE);
      if (DpText != NULL) {
        AgentUcs2ToUtf8 (DpText, &DpUtf8);
        FreePool (DpText);
      }
    }
  }

  AgentStrBufAppendFmt (
    Out,
    "{\"id\":\"%04X\",\"active\":%a,\"in_order\":%a,\"description\":",
    (UINT32)BootNum,
    ((LoadAttr & 0x1U) != 0) ? "true" : "false",
    InOrder ? "true" : "false"
    );
  JsonEscapeAppend (Out, (DescUtf8 != NULL) ? DescUtf8 : "");
  AgentStrBufAppend (Out, ",\"device_path\":");
  JsonEscapeAppend (Out, (DpUtf8 != NULL) ? DpUtf8 : "");
  AgentStrBufAppendChar (Out, '}');

  if (DescUtf8 != NULL) FreePool (DescUtf8);
  if (DpUtf8 != NULL) FreePool (DpUtf8);
  FreePool (Data);
}

EFI_STATUS
EFIAPI
ToolExecBootList (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT16                            BootCur  = 0;
  UINT16                            BootNext = 0;
  UINTN                             Size;
  BOOLEAN                           HasCur   = FALSE;
  BOOLEAN                           HasNext  = FALSE;
  UINT16                            *Order   = NULL;
  UINTN                             OrderCnt = 0;
  UINTN                             Idx;
  BOOLEAN                           First    = TRUE;
  EFI_DEVICE_PATH_TO_TEXT_PROTOCOL  *DpToText = NULL;
  CHAR16                            VarName[64];
  EFI_GUID                          VendorGuid;
  UINT16                            Seen[32];
  UINTN                             SeenCnt = 0;

  (VOID)Args;
  (VOID)gBS->LocateProtocol (&gEfiDevicePathToTextProtocolGuid, NULL, (VOID **)&DpToText);

  Size   = sizeof (BootCur);
  HasCur = !EFI_ERROR (gRT->GetVariable (L"BootCurrent", &gEfiGlobalVariableGuid, NULL, &Size, &BootCur));
  Size    = sizeof (BootNext);
  HasNext = !EFI_ERROR (gRT->GetVariable (L"BootNext", &gEfiGlobalVariableGuid, NULL, &Size, &BootNext));

  Size = 0;
  if (gRT->GetVariable (L"BootOrder", &gEfiGlobalVariableGuid, NULL, &Size, NULL) == EFI_BUFFER_TOO_SMALL) {
    Order = AllocateZeroPool (Size);
    if ((Order != NULL) && !EFI_ERROR (gRT->GetVariable (L"BootOrder", &gEfiGlobalVariableGuid, NULL, &Size, Order))) {
      OrderCnt = Size / sizeof (UINT16);
    } else if (Order != NULL) {
      FreePool (Order);
      Order = NULL;
    }
  }

  AgentStrBufAppend (ResultJson, "{");
  if (HasCur) {
    AgentStrBufAppendFmt (ResultJson, "\"boot_current\":\"%04X\",", (UINT32)BootCur);
  }

  if (HasNext) {
    AgentStrBufAppendFmt (ResultJson, "\"boot_next\":\"%04X\",", (UINT32)BootNext);
  }

  AgentStrBufAppend (ResultJson, "\"boot_order\":[");
  for (Idx = 0; Idx < OrderCnt; Idx++) {
    if (Idx > 0) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    AgentStrBufAppendFmt (ResultJson, "\"%04X\"", (UINT32)Order[Idx]);
  }

  AgentStrBufAppend (ResultJson, "],\"entries\":[");
  for (Idx = 0; (Idx < OrderCnt) && (SeenCnt < 32); Idx++) {
    if (!First) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    First = FALSE;
    AppendBootEntryJson (Order[Idx], TRUE, DpToText, ResultJson);
    Seen[SeenCnt++] = Order[Idx];
  }

  ZeroMem (VarName, sizeof (VarName));
  ZeroMem (&VendorGuid, sizeof (VendorGuid));
  while (SeenCnt < 32) {
    UINTN  NameBytes = sizeof (VarName);
    if (EFI_ERROR (gRT->GetNextVariableName (&NameBytes, VarName, &VendorGuid))) {
      break;
    }

    if (CompareGuid (&VendorGuid, &gEfiGlobalVariableGuid) &&
        (StrLen (VarName) == 8) &&
        (StrnCmp (VarName, L"Boot", 4) == 0))
    {
      CHAR8   Hex4[5];
      UINT16  Num = 0;
      UINTN   K;
      BOOLEAN Dup = FALSE;

      for (K = 0; K < 4; K++) {
        Hex4[K] = (CHAR8)VarName[4 + K];
      }

      Hex4[4] = '\0';
      if (ParseHex4Strict (Hex4, &Num)) {
        for (K = 0; K < SeenCnt; K++) {
          if (Seen[K] == Num) {
            Dup = TRUE;
            break;
          }
        }

        if (!Dup) {
          if (!First) {
            AgentStrBufAppendChar (ResultJson, ',');
          }

          First = FALSE;
          AppendBootEntryJson (Num, FALSE, DpToText, ResultJson);
          Seen[SeenCnt++] = Num;
        }
      }
    }
  }

  if (Order != NULL) {
    FreePool (Order);
  }

  AgentStrBufAppend (ResultJson, "]}");
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecBootSet (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8  *Action = JsonGetString (JsonGetObjectField (Args, "action"));
  EFI_STATUS   Status;

  if ((Action == NULL) || (*Action == '\0')) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing action ('set_order', 'set_active', or 'set_next')\"}");
  }

  if (AgentAsciiStriCmp (Action, "set_next") == 0) {
    return ToolExecSetBootNext (Args, ResultJson);
  }

  if (AgentAsciiStriCmp (Action, "set_active") == 0) {
    CONST CHAR8  *NumStr = JsonGetString (JsonGetObjectField (Args, "boot_num"));
    BOOLEAN      Active  = TRUE;
    UINT16       BootNum = 0;
    CHAR16       VarName[16];
    UINTN        Size    = 0;
    UINT32       Attr    = 0;
    UINT8        *OldBuf = NULL;
    UINT8        *NewBuf = NULL;

    if (!ParseHex4Strict (NumStr, &BootNum)) {
      return AgentStrBufAppend (ResultJson, "{\"error\":\"boot_num must be 4 hex digits e.g. '0001'\"}");
    }

    JsonGetBool (JsonGetObjectField (Args, "active"), &Active);
    UnicodeSPrint (VarName, sizeof (VarName), L"Boot%04X", BootNum);
    if ((gRT->GetVariable (VarName, &gEfiGlobalVariableGuid, &Attr, &Size, NULL) != EFI_BUFFER_TOO_SMALL) || (Size < 6)) {
      return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Boot%04X not found\"}", BootNum);
    }

    OldBuf = AllocateZeroPool (Size);
    NewBuf = AllocateZeroPool (Size);
    if ((OldBuf == NULL) || (NewBuf == NULL)) {
      if (OldBuf != NULL) FreePool (OldBuf);
      if (NewBuf != NULL) FreePool (NewBuf);
      return EFI_OUT_OF_RESOURCES;
    }

    Status = gRT->GetVariable (VarName, &gEfiGlobalVariableGuid, &Attr, &Size, OldBuf);
    if (EFI_ERROR (Status)) {
      FreePool (OldBuf);
      FreePool (NewBuf);
      return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"GetVariable failed: %r\"}", Status);
    }

    CopyMem (NewBuf, OldBuf, Size);
    if (Active) {
      *(UINT32 *)NewBuf |= 0x1U;
    } else {
      *(UINT32 *)NewBuf &= ~0x1U;
    }

    Status = gRT->SetVariable (VarName, &gEfiGlobalVariableGuid, Attr, Size, NewBuf);
    AgentAuditRecordNvramWrite ("boot_set", VarName, &gEfiGlobalVariableGuid, TRUE, Attr, OldBuf, Size, Size, !EFI_ERROR (Status));
    FreePool (OldBuf);
    FreePool (NewBuf);
    if (EFI_ERROR (Status)) {
      return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"SetVariable failed: %r\"}", Status);
    }

    return AgentStrBufAppendFmt (ResultJson, "{\"status\":\"ok\",\"boot_num\":\"%04X\",\"active\":%a}", BootNum, Active ? "true" : "false");
  }

  if (AgentAsciiStriCmp (Action, "set_order") == 0) {
    CONST CHAR8  *OrderStr = JsonGetString (JsonGetObjectField (Args, "order"));
    CHAR8        *Copy;
    CHAR8        *P;
    UINT16       NewOrder[32];
    UINTN        Count = 0;
    UINTN        OldSize = 0;
    UINT32       OldAttr = 0;
    UINT8        *OldBuf = NULL;
    BOOLEAN      Existed = FALSE;

    if ((OrderStr == NULL) || (*OrderStr == '\0')) {
      return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing comma-separated 'order' e.g. '0001,0002'\"}");
    }

    Copy = AgentAsciiStrDup (OrderStr);
    if (Copy == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    P = Copy;
    while ((P != NULL) && (*P != '\0') && (Count < 32)) {
      CHAR8   *Comma = P;
      CHAR8   *Item;
      UINT16  Num = 0;
      CHAR16  CheckName[16];
      UINTN   CheckSz = 0;

      while ((*Comma != '\0') && (*Comma != ',') && (*Comma != ' ')) {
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
        if (!ParseHex4Strict (Item, &Num)) {
          FreePool (Copy);
          return AgentStrBufAppend (ResultJson, "{\"error\":\"Each entry in 'order' must be 4 hex digits\"}");
        }

        UnicodeSPrint (CheckName, sizeof (CheckName), L"Boot%04X", Num);
        if (gRT->GetVariable (CheckName, &gEfiGlobalVariableGuid, NULL, &CheckSz, NULL) != EFI_BUFFER_TOO_SMALL) {
          FreePool (Copy);
          return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Boot%04X does not exist\"}", Num);
        }

        NewOrder[Count++] = Num;
      }

      P = Comma;
    }

    FreePool (Copy);
    if (Count == 0) {
      return AgentStrBufAppend (ResultJson, "{\"error\":\"Empty boot order\"}");
    }

    if (gRT->GetVariable (L"BootOrder", &gEfiGlobalVariableGuid, &OldAttr, &OldSize, NULL) == EFI_BUFFER_TOO_SMALL) {
      OldBuf = AllocateZeroPool (OldSize);
      if ((OldBuf != NULL) && !EFI_ERROR (gRT->GetVariable (L"BootOrder", &gEfiGlobalVariableGuid, &OldAttr, &OldSize, OldBuf))) {
        Existed = TRUE;
      }
    }

    Status = gRT->SetVariable (
                    L"BootOrder",
                    &gEfiGlobalVariableGuid,
                    EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                    Count * sizeof (UINT16),
                    NewOrder
                    );
    AgentAuditRecordNvramWrite (
      "boot_set",
      L"BootOrder",
      &gEfiGlobalVariableGuid,
      Existed,
      OldAttr,
      OldBuf,
      Existed ? OldSize : 0,
      Count * sizeof (UINT16),
      !EFI_ERROR (Status)
      );
    if (OldBuf != NULL) FreePool (OldBuf);
    if (EFI_ERROR (Status)) {
      return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"SetVariable(BootOrder) failed: %r\"}", Status);
    }

    return AgentStrBufAppendFmt (ResultJson, "{\"status\":\"ok\",\"count\":%u}", (UINT32)Count);
  }

  return AgentStrBufAppend (ResultJson, "{\"error\":\"Unknown action (use set_order, set_active, set_next)\"}");
}
