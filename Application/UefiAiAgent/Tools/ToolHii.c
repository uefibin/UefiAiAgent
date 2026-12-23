/** @file
  HII Database / IFR Form parser and ConfigRouting read/write tools.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include "AgentPolicy.h"
#include <Protocol/HiiDatabase.h>
#include <Protocol/HiiConfigRouting.h>
#include <Protocol/HiiString.h>
#include <Protocol/DevicePath.h>
#include <Library/DevicePathLib.h>
#include <Uefi/UefiInternalFormRepresentation.h>

#define HII_MAX_VARSTORES  64U

typedef struct {
  UINT16    VarStoreId;
  EFI_GUID  Guid;
  UINT16    Size;
  CHAR8     Name[64];
} HII_VARSTORE_INFO;

STATIC
BOOLEAN
IsProtectedHiiVar (
  IN CONST CHAR8  *Name
  )
{
  if (Name == NULL) {
    return TRUE;
  }

  return (AgentAsciiStriCmp (Name, "PK") == 0) ||
         (AgentAsciiStriCmp (Name, "KEK") == 0) ||
         (AgentAsciiStriCmp (Name, "db") == 0) ||
         (AgentAsciiStriCmp (Name, "dbx") == 0) ||
         (AgentAsciiStriCmp (Name, "SecureBoot") == 0) ||
         (AgentAsciiStriCmp (Name, "SetupMode") == 0) ||
         (AgentAsciiStriCmp (Name, "AuditMode") == 0) ||
         (AgentAsciiStriCmp (Name, "DeployedMode") == 0) ||
         (AgentAsciiStriCmp (Name, "VendorKeys") == 0);
}

STATIC
VOID
FormatGuidHiiAscii (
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
ParseHexNibbleHii (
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
ParseHexUint32Hii (
  IN  CONST CHAR8  *Str,
  IN  UINTN        Digits,
  OUT UINT32       *OutVal
  )
{
  UINTN   Idx;
  UINT32  Acc = 0;
  UINT8   Nib;

  for (Idx = 0; Idx < Digits; Idx++) {
    if (!ParseHexNibbleHii (Str[Idx], &Nib)) {
      return FALSE;
    }

    Acc = (Acc << 4) | (UINT32)Nib;
  }

  *OutVal = Acc;
  return TRUE;
}

STATIC
BOOLEAN
ParseGuidHiiAscii (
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

  if (!ParseHexUint32Hii (Str, 8, &V1) ||
      !ParseHexUint32Hii (Str + 9, 4, &V2) ||
      !ParseHexUint32Hii (Str + 14, 4, &V3))
  {
    return FALSE;
  }

  Tmp.Data1 = V1;
  Tmp.Data2 = (UINT16)V2;
  Tmp.Data3 = (UINT16)V3;

  for (Idx = 0; Idx < 2; Idx++) {
    UINT32  B = 0;
    if (!ParseHexUint32Hii (Str + 19 + Idx * 2, 2, &B)) {
      return FALSE;
    }

    Tmp.Data4[Idx] = (UINT8)B;
  }

  for (Idx = 0; Idx < 6; Idx++) {
    UINT32  B = 0;
    if (!ParseHexUint32Hii (Str + 24 + Idx * 2, 2, &B)) {
      return FALSE;
    }

    Tmp.Data4[2 + Idx] = (UINT8)B;
  }

  CopyMem (OutGuid, &Tmp, sizeof (EFI_GUID));
  return TRUE;
}

STATIC
BOOLEAN
GetHiiStringUtf8 (
  IN  EFI_HII_STRING_PROTOCOL  *HiiString,
  IN  EFI_HII_HANDLE           PkgHandle,
  IN  EFI_STRING_ID            StringId,
  OUT CHAR8                    *OutBuf,
  IN  UINTN                    OutSize
  )
{
  STATIC CONST CHAR8 *CONST  LangCandidates[] = { "en-US", "eng", "en" };
  CHAR16                     TmpUcs2[160];
  UINTN                      StrSize;
  EFI_STATUS                 Status;
  UINTN                      Idx;
  CHAR8                      *Utf8 = NULL;
  UINTN                      Len;

  if ((OutBuf == NULL) || (OutSize == 0)) {
    return FALSE;
  }

  OutBuf[0] = '\0';
  if ((HiiString == NULL) || (PkgHandle == NULL) || (StringId == 0)) {
    return FALSE;
  }

  Status = EFI_NOT_FOUND;
  for (Idx = 0; Idx < (sizeof (LangCandidates) / sizeof (LangCandidates[0])); Idx++) {
    StrSize = sizeof (TmpUcs2);
    Status  = HiiString->GetString (HiiString, LangCandidates[Idx], PkgHandle, StringId, TmpUcs2, &StrSize, NULL);
    if (!EFI_ERROR (Status)) {
      break;
    }
  }

  if (EFI_ERROR (Status)) {
    CHAR8  Langs[128];
    UINTN  LangsSize = sizeof (Langs);
    if (!EFI_ERROR (HiiString->GetLanguages (HiiString, PkgHandle, Langs, &LangsSize)) && (Langs[0] != '\0')) {
      CHAR8  *Semi = Langs;
      while ((*Semi != '\0') && (*Semi != ';')) {
        Semi++;
      }

      *Semi   = '\0';
      StrSize = sizeof (TmpUcs2);
      Status  = HiiString->GetString (HiiString, Langs, PkgHandle, StringId, TmpUcs2, &StrSize, NULL);
    }
  }

  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  if (EFI_ERROR (AgentUcs2ToUtf8 (TmpUcs2, &Utf8)) || (Utf8 == NULL)) {
    return FALSE;
  }

  {
    CHAR8  *Trimmed = AgentTrimAscii (Utf8);
    Len = AsciiStrLen (Trimmed);
    if (Len >= OutSize) {
      Len = OutSize - 1;
    }

    if (Len > 0) {
      CopyMem (OutBuf, Trimmed, Len);
    }

    OutBuf[Len] = '\0';
  }

  FreePool (Utf8);
  return (OutBuf[0] != '\0');
}

STATIC
VOID
AppendHexBytesUcs2 (
  IN OUT CHAR16       *OutBuf,
  IN     UINTN        OutMaxChars,
  IN     CONST UINT8  *Bytes,
  IN     UINTN        ByteLen
  )
{
  STATIC CONST CHAR16  Hex[] = L"0123456789abcdef";
  UINTN                CurLen = StrLen (OutBuf);
  UINTN                Idx;

  for (Idx = 0; (Idx < ByteLen) && (CurLen + 2 < OutMaxChars); Idx++) {
    OutBuf[CurLen++] = Hex[(Bytes[Idx] >> 4) & 0x0F];
    OutBuf[CurLen++] = Hex[Bytes[Idx] & 0x0F];
  }

  OutBuf[CurLen] = L'\0';
}

STATIC
VOID
FormatConfigHdrUcs2 (
  IN  CONST EFI_GUID                *Guid,
  IN  CONST CHAR16                  *NameUcs2,
  IN  CONST EFI_DEVICE_PATH_PROTOCOL *DevPath OPTIONAL,
  OUT CHAR16                        *OutBuf,
  IN  UINTN                         OutBytes
  )
{
  UINTN  MaxChars = OutBytes / sizeof (CHAR16);
  UINTN  NameLen;
  UINTN  Idx;
  UINTN  CurLen;
  STATIC CONST CHAR16  Hex[] = L"0123456789abcdef";

  OutBuf[0] = L'\0';
  StrnCpyS (OutBuf, MaxChars, L"GUID=", 5);
  AppendHexBytesUcs2 (OutBuf, MaxChars, (CONST UINT8 *)Guid, sizeof (EFI_GUID));

  CurLen = StrLen (OutBuf);
  if (CurLen + 6 < MaxChars) {
    StrCatS (OutBuf, MaxChars, L"&NAME=");
    CurLen = StrLen (OutBuf);
  }

  NameLen = StrLen (NameUcs2);
  for (Idx = 0; (Idx < NameLen) && (CurLen + 4 < MaxChars); Idx++) {
    UINT16  Ch = (UINT16)NameUcs2[Idx];
    OutBuf[CurLen++] = Hex[(Ch >> 12) & 0x0F];
    OutBuf[CurLen++] = Hex[(Ch >> 8) & 0x0F];
    OutBuf[CurLen++] = Hex[(Ch >> 4) & 0x0F];
    OutBuf[CurLen++] = Hex[Ch & 0x0F];
  }

  OutBuf[CurLen] = L'\0';

  if (DevPath != NULL) {
    UINTN  DpSize = GetDevicePathSize (DevPath);
    if ((DpSize > 0) && (DpSize <= 512)) {
      if (StrLen (OutBuf) + 6 < MaxChars) {
        StrCatS (OutBuf, MaxChars, L"&PATH=");
        AppendHexBytesUcs2 (OutBuf, MaxChars, (CONST UINT8 *)DevPath, DpSize);
      }
    }
  }
}

STATIC
EFI_DEVICE_PATH_PROTOCOL *
FindHiiDevicePathForGuid (
  IN EFI_HII_DATABASE_PROTOCOL  *HiiDb,
  IN CONST EFI_GUID             *TargetGuid
  )
{
  EFI_STATUS       Status;
  UINTN            BufSize = 0;
  EFI_HII_HANDLE   *Handles = NULL;
  UINTN            HandleCount;
  UINTN            Idx;
  EFI_DEVICE_PATH_PROTOCOL  *FoundDp = NULL;

  Status = HiiDb->ListPackageLists (HiiDb, EFI_HII_PACKAGE_FORMS, NULL, &BufSize, NULL);
  if ((Status != EFI_BUFFER_TOO_SMALL) || (BufSize == 0)) {
    return NULL;
  }

  Handles = AllocateZeroPool (BufSize);
  if (Handles == NULL) {
    return NULL;
  }

  if (EFI_ERROR (HiiDb->ListPackageLists (HiiDb, EFI_HII_PACKAGE_FORMS, NULL, &BufSize, Handles))) {
    FreePool (Handles);
    return NULL;
  }

  HandleCount = BufSize / sizeof (EFI_HII_HANDLE);
  for (Idx = 0; (Idx < HandleCount) && (FoundDp == NULL); Idx++) {
    UINTN                        ExportSize = 0;
    EFI_HII_PACKAGE_LIST_HEADER  *PkgList   = NULL;
    UINT8                        *Ptr;
    UINT8                        *ListEnd;

    Status = HiiDb->ExportPackageLists (HiiDb, Handles[Idx], &ExportSize, NULL);
    if ((Status != EFI_BUFFER_TOO_SMALL) || (ExportSize == 0) || (ExportSize > (2U * 1024U * 1024U))) {
      continue;
    }

    PkgList = AllocateZeroPool (ExportSize);
    if (PkgList == NULL) {
      continue;
    }

    if (!EFI_ERROR (HiiDb->ExportPackageLists (HiiDb, Handles[Idx], &ExportSize, PkgList))) {
      Ptr     = (UINT8 *)(PkgList + 1);
      ListEnd = (UINT8 *)PkgList + PkgList->PackageLength;
      if (ListEnd > (UINT8 *)PkgList + ExportSize) {
        ListEnd = (UINT8 *)PkgList + ExportSize;
      }

      while (Ptr + sizeof (EFI_HII_PACKAGE_HEADER) <= ListEnd) {
        EFI_HII_PACKAGE_HEADER  *PkgHdr = (EFI_HII_PACKAGE_HEADER *)Ptr;
        UINT8                   *PkgEnd = Ptr + PkgHdr->Length;
        if ((PkgHdr->Length < sizeof (EFI_HII_PACKAGE_HEADER)) || (PkgEnd > ListEnd)) {
          break;
        }

        if (PkgHdr->Type == EFI_HII_PACKAGE_FORMS) {
          UINT8  *OpPtr = Ptr + sizeof (EFI_HII_PACKAGE_HEADER);
          while (OpPtr + sizeof (EFI_IFR_OP_HEADER) <= PkgEnd) {
            EFI_IFR_OP_HEADER  *OpHdr = (EFI_IFR_OP_HEADER *)OpPtr;
            if ((OpHdr->Length < sizeof (EFI_IFR_OP_HEADER)) || (OpPtr + OpHdr->Length > PkgEnd)) {
              break;
            }

            if ((OpHdr->OpCode == EFI_IFR_VARSTORE_OP) && (OpHdr->Length >= sizeof (EFI_IFR_VARSTORE))) {
              EFI_IFR_VARSTORE  *Vs = (EFI_IFR_VARSTORE *)OpPtr;
              if (CompareGuid (&Vs->Guid, TargetGuid)) {
                EFI_HANDLE  DriverHandle = NULL;
                if (!EFI_ERROR (HiiDb->GetPackageListHandle (HiiDb, Handles[Idx], &DriverHandle)) && (DriverHandle != NULL)) {
                  gBS->HandleProtocol (DriverHandle, &gEfiDevicePathProtocolGuid, (VOID **)&FoundDp);
                }

                break;
              }
            } else if ((OpHdr->OpCode == EFI_IFR_VARSTORE_EFI_OP) && (OpHdr->Length >= sizeof (EFI_IFR_VARSTORE_EFI))) {
              EFI_IFR_VARSTORE_EFI  *VsE = (EFI_IFR_VARSTORE_EFI *)OpPtr;
              if (CompareGuid (&VsE->Guid, TargetGuid)) {
                EFI_HANDLE  DriverHandle = NULL;
                if (!EFI_ERROR (HiiDb->GetPackageListHandle (HiiDb, Handles[Idx], &DriverHandle)) && (DriverHandle != NULL)) {
                  gBS->HandleProtocol (DriverHandle, &gEfiDevicePathProtocolGuid, (VOID **)&FoundDp);
                }

                break;
              }
            } else if ((OpHdr->OpCode == EFI_IFR_FORM_SET_OP) && (OpHdr->Length >= sizeof (EFI_IFR_FORM_SET))) {
              EFI_IFR_FORM_SET  *Fs = (EFI_IFR_FORM_SET *)OpPtr;
              if (CompareGuid (&Fs->Guid, TargetGuid)) {
                EFI_HANDLE  DriverHandle = NULL;
                if (!EFI_ERROR (HiiDb->GetPackageListHandle (HiiDb, Handles[Idx], &DriverHandle)) && (DriverHandle != NULL)) {
                  gBS->HandleProtocol (DriverHandle, &gEfiDevicePathProtocolGuid, (VOID **)&FoundDp);
                }

                break;
              }
            }

            OpPtr += OpHdr->Length;
          }
        }

        if (FoundDp != NULL) {
          break;
        }

        Ptr = PkgEnd;
      }
    }

    FreePool (PkgList);
  }

  FreePool (Handles);
  return FoundDp;
}

STATIC
CONST HII_VARSTORE_INFO *
FindVarStoreById (
  IN CONST HII_VARSTORE_INFO  *List,
  IN UINTN                    Count,
  IN UINT16                   VarStoreId
  )
{
  UINTN  Idx;

  for (Idx = 0; Idx < Count; Idx++) {
    if (List[Idx].VarStoreId == VarStoreId) {
      return &List[Idx];
    }
  }

  return NULL;
}

STATIC
UINT32
WidthFromNumericFlags (
  IN UINT8  Flags
  )
{
  switch (Flags & EFI_IFR_NUMERIC_SIZE) {
    case EFI_IFR_NUMERIC_SIZE_1: return 1;
    case EFI_IFR_NUMERIC_SIZE_2: return 2;
    case EFI_IFR_NUMERIC_SIZE_4: return 4;
    case EFI_IFR_NUMERIC_SIZE_8: return 8;
    default:                     return 1;
  }
}

EFI_STATUS
EFIAPI
ToolExecHiiList (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  EFI_STATUS                 Status;
  EFI_HII_DATABASE_PROTOCOL  *HiiDb     = NULL;
  EFI_HII_STRING_PROTOCOL    *HiiString = NULL;
  CONST CHAR8                *Filter;
  BOOLEAN                    Detail = FALSE;
  UINT64                     PkgIdxArg = 0;
  BOOLEAN                    HasPkgFilter = FALSE;
  UINT64                     MaxItems = 48;
  UINTN                      HandleBufSize = 0;
  EFI_HII_HANDLE             *Handles = NULL;
  UINTN                      HandleCount;
  UINTN                      Idx;
  UINTN                      FormsetCount = 0;
  UINTN                      QCount = 0;
  AGENT_STRBUF               FormsetsBuf;
  AGENT_STRBUF               QuestionsBuf;
  HII_VARSTORE_INFO          *VarStores = NULL;

  Filter = JsonGetString (JsonGetObjectField (Args, "filter"));
  JsonGetBool (JsonGetObjectField (Args, "detail"), &Detail);
  HasPkgFilter = AgentToolGetUint64 (Args, "package_index", &PkgIdxArg);
  AgentToolGetUint64 (Args, "max_items", &MaxItems);
  if ((MaxItems == 0) || (MaxItems > 96)) {
    MaxItems = 48;
  }

  Status = gBS->LocateProtocol (&gEfiHiiDatabaseProtocolGuid, NULL, (VOID **)&HiiDb);
  if (EFI_ERROR (Status) || (HiiDb == NULL)) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"EFI_HII_DATABASE_PROTOCOL not available: %r\"}", Status);
  }

  (VOID)gBS->LocateProtocol (&gEfiHiiStringProtocolGuid, NULL, (VOID **)&HiiString);

  Status = HiiDb->ListPackageLists (HiiDb, EFI_HII_PACKAGE_FORMS, NULL, &HandleBufSize, NULL);
  if ((Status != EFI_BUFFER_TOO_SMALL) || (HandleBufSize == 0)) {
    return AgentStrBufAppend (ResultJson, "{\"package_count\":0,\"formsets\":[],\"questions\":[]}");
  }

  Handles = AllocateZeroPool (HandleBufSize);
  if (Handles == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = HiiDb->ListPackageLists (HiiDb, EFI_HII_PACKAGE_FORMS, NULL, &HandleBufSize, Handles);
  if (EFI_ERROR (Status)) {
    FreePool (Handles);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"ListPackageLists failed: %r\"}", Status);
  }

  HandleCount = HandleBufSize / sizeof (EFI_HII_HANDLE);
  VarStores   = AllocateZeroPool (HII_MAX_VARSTORES * sizeof (HII_VARSTORE_INFO));
  if (VarStores == NULL) {
    FreePool (Handles);
    return EFI_OUT_OF_RESOURCES;
  }

  if (EFI_ERROR (AgentStrBufInit (&FormsetsBuf, 512)) || EFI_ERROR (AgentStrBufInit (&QuestionsBuf, 1024))) {
    AgentStrBufFree (&FormsetsBuf);
    FreePool (VarStores);
    FreePool (Handles);
    return EFI_OUT_OF_RESOURCES;
  }

  for (Idx = 0; Idx < HandleCount; Idx++) {
    UINTN                        ExportSize = 0;
    EFI_HII_PACKAGE_LIST_HEADER  *PkgList   = NULL;
    UINT8                        *Ptr;
    UINT8                        *ListEnd;
    UINTN                        VsCount = 0;
    CHAR8                        CurFormsetTitle[96];

    if (HasPkgFilter && (Idx != (UINTN)PkgIdxArg)) {
      continue;
    }

    CurFormsetTitle[0] = '\0';
    Status = HiiDb->ExportPackageLists (HiiDb, Handles[Idx], &ExportSize, NULL);
    if ((Status != EFI_BUFFER_TOO_SMALL) || (ExportSize == 0) || (ExportSize > (2U * 1024U * 1024U))) {
      continue;
    }

    PkgList = AllocateZeroPool (ExportSize);
    if (PkgList == NULL) {
      continue;
    }

    if (!EFI_ERROR (HiiDb->ExportPackageLists (HiiDb, Handles[Idx], &ExportSize, PkgList))) {
      Ptr     = (UINT8 *)(PkgList + 1);
      ListEnd = (UINT8 *)PkgList + PkgList->PackageLength;
      if (ListEnd > (UINT8 *)PkgList + ExportSize) {
        ListEnd = (UINT8 *)PkgList + ExportSize;
      }

      while (Ptr + sizeof (EFI_HII_PACKAGE_HEADER) <= ListEnd) {
        EFI_HII_PACKAGE_HEADER  *PkgHdr = (EFI_HII_PACKAGE_HEADER *)Ptr;
        UINT8                   *PkgEnd = Ptr + PkgHdr->Length;
        if ((PkgHdr->Length < sizeof (EFI_HII_PACKAGE_HEADER)) || (PkgEnd > ListEnd)) {
          break;
        }

        if (PkgHdr->Type == EFI_HII_PACKAGE_FORMS) {
          UINT8    *OpPtr = Ptr + sizeof (EFI_HII_PACKAGE_HEADER);
          BOOLEAN  InsideOneOf = FALSE;
          BOOLEAN  CurQEmitted = FALSE;
          UINTN    CurOneOfOptCnt = 0;
          UINTN    OneOfScopeDepth = 0;

          while (OpPtr + sizeof (EFI_IFR_OP_HEADER) <= PkgEnd) {
            EFI_IFR_OP_HEADER  *OpHdr = (EFI_IFR_OP_HEADER *)OpPtr;
            if ((OpHdr->Length < sizeof (EFI_IFR_OP_HEADER)) || (OpPtr + OpHdr->Length > PkgEnd)) {
              break;
            }

            if (InsideOneOf) {
              if ((OpHdr->OpCode == EFI_IFR_ONE_OF_OPTION_OP) &&
                  CurQEmitted &&
                  (OpHdr->Length >= sizeof (EFI_IFR_ONE_OF_OPTION)) &&
                  (CurOneOfOptCnt < 8))
              {
                EFI_IFR_ONE_OF_OPTION  *Opt = (EFI_IFR_ONE_OF_OPTION *)OpPtr;
                CHAR8                  OptLbl[64];
                UINT64                 OptVal = 0;
                if (Opt->Type == EFI_IFR_TYPE_NUM_SIZE_8) {
                  OptVal = Opt->Value.u8;
                } else if (Opt->Type == EFI_IFR_TYPE_NUM_SIZE_16) {
                  OptVal = Opt->Value.u16;
                } else if (Opt->Type == EFI_IFR_TYPE_NUM_SIZE_32) {
                  OptVal = Opt->Value.u32;
                } else if (Opt->Type == EFI_IFR_TYPE_NUM_SIZE_64) {
                  OptVal = Opt->Value.u64;
                }

                if (!GetHiiStringUtf8 (HiiString, Handles[Idx], Opt->Option, OptLbl, sizeof (OptLbl))) {
                  AsciiSPrint (OptLbl, sizeof (OptLbl), "opt");
                }

                if (CurOneOfOptCnt > 0) {
                  AgentStrBufAppendChar (&QuestionsBuf, ',');
                }

                AgentStrBufAppend (QuestionsBuf.Data ? &QuestionsBuf : &QuestionsBuf, "{\"label\":");
                JsonEscapeAppend (&QuestionsBuf, OptLbl);
                AgentStrBufAppendFmt (&QuestionsBuf, ",\"val\":\"0x%lx\"}", OptVal);
                CurOneOfOptCnt++;
              }

              if (OpHdr->Scope != 0) {
                OneOfScopeDepth++;
              }

              if (OpHdr->OpCode == EFI_IFR_END_OP) {
                if (OneOfScopeDepth == 0) {
                  if (CurQEmitted) {
                    AgentStrBufAppend (&QuestionsBuf, "]}");
                    CurQEmitted = FALSE;
                  }

                  InsideOneOf = FALSE;
                } else {
                  OneOfScopeDepth--;
                }
              }

              OpPtr += OpHdr->Length;
              continue;
            }

            if ((OpHdr->OpCode == EFI_IFR_FORM_SET_OP) && (OpHdr->Length >= sizeof (EFI_IFR_FORM_SET))) {
              EFI_IFR_FORM_SET  *Fs = (EFI_IFR_FORM_SET *)OpPtr;
              CHAR8             GuidStr[40];
              if (!GetHiiStringUtf8 (HiiString, Handles[Idx], Fs->FormSetTitle, CurFormsetTitle, sizeof (CurFormsetTitle))) {
                AsciiSPrint (CurFormsetTitle, sizeof (CurFormsetTitle), "FormSet_%u", (UINT32)Idx);
              }

              FormatGuidHiiAscii (&Fs->Guid, GuidStr, sizeof (GuidStr));
              if (FormsetCount < 32) {
                if (FormsetCount > 0) {
                  AgentStrBufAppendChar (&FormsetsBuf, ',');
                }

                AgentStrBufAppendFmt (&FormsetsBuf, "{\"pkg\":%u,\"guid\":\"%a\",\"title\":", (UINT32)Idx, GuidStr);
                JsonEscapeAppend (&FormsetsBuf, CurFormsetTitle);
                AgentStrBufAppendChar (&FormsetsBuf, '}');
                FormsetCount++;
              }
            } else if ((OpHdr->OpCode == EFI_IFR_VARSTORE_OP) &&
                       (OpHdr->Length >= sizeof (EFI_IFR_VARSTORE)) &&
                       (VsCount < HII_MAX_VARSTORES))
            {
              EFI_IFR_VARSTORE  *Vs = (EFI_IFR_VARSTORE *)OpPtr;
              UINTN             MaxName = (UINTN)(OpHdr->Length - OFFSET_OF (EFI_IFR_VARSTORE, Name));
              UINTN             NLen = 0;
              VarStores[VsCount].VarStoreId = Vs->VarStoreId;
              VarStores[VsCount].Size       = Vs->Size;
              CopyMem (&VarStores[VsCount].Guid, &Vs->Guid, sizeof (EFI_GUID));
              while ((NLen < MaxName) && (NLen + 1 < sizeof (VarStores[VsCount].Name)) && (Vs->Name[NLen] != 0)) {
                VarStores[VsCount].Name[NLen] = (CHAR8)Vs->Name[NLen];
                NLen++;
              }

              VarStores[VsCount].Name[NLen] = '\0';
              VsCount++;
            } else if ((OpHdr->OpCode == EFI_IFR_VARSTORE_EFI_OP) &&
                       (OpHdr->Length >= sizeof (EFI_IFR_VARSTORE_EFI)) &&
                       (VsCount < HII_MAX_VARSTORES))
            {
              EFI_IFR_VARSTORE_EFI  *VsE = (EFI_IFR_VARSTORE_EFI *)OpPtr;
              UINTN                 MaxName = (UINTN)(OpHdr->Length - OFFSET_OF (EFI_IFR_VARSTORE_EFI, Name));
              UINTN                 NLen = 0;
              VarStores[VsCount].VarStoreId = VsE->VarStoreId;
              VarStores[VsCount].Size       = VsE->Size;
              CopyMem (&VarStores[VsCount].Guid, &VsE->Guid, sizeof (EFI_GUID));
              while ((NLen < MaxName) && (NLen + 1 < sizeof (VarStores[VsCount].Name)) && (VsE->Name[NLen] != 0)) {
                VarStores[VsCount].Name[NLen] = (CHAR8)VsE->Name[NLen];
                NLen++;
              }

              VarStores[VsCount].Name[NLen] = '\0';
              VsCount++;
            } else if ((QCount < (UINTN)MaxItems) &&
                       (((OpHdr->OpCode == EFI_IFR_ONE_OF_OP) && (OpHdr->Length >= sizeof (EFI_IFR_ONE_OF))) ||
                        ((OpHdr->OpCode == EFI_IFR_CHECKBOX_OP) && (OpHdr->Length >= sizeof (EFI_IFR_CHECKBOX))) ||
                        ((OpHdr->OpCode == EFI_IFR_NUMERIC_OP) && (OpHdr->Length >= sizeof (EFI_IFR_NUMERIC)))))
            {
              CONST EFI_IFR_QUESTION_HEADER  *Qh = NULL;
              CONST CHAR8                    *Kind = "numeric";
              UINT32                         Width = 1;
              CHAR8                          Prompt[128];
              CONST HII_VARSTORE_INFO        *Vs;
              BOOLEAN                        Match = TRUE;

              if (OpHdr->OpCode == EFI_IFR_ONE_OF_OP) {
                EFI_IFR_ONE_OF  *Oo = (EFI_IFR_ONE_OF *)OpPtr;
                Qh    = &Oo->Question;
                Kind  = "one_of";
                Width = WidthFromNumericFlags (Oo->Flags);
              } else if (OpHdr->OpCode == EFI_IFR_CHECKBOX_OP) {
                EFI_IFR_CHECKBOX  *Cb = (EFI_IFR_CHECKBOX *)OpPtr;
                Qh    = &Cb->Question;
                Kind  = "checkbox";
                Width = 1;
              } else {
                EFI_IFR_NUMERIC  *Nm = (EFI_IFR_NUMERIC *)OpPtr;
                Qh    = &Nm->Question;
                Kind  = "numeric";
                Width = WidthFromNumericFlags (Nm->Flags);
              }

              if (!GetHiiStringUtf8 (HiiString, Handles[Idx], Qh->Header.Prompt, Prompt, sizeof (Prompt))) {
                AsciiSPrint (Prompt, sizeof (Prompt), "Q_0x%x", (UINT32)Qh->QuestionId);
              }

              Vs = FindVarStoreById (VarStores, VsCount, Qh->VarStoreId);
              if ((Filter != NULL) && (*Filter != '\0')) {
                Match = (AgentAsciiStriStr (Prompt, Filter) != NULL) ||
                        (AgentAsciiStriStr (CurFormsetTitle, Filter) != NULL) ||
                        ((Vs != NULL) && (AgentAsciiStriStr (Vs->Name, Filter) != NULL));
              }

              if (Match) {
                CHAR8  GuidStr[40];
                if (QCount > 0) {
                  AgentStrBufAppendChar (&QuestionsBuf, ',');
                }

                AgentStrBufAppendFmt (&QuestionsBuf, "{\"pkg\":%u,\"kind\":\"%a\",\"prompt\":", (UINT32)Idx, Kind);
                JsonEscapeAppend (&QuestionsBuf, Prompt);
                if (Vs != NULL) {
                  FormatGuidHiiAscii (&Vs->Guid, GuidStr, sizeof (GuidStr));
                  AgentStrBufAppend (QuestionsBuf.Data ? &QuestionsBuf : &QuestionsBuf, ",\"varstore\":");
                  JsonEscapeAppend (&QuestionsBuf, Vs->Name);
                  AgentStrBufAppendFmt (
                    &QuestionsBuf,
                    ",\"guid\":\"%a\",\"offset\":\"0x%x\",\"width\":%u",
                    GuidStr,
                    (UINT32)Qh->VarStoreInfo.VarOffset,
                    Width
                    );
                } else {
                  AgentStrBufAppendFmt (&QuestionsBuf, ",\"offset\":\"0x%x\",\"width\":%u", (UINT32)Qh->VarStoreInfo.VarOffset, Width);
                }

                if ((OpHdr->OpCode == EFI_IFR_ONE_OF_OP) && (OpHdr->Scope != 0) && (Detail || ((Filter != NULL) && (*Filter != '\0')))) {
                  AgentStrBufAppend (&QuestionsBuf, ",\"options\":[");
                  InsideOneOf     = TRUE;
                  CurQEmitted     = TRUE;
                  CurOneOfOptCnt  = 0;
                  OneOfScopeDepth = 0;
                } else {
                  AgentStrBufAppendChar (&QuestionsBuf, '}');
                }

                QCount++;
              }
            }

            OpPtr += OpHdr->Length;
          }

          if (CurQEmitted) {
            AgentStrBufAppend (&QuestionsBuf, "]}");
          }
        }

        Ptr = PkgEnd;
      }
    }

    FreePool (PkgList);
  }

  AgentStrBufAppendFmt (
    ResultJson,
    "{\"package_count\":%u,\"formsets\":[%a],\"questions\":[%a]}",
    (UINT32)HandleCount,
    (FormsetsBuf.Data != NULL) ? FormsetsBuf.Data : "",
    (QuestionsBuf.Data != NULL) ? QuestionsBuf.Data : ""
    );

  AgentStrBufFree (&FormsetsBuf);
  AgentStrBufFree (&QuestionsBuf);
  FreePool (VarStores);
  FreePool (Handles);
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecHiiGet (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8                       *GuidStr;
  CONST CHAR8                       *NameUtf8;
  EFI_GUID                          VarGuid;
  CHAR16                            *NameUcs2 = NULL;
  UINT64                            Offset    = 0;
  UINT64                            Width     = 0;
  BOOLEAN                           HasOffset;
  BOOLEAN                           HasWidth;
  EFI_HII_CONFIG_ROUTING_PROTOCOL   *ConfigRouting = NULL;
  EFI_HII_DATABASE_PROTOCOL         *HiiDb         = NULL;
  EFI_DEVICE_PATH_PROTOCOL          *DevPath       = NULL;
  CHAR16                            *ReqStr        = NULL;
  CHAR16                            *Progress      = NULL;
  CHAR16                            *Results       = NULL;
  EFI_STATUS                        Status;

  GuidStr  = JsonGetString (JsonGetObjectField (Args, "guid"));
  NameUtf8 = JsonGetString (JsonGetObjectField (Args, "name"));
  if ((GuidStr == NULL) || (NameUtf8 == NULL) || (*NameUtf8 == '\0')) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing required 'guid' and 'name'\"}");
  }

  if (!ParseGuidHiiAscii (GuidStr, &VarGuid)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid 'guid' format\"}");
  }

  HasOffset = AgentToolGetUint64 (Args, "offset", &Offset);
  HasWidth  = AgentToolGetUint64 (Args, "width", &Width);
  if (HasWidth && ((Width == 0) || (Width > 64))) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"width must be 1..64 bytes\"}");
  }

  Status = AgentUtf8ToUcs2 (NameUtf8, &NameUcs2);
  if (EFI_ERROR (Status) || (NameUcs2 == NULL)) {
    return EFI_OUT_OF_RESOURCES;
  }

  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiHiiDatabaseProtocolGuid, NULL, (VOID **)&HiiDb)) && (HiiDb != NULL)) {
    DevPath = FindHiiDevicePathForGuid (HiiDb, &VarGuid);
  }

  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiHiiConfigRoutingProtocolGuid, NULL, (VOID **)&ConfigRouting)) && (ConfigRouting != NULL)) {
    ReqStr = AllocateZeroPool (4096);
    if (ReqStr != NULL) {
      FormatConfigHdrUcs2 (&VarGuid, NameUcs2, DevPath, ReqStr, 4096);
      if (HasOffset || HasWidth) {
        UINTN  CurLen = StrLen (ReqStr);
        UnicodeSPrint (
          ReqStr + CurLen,
          4096 - CurLen * sizeof (CHAR16),
          L"&OFFSET=%x&WIDTH=%x",
          (UINT32)Offset,
          (UINT32)(HasWidth ? Width : 1)
          );
      }

      Status = ConfigRouting->ExtractConfig (ConfigRouting, ReqStr, &Progress, &Results);
      FreePool (ReqStr);
      if (!EFI_ERROR (Status) && (Results != NULL)) {
        CHAR8  *ResUtf8 = NULL;
        AgentUcs2ToUtf8 (Results, &ResUtf8);
        FreePool (Results);

        AgentStrBufAppend (ResultJson, "{\"source\":\"hii_config_routing\",\"name\":");
        JsonEscapeAppend (ResultJson, NameUtf8);
        AgentStrBufAppendFmt (ResultJson, ",\"guid\":\"%a\",\"results\":", GuidStr);
        JsonEscapeAppend (ResultJson, (ResUtf8 != NULL) ? ResUtf8 : "");
        AgentStrBufAppendChar (ResultJson, '}');
        if (ResUtf8 != NULL) {
          FreePool (ResUtf8);
        }

        FreePool (NameUcs2);
        return EFI_SUCCESS;
      }

      if (Results != NULL) {
        FreePool (Results);
      }
    }
  }

  // Fallback read-only via NVRAM GetVariable if ExtractConfig is unsupported/not found
  {
    UINTN   DataSize = 0;
    UINT32  Attr     = 0;
    UINT8   *Data;
    Status = gRT->GetVariable (NameUcs2, &VarGuid, &Attr, &DataSize, NULL);
    if (Status != EFI_BUFFER_TOO_SMALL) {
      FreePool (NameUcs2);
      return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"ExtractConfig & GetVariable failed: %r\"}", Status);
    }

    Data = AllocateZeroPool (DataSize + 2);
    if (Data == NULL) {
      FreePool (NameUcs2);
      return EFI_OUT_OF_RESOURCES;
    }

    Status = gRT->GetVariable (NameUcs2, &VarGuid, &Attr, &DataSize, Data);
    FreePool (NameUcs2);
    if (EFI_ERROR (Status)) {
      FreePool (Data);
      return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"GetVariable failed: %r\"}", Status);
    }

    if (Offset >= DataSize) {
      FreePool (Data);
      return AgentStrBufAppend (ResultJson, "{\"error\":\"offset out of range\"}");
    }

    {
      UINTN  ReadLen = HasWidth ? (UINTN)Width : 64U;
      UINTN  Idx;
      if (Offset + ReadLen > DataSize) {
        ReadLen = DataSize - (UINTN)Offset;
      }

      AgentStrBufAppend (ResultJson, "{\"source\":\"nvram_fallback\",\"name\":");
      JsonEscapeAppend (ResultJson, NameUtf8);
      AgentStrBufAppendFmt (
        ResultJson,
        ",\"guid\":\"%a\",\"size\":%u,\"offset\":\"0x%x\",\"width\":%u,\"hex\":\"",
        GuidStr,
        (UINT32)DataSize,
        (UINT32)Offset,
        (UINT32)ReadLen
        );
      for (Idx = 0; Idx < ReadLen; Idx++) {
        AgentStrBufAppendFmt (ResultJson, "%02X", Data[(UINTN)Offset + Idx]);
      }

      AgentStrBufAppend (ResultJson, "\"}");
    }

    FreePool (Data);
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecHiiSet (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8                      *GuidStr;
  CONST CHAR8                      *NameUtf8;
  EFI_GUID                         VarGuid;
  CHAR16                           *NameUcs2 = NULL;
  UINT64                           Offset    = 0;
  UINT64                           Width     = 0;
  UINT64                           Val       = 0;
  EFI_HII_CONFIG_ROUTING_PROTOCOL  *ConfigRouting = NULL;
  EFI_HII_DATABASE_PROTOCOL        *HiiDb         = NULL;
  EFI_DEVICE_PATH_PROTOCOL         *DevPath       = NULL;
  CHAR16                           *RespStr       = NULL;
  CHAR16                           *Progress      = NULL;
  EFI_STATUS                       Status;
  UINT8                            *OldData = NULL;
  UINTN                            OldSize  = 0;
  UINT32                           OldAttr  = 0;
  BOOLEAN                          Existed  = FALSE;

  GuidStr  = JsonGetString (JsonGetObjectField (Args, "guid"));
  NameUtf8 = JsonGetString (JsonGetObjectField (Args, "name"));
  if ((GuidStr == NULL) || (NameUtf8 == NULL) || (*NameUtf8 == '\0')) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing required 'guid' and 'name'\"}");
  }

  if (IsProtectedHiiVar (NameUtf8)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Modification of protected security variables is blocked\"}");
  }

  if (!ParseGuidHiiAscii (GuidStr, &VarGuid)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid 'guid' format\"}");
  }

  if (!AgentToolGetUint64 (Args, "offset", &Offset) ||
      !AgentToolGetUint64 (Args, "width", &Width) ||
      !AgentToolGetUint64 (Args, "value", &Val))
  {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing required 'offset', 'width', and 'value'\"}");
  }

  if ((Width != 1) && (Width != 2) && (Width != 4) && (Width != 8)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"width must be 1, 2, 4, or 8 bytes\"}");
  }

  Status = gBS->LocateProtocol (&gEfiHiiConfigRoutingProtocolGuid, NULL, (VOID **)&ConfigRouting);
  if (EFI_ERROR (Status) || (ConfigRouting == NULL)) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"EFI_HII_CONFIG_ROUTING_PROTOCOL not available: %r\"}", Status);
  }

  Status = AgentUtf8ToUcs2 (NameUtf8, &NameUcs2);
  if (EFI_ERROR (Status) || (NameUcs2 == NULL)) {
    return EFI_OUT_OF_RESOURCES;
  }

  // Snapshot pre-write NVRAM value for audit & /rollback
  if (gRT->GetVariable (NameUcs2, &VarGuid, &OldAttr, &OldSize, NULL) == EFI_BUFFER_TOO_SMALL) {
    if (OldSize <= (16U * 1024U)) {
      OldData = AllocateZeroPool (OldSize);
      if (OldData != NULL) {
        if (!EFI_ERROR (gRT->GetVariable (NameUcs2, &VarGuid, &OldAttr, &OldSize, OldData))) {
          Existed = TRUE;
        }
      }
    }
  }

  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiHiiDatabaseProtocolGuid, NULL, (VOID **)&HiiDb)) && (HiiDb != NULL)) {
    DevPath = FindHiiDevicePathForGuid (HiiDb, &VarGuid);
  }

  RespStr = AllocateZeroPool (4096);
  if (RespStr == NULL) {
    if (OldData != NULL) FreePool (OldData);
    FreePool (NameUcs2);
    return EFI_OUT_OF_RESOURCES;
  }

  FormatConfigHdrUcs2 (&VarGuid, NameUcs2, DevPath, RespStr, 4096);
  {
    UINTN   CurLen = StrLen (RespStr);
    UINTN   BIdx;
    CHAR16  ValHex[32];

    ValHex[0] = L'\0';
    // UEFI HII VALUE= is big-endian hex representation of the little-endian bytes?
    // Per UEFI Spec 34.2.1: VALUE=<hex> encodes the value in hex (high byte first for single integers).
    for (BIdx = (UINTN)Width; BIdx > 0; BIdx--) {
      UINT8  Byte = (UINT8)((Val >> ((BIdx - 1U) * 8U)) & 0xFFU);
      UINTN  Hl   = StrLen (ValHex);
      UnicodeSPrint (ValHex + Hl, sizeof (ValHex) - Hl * sizeof (CHAR16), L"%02x", Byte);
    }

    UnicodeSPrint (
      RespStr + CurLen,
      4096 - CurLen * sizeof (CHAR16),
      L"&OFFSET=%x&WIDTH=%x&VALUE=%s",
      (UINT32)Offset,
      (UINT32)Width,
      ValHex
      );
  }

  Status = ConfigRouting->RouteConfig (ConfigRouting, RespStr, &Progress);
  AgentAuditRecordNvramWrite ("hii_set", NameUcs2, &VarGuid, Existed, OldAttr, OldData, OldSize, OldSize, !EFI_ERROR (Status));
  if (OldData != NULL) {
    FreePool (OldData);
  }

  FreePool (RespStr);
  FreePool (NameUcs2);

  if (EFI_ERROR (Status)) {
    return AgentStrBufAppendFmt (
             ResultJson,
             "{\"error\":\"RouteConfig failed: %r (hint: you can try nvram_set with guid+offset if firmware ConfigAccess rejects writes)\"}",
             Status
             );
  }

  return AgentStrBufAppendFmt (
           ResultJson,
           "{\"status\":\"ok\",\"name\":\"%a\",\"guid\":\"%a\",\"offset\":\"0x%x\",\"width\":%u,\"value\":\"0x%lx\"}",
           NameUtf8,
           GuidStr,
           (UINT32)Offset,
           (UINT32)Width,
           Val
           );
}
