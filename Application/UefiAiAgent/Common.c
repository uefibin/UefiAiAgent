/** @file
  Common string buffer, UTF-8/UCS-2 conversion, and ESP file I/O helpers.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentCommon.h"
#include <Protocol/LoadedImage.h>
#include <Guid/FileInfo.h>
#include <Library/UefiLib.h>

extern EFI_HANDLE  gImageHandle;

STATIC
CHAR8
ToLowerAscii (
  IN CHAR8  Ch
  )
{
  if ((Ch >= 'A') && (Ch <= 'Z')) {
    return (CHAR8)(Ch + ('a' - 'A'));
  }

  return Ch;
}

EFI_STATUS
AgentStrBufInit (
  OUT AGENT_STRBUF  *Buf,
  IN  UINTN         InitialCapacity
  )
{
  UINTN  Cap;

  if (Buf == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Cap           = (InitialCapacity < 64) ? 64 : InitialCapacity;
  Buf->Data     = AllocateZeroPool (Cap);
  if (Buf->Data == NULL) {
    Buf->Length   = 0;
    Buf->Capacity = 0;
    return EFI_OUT_OF_RESOURCES;
  }

  Buf->Length   = 0;
  Buf->Capacity = Cap;
  Buf->Data[0]  = '\0';
  return EFI_SUCCESS;
}

VOID
AgentStrBufFree (
  IN OUT AGENT_STRBUF  *Buf
  )
{
  if (Buf == NULL) {
    return;
  }

  if (Buf->Data != NULL) {
    FreePool (Buf->Data);
    Buf->Data = NULL;
  }

  Buf->Length   = 0;
  Buf->Capacity = 0;
}

VOID
AgentStrBufClear (
  IN OUT AGENT_STRBUF  *Buf
  )
{
  if ((Buf == NULL) || (Buf->Data == NULL)) {
    return;
  }

  Buf->Length  = 0;
  Buf->Data[0] = '\0';
}

STATIC
EFI_STATUS
StrBufEnsure (
  IN OUT AGENT_STRBUF  *Buf,
  IN     UINTN         ExtraLen
  )
{
  UINTN  Needed;
  UINTN  NewCap;
  CHAR8  *NewData;

  if (Buf == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (Buf->Data == NULL) {
    return AgentStrBufInit (Buf, ExtraLen + 64);
  }

  Needed = Buf->Length + ExtraLen + 1;
  if (Needed <= Buf->Capacity) {
    return EFI_SUCCESS;
  }

  NewCap = Buf->Capacity;
  while (NewCap < Needed) {
    if (NewCap > (64 * 1024 * 1024)) {
      return EFI_OUT_OF_RESOURCES;
    }

    NewCap *= 2;
  }

  NewData = AllocateZeroPool (NewCap);
  if (NewData == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  if (Buf->Length > 0) {
    CopyMem (NewData, Buf->Data, Buf->Length);
  }

  NewData[Buf->Length] = '\0';
  FreePool (Buf->Data);
  Buf->Data     = NewData;
  Buf->Capacity = NewCap;
  return EFI_SUCCESS;
}

EFI_STATUS
AgentStrBufAppendLen (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CONST CHAR8   *Str,
  IN     UINTN         Len
  )
{
  EFI_STATUS  Status;

  if ((Buf == NULL) || ((Str == NULL) && (Len > 0))) {
    return EFI_INVALID_PARAMETER;
  }

  if (Len == 0) {
    if (Buf->Data == NULL) {
      return AgentStrBufInit (Buf, 64);
    }

    return EFI_SUCCESS;
  }

  Status = StrBufEnsure (Buf, Len);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  CopyMem (Buf->Data + Buf->Length, Str, Len);
  Buf->Length           += Len;
  Buf->Data[Buf->Length] = '\0';
  return EFI_SUCCESS;
}

EFI_STATUS
AgentStrBufAppend (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CONST CHAR8   *Str
  )
{
  if (Str == NULL) {
    return EFI_SUCCESS;
  }

  return AgentStrBufAppendLen (Buf, Str, AsciiStrLen (Str));
}

EFI_STATUS
AgentStrBufAppendChar (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CHAR8         Ch
  )
{
  return AgentStrBufAppendLen (Buf, &Ch, 1);
}

EFI_STATUS
EFIAPI
AgentStrBufAppendFmt (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CONST CHAR8   *Format,
  ...
  )
{
  VA_LIST     Args;
  CHAR8       *Tmp;
  UINTN       Written;
  EFI_STATUS  Status;

  if ((Buf == NULL) || (Format == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Tmp = AllocateZeroPool (4096);
  if (Tmp == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  VA_START (Args, Format);
  Written = AsciiVSPrint (Tmp, 4096, Format, Args);
  VA_END (Args);

  Written = AgentUtf8SafeTruncLen (Tmp, Written);
  Status  = AgentStrBufAppendLen (Buf, Tmp, Written);
  FreePool (Tmp);
  return Status;
}

UINTN
AgentUtf8SafeTruncLen (
  IN CONST CHAR8  *Str,
  IN UINTN        MaxBytes
  )
{
  UINTN  Len;
  UINTN  Cut;
  UINTN  LeadPos;
  UINTN  Back;
  UINT8  B;
  UINTN  SeqLen;

  if ((Str == NULL) || (MaxBytes == 0)) {
    return 0;
  }

  Len = AsciiStrLen (Str);
  Cut = (Len > MaxBytes) ? MaxBytes : Len;
  if (Cut == 0) {
    return 0;
  }

  if (((UINT8)Str[Cut - 1]) < 0x80U) {
    return Cut;
  }

  LeadPos = Cut - 1;
  Back    = 0;
  while ((LeadPos > 0) && (Back < 3U) && ((((UINT8)Str[LeadPos]) & 0xC0U) == 0x80U)) {
    LeadPos--;
    Back++;
  }

  B = (UINT8)Str[LeadPos];
  if ((B & 0xE0U) == 0xC0U) {
    SeqLen = 2U;
  } else if ((B & 0xF0U) == 0xE0U) {
    SeqLen = 3U;
  } else if ((B & 0xF8U) == 0xF0U) {
    SeqLen = 4U;
  } else {
    return Cut;
  }

  if ((Cut - LeadPos) < SeqLen) {
    return LeadPos;
  }

  return Cut;
}

CHAR8 *
AgentAsciiStrDup (
  IN CONST CHAR8  *Str
  )
{
  UINTN  Len;
  CHAR8  *Copy;

  if (Str == NULL) {
    return NULL;
  }

  Len  = AsciiStrLen (Str);
  Copy = AllocateZeroPool (Len + 1);
  if (Copy != NULL) {
    CopyMem (Copy, Str, Len);
    Copy[Len] = '\0';
  }

  return Copy;
}

CHAR8 *
AgentAsciiStrNDup (
  IN CONST CHAR8  *Str,
  IN UINTN        Len
  )
{
  CHAR8  *Copy;

  if (Str == NULL) {
    return NULL;
  }

  Copy = AllocateZeroPool (Len + 1);
  if (Copy != NULL) {
    if (Len > 0) {
      CopyMem (Copy, Str, Len);
    }

    Copy[Len] = '\0';
  }

  return Copy;
}

INTN
AgentAsciiStriCmp (
  IN CONST CHAR8  *A,
  IN CONST CHAR8  *B
  )
{
  CHAR8  Ca;
  CHAR8  Cb;

  if (A == B) {
    return 0;
  }

  if (A == NULL) {
    return -1;
  }

  if (B == NULL) {
    return 1;
  }

  while ((*A != '\0') && (*B != '\0')) {
    Ca = ToLowerAscii (*A);
    Cb = ToLowerAscii (*B);
    if (Ca != Cb) {
      return (INTN)(UINT8)Ca - (INTN)(UINT8)Cb;
    }

    A++;
    B++;
  }

  return (INTN)(UINT8)ToLowerAscii (*A) - (INTN)(UINT8)ToLowerAscii (*B);
}

INTN
AgentAsciiStrniCmp (
  IN CONST CHAR8  *A,
  IN CONST CHAR8  *B,
  IN UINTN        Count
  )
{
  UINTN  Index;
  CHAR8  Ca;
  CHAR8  Cb;

  if (Count == 0) {
    return 0;
  }

  if ((A == NULL) || (B == NULL)) {
    return (A == B) ? 0 : ((A == NULL) ? -1 : 1);
  }

  for (Index = 0; Index < Count; Index++) {
    Ca = ToLowerAscii (A[Index]);
    Cb = ToLowerAscii (B[Index]);
    if (Ca != Cb) {
      return (INTN)(UINT8)Ca - (INTN)(UINT8)Cb;
    }

    if (Ca == '\0') {
      return 0;
    }
  }

  return 0;
}

CONST CHAR8 *
AgentAsciiStrStr (
  IN CONST CHAR8  *Haystack,
  IN CONST CHAR8  *Needle
  )
{
  UINTN  NeedleLen;

  if ((Haystack == NULL) || (Needle == NULL)) {
    return NULL;
  }

  if (*Needle == '\0') {
    return Haystack;
  }

  NeedleLen = AsciiStrLen (Needle);
  while (*Haystack != '\0') {
    if (CompareMem (Haystack, Needle, NeedleLen) == 0) {
      return Haystack;
    }

    Haystack++;
  }

  return NULL;
}

CONST CHAR8 *
AgentAsciiStriStr (
  IN CONST CHAR8  *Haystack,
  IN CONST CHAR8  *Needle
  )
{
  UINTN  NeedleLen;

  if ((Haystack == NULL) || (Needle == NULL)) {
    return NULL;
  }

  if (*Needle == '\0') {
    return Haystack;
  }

  NeedleLen = AsciiStrLen (Needle);
  while (*Haystack != '\0') {
    if (AgentAsciiStrniCmp (Haystack, Needle, NeedleLen) == 0) {
      return Haystack;
    }

    Haystack++;
  }

  return NULL;
}

CHAR8 *
AgentTrimAscii (
  IN CHAR8  *Str
  )
{
  CHAR8  *End;

  if (Str == NULL) {
    return NULL;
  }

  while ((*Str == ' ') || (*Str == '\t') || (*Str == '\r') || (*Str == '\n')) {
    Str++;
  }

  if (*Str == '\0') {
    return Str;
  }

  End = Str + AsciiStrLen (Str) - 1;
  while ((End > Str) && ((*End == ' ') || (*End == '\t') || (*End == '\r') || (*End == '\n'))) {
    *End = '\0';
    End--;
  }

  return Str;
}

BOOLEAN
AgentParseUint64 (
  IN  CONST CHAR8  *Str,
  OUT UINT64       *OutVal
  )
{
  UINT64       Acc;
  CONST CHAR8  *P;
  UINT64       Digit;

  if ((Str == NULL) || (OutVal == NULL)) {
    return FALSE;
  }

  P = Str;
  while ((*P == ' ') || (*P == '\t')) {
    P++;
  }

  if (*P == '\0') {
    return FALSE;
  }

  Acc = 0;
  if ((P[0] == '0') && ((P[1] == 'x') || (P[1] == 'X'))) {
    P += 2;
    if (*P == '\0') {
      return FALSE;
    }

    while (*P != '\0') {
      if ((*P >= '0') && (*P <= '9')) {
        Digit = (UINT64)(*P - '0');
      } else if ((*P >= 'a') && (*P <= 'f')) {
        Digit = (UINT64)(*P - 'a' + 10);
      } else if ((*P >= 'A') && (*P <= 'F')) {
        Digit = (UINT64)(*P - 'A' + 10);
      } else {
        return FALSE;
      }

      Acc = (Acc << 4) | Digit;
      P++;
    }

    *OutVal = Acc;
    return TRUE;
  }

  while (*P != '\0') {
    if ((*P < '0') || (*P > '9')) {
      return FALSE;
    }

    Acc = Acc * 10 + (UINT64)(*P - '0');
    P++;
  }

  *OutVal = Acc;
  return TRUE;
}

STATIC
INTN
HexNibble (
  IN CHAR8  C
  )
{
  if ((C >= '0') && (C <= '9')) {
    return C - '0';
  }

  if ((C >= 'a') && (C <= 'f')) {
    return C - 'a' + 10;
  }

  if ((C >= 'A') && (C <= 'F')) {
    return C - 'A' + 10;
  }

  return -1;
}

EFI_STATUS
AgentHexStringToBytes (
  IN  CONST CHAR8  *HexStr,
  OUT UINT8        **OutBytes,
  OUT UINTN        *OutLen
  )
{
  UINTN        Len;
  UINT8        *Buf;
  UINTN        OutIdx;
  CONST CHAR8  *P;
  INTN         Hi;
  INTN         Lo;

  if ((HexStr == NULL) || (OutBytes == NULL) || (OutLen == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *OutBytes = NULL;
  *OutLen   = 0;

  P = HexStr;
  if ((P[0] == '0') && ((P[1] == 'x') || (P[1] == 'X'))) {
    P += 2;
  }

  Len = AsciiStrLen (P);
  if (Len == 0) {
    return EFI_SUCCESS;
  }

  Buf = AllocateZeroPool ((Len / 2) + 2);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  OutIdx = 0;
  while (*P != '\0') {
    while ((*P == ' ') || (*P == '\t') || (*P == ',') || (*P == ':') || (*P == '-')) {
      P++;
    }

    if (*P == '\0') {
      break;
    }

    Hi = HexNibble (*P++);
    if ((Hi < 0) || (*P == '\0')) {
      FreePool (Buf);
      return EFI_INVALID_PARAMETER;
    }

    Lo = HexNibble (*P++);
    if (Lo < 0) {
      FreePool (Buf);
      return EFI_INVALID_PARAMETER;
    }

    Buf[OutIdx++] = (UINT8)((Hi << 4) | Lo);
  }

  *OutBytes = Buf;
  *OutLen   = OutIdx;
  return EFI_SUCCESS;
}

EFI_STATUS
AgentUtf8ToUcs2 (
  IN  CONST CHAR8  *Utf8,
  OUT CHAR16       **OutUcs2
  )
{
  UINTN        Len;
  CHAR16       *Out;
  UINTN        Idx;
  UINTN        OutIdx;
  CONST UINT8  *S;
  UINT32       Cp;

  if ((Utf8 == NULL) || (OutUcs2 == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Len = AsciiStrLen (Utf8);
  Out = AllocateZeroPool ((Len + 1) * sizeof (CHAR16));
  if (Out == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  S      = (CONST UINT8 *)Utf8;
  Idx    = 0;
  OutIdx = 0;

  while (Idx < Len) {
    if (S[Idx] < 0x80) {
      Cp   = S[Idx++];
    } else if (((S[Idx] & 0xE0) == 0xC0) && (Idx + 1 < Len) && ((S[Idx + 1] & 0xC0) == 0x80)) {
      Cp   = ((UINT32)(S[Idx] & 0x1F) << 6) | (UINT32)(S[Idx + 1] & 0x3F);
      Idx += 2;
    } else if (((S[Idx] & 0xF0) == 0xE0) && (Idx + 2 < Len) && ((S[Idx + 1] & 0xC0) == 0x80) && ((S[Idx + 2] & 0xC0) == 0x80)) {
      Cp   = ((UINT32)(S[Idx] & 0x0F) << 12) | ((UINT32)(S[Idx + 1] & 0x3F) << 6) | (UINT32)(S[Idx + 2] & 0x3F);
      Idx += 3;
    } else if (((S[Idx] & 0xF8) == 0xF0) && (Idx + 3 < Len)) {
      Cp   = '?';
      Idx += 4;
    } else {
      Cp   = '?';
      Idx += 1;
    }

    if (Cp > 0xFFFF) {
      Cp = '?';
    }

    Out[OutIdx++] = (CHAR16)Cp;
  }

  Out[OutIdx] = L'\0';
  *OutUcs2    = Out;
  return EFI_SUCCESS;
}

EFI_STATUS
AgentUcs2ToUtf8 (
  IN  CONST CHAR16  *Ucs2,
  OUT CHAR8         **OutUtf8
  )
{
  UINTN   Len;
  CHAR8   *Out;
  UINTN   Idx;
  UINTN   OutIdx;
  UINT16  Ch;

  if ((Ucs2 == NULL) || (OutUtf8 == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Len = StrLen (Ucs2);
  Out = AllocateZeroPool (Len * 3 + 1);
  if (Out == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  OutIdx = 0;
  for (Idx = 0; Idx < Len; Idx++) {
    Ch = (UINT16)Ucs2[Idx];
    if (Ch < 0x80) {
      Out[OutIdx++] = (CHAR8)Ch;
    } else if (Ch < 0x800) {
      Out[OutIdx++] = (CHAR8)(0xC0 | (Ch >> 6));
      Out[OutIdx++] = (CHAR8)(0x80 | (Ch & 0x3F));
    } else {
      Out[OutIdx++] = (CHAR8)(0xE0 | (Ch >> 12));
      Out[OutIdx++] = (CHAR8)(0x80 | ((Ch >> 6) & 0x3F));
      Out[OutIdx++] = (CHAR8)(0x80 | (Ch & 0x3F));
    }
  }

  Out[OutIdx] = '\0';
  *OutUtf8    = Out;
  return EFI_SUCCESS;
}

EFI_STATUS
AgentOpenEspRoot (
  OUT EFI_FILE_PROTOCOL  **RootDir
  )
{
  EFI_STATUS                       Status;
  EFI_LOADED_IMAGE_PROTOCOL        *LoadedImage;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_HANDLE                       *Handles;
  UINTN                            HandleCount;
  UINTN                            Idx;

  if (RootDir == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  *RootDir = NULL;

  // Prefer the volume from which UefiAiAgent.efi was launched.
  Status = gBS->HandleProtocol (
                  gImageHandle,
                  &gEfiLoadedImageProtocolGuid,
                  (VOID **)&LoadedImage
                  );
  if (!EFI_ERROR (Status) && (LoadedImage->DeviceHandle != NULL)) {
    Status = gBS->HandleProtocol (
                    LoadedImage->DeviceHandle,
                    &gEfiSimpleFileSystemProtocolGuid,
                    (VOID **)&Fs
                    );
    if (!EFI_ERROR (Status) && (Fs != NULL)) {
      Status = Fs->OpenVolume (Fs, RootDir);
      if (!EFI_ERROR (Status)) {
        return EFI_SUCCESS;
      }
    }
  }

  // Fallback: locate any SimpleFileSystem volume.
  Handles     = NULL;
  HandleCount = 0;
  Status      = gBS->LocateHandleBuffer (
                       ByProtocol,
                       &gEfiSimpleFileSystemProtocolGuid,
                       NULL,
                       &HandleCount,
                       &Handles
                       );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = EFI_NOT_FOUND;
  for (Idx = 0; Idx < HandleCount; Idx++) {
    Status = gBS->HandleProtocol (
                    Handles[Idx],
                    &gEfiSimpleFileSystemProtocolGuid,
                    (VOID **)&Fs
                    );
    if (!EFI_ERROR (Status) && (Fs != NULL)) {
      Status = Fs->OpenVolume (Fs, RootDir);
      if (!EFI_ERROR (Status)) {
        break;
      }
    }
  }

  if (Handles != NULL) {
    FreePool (Handles);
  }

  return Status;
}

EFI_STATUS
AgentReadFileFromEsp (
  IN  CONST CHAR16  *Path,
  IN  UINTN         MaxBytes,
  OUT VOID          **OutBuffer,
  OUT UINTN         *OutSize
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *Root;
  EFI_FILE_PROTOCOL  *File;
  EFI_FILE_INFO      *Info;
  UINTN              InfoSize;
  UINTN              ReadSize;
  VOID               *Buf;

  if ((Path == NULL) || (OutBuffer == NULL) || (OutSize == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *OutBuffer = NULL;
  *OutSize   = 0;
  Root       = NULL;
  File       = NULL;
  Info       = NULL;

  Status = AgentOpenEspRoot (&Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    goto Cleanup;
  }

  InfoSize = sizeof (EFI_FILE_INFO) + 512;
  Info     = AllocateZeroPool (InfoSize);
  if (Info == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Cleanup;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    FreePool (Info);
    Info = AllocateZeroPool (InfoSize);
    if (Info == NULL) {
      Status = EFI_OUT_OF_RESOURCES;
      goto Cleanup;
    }

    Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  }

  if (EFI_ERROR (Status)) {
    goto Cleanup;
  }

  if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) {
    Status = EFI_INVALID_PARAMETER;
    goto Cleanup;
  }

  if (Info->FileSize > MaxBytes) {
    Status = EFI_BUFFER_TOO_SMALL;
    goto Cleanup;
  }

  ReadSize = (UINTN)Info->FileSize;
  Buf      = AllocateZeroPool (ReadSize + 1);
  if (Buf == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Cleanup;
  }

  if (ReadSize > 0) {
    Status = File->Read (File, &ReadSize, Buf);
    if (EFI_ERROR (Status)) {
      FreePool (Buf);
      goto Cleanup;
    }
  }

  ((UINT8 *)Buf)[ReadSize] = '\0';
  *OutBuffer               = Buf;
  *OutSize                 = ReadSize;
  Status                   = EFI_SUCCESS;

Cleanup:
  if (Info != NULL) {
    FreePool (Info);
  }

  if (File != NULL) {
    File->Close (File);
  }

  if (Root != NULL) {
    Root->Close (Root);
  }

  return Status;
}

STATIC
EFI_STATUS
EnsureParentDirectories (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CONST CHAR16       *Path
  )
{
  CHAR16             *Copy;
  UINTN              Len;
  UINTN              Idx;
  EFI_FILE_PROTOCOL  *Dir;
  EFI_STATUS         Status;

  Len  = StrLen (Path);
  Copy = AllocateZeroPool ((Len + 1) * sizeof (CHAR16));
  if (Copy == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (Copy, Path, (Len + 1) * sizeof (CHAR16));

  for (Idx = 0; Idx < Len; Idx++) {
    if ((Copy[Idx] == L'\\') && (Idx > 0)) {
      Copy[Idx] = L'\0';
      Status    = Root->Open (
                          Root,
                          &Dir,
                          Copy,
                          EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                          EFI_FILE_DIRECTORY
                          );
      if (EFI_ERROR (Status)) {
        FreePool (Copy);
        return Status;
      }

      Dir->Close (Dir);
      Copy[Idx] = L'\\';
    }
  }

  FreePool (Copy);
  return EFI_SUCCESS;
}

EFI_STATUS
AgentWriteFileToEsp (
  IN CONST CHAR16  *Path,
  IN CONST VOID    *Buffer,
  IN UINTN         Size
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *Root;
  EFI_FILE_PROTOCOL  *File;
  UINTN              WriteSize;

  if ((Path == NULL) || ((Buffer == NULL) && (Size > 0))) {
    return EFI_INVALID_PARAMETER;
  }

  Root = NULL;
  File = NULL;

  Status = AgentOpenEspRoot (&Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  EnsureParentDirectories (Root, Path);

  Status = Root->Open (
                   Root,
                   &File,
                   (CHAR16 *)Path,
                   EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                   0
                   );
  if (EFI_ERROR (Status) || (File == NULL)) {
    goto Cleanup;
  }

  File->SetPosition (File, 0);

  WriteSize = Size;
  if (WriteSize > 0) {
    Status = File->Write (File, &WriteSize, (VOID *)Buffer);
    if (EFI_ERROR (Status)) {
      goto Cleanup;
    }
  }

  {
    UINTN          InfoSize = 0;
    EFI_FILE_INFO  *Info    = NULL;
    EFI_STATUS     InfoSt;

    InfoSt = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, NULL);
    if ((InfoSt == EFI_BUFFER_TOO_SMALL) && (InfoSize > 0)) {
      Info = AllocateZeroPool (InfoSize);
      if (Info != NULL) {
        InfoSt = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
        if (!EFI_ERROR (InfoSt) && (Info->FileSize > (UINT64)Size)) {
          Info->FileSize = (UINT64)Size;
          File->SetInfo (File, &gEfiFileInfoGuid, InfoSize, Info);
        }

        FreePool (Info);
      }
    }
  }

  File->Flush (File);
  Status = EFI_SUCCESS;

Cleanup:
  if (File != NULL) {
    File->Close (File);
  }

  if (Root != NULL) {
    Root->Close (Root);
  }

  return Status;
}

EFI_STATUS
AgentAppendFileToEsp (
  IN CONST CHAR16  *Path,
  IN CONST VOID    *Buffer,
  IN UINTN         Size,
  IN UINTN         MaxBytesTrim
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *Root;
  EFI_FILE_PROTOCOL  *File;
  UINT64             Pos;
  UINTN              WriteSize;

  if ((Path == NULL) || ((Buffer == NULL) && (Size > 0))) {
    return EFI_INVALID_PARAMETER;
  }

  Root = NULL;
  File = NULL;
  Pos  = 0;

  Status = AgentOpenEspRoot (&Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  EnsureParentDirectories (Root, Path);

  Status = Root->Open (
                   Root,
                   &File,
                   (CHAR16 *)Path,
                   EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                   0
                   );
  if (EFI_ERROR (Status) || (File == NULL)) {
    goto Cleanup;
  }

  Status = File->SetPosition (File, 0xFFFFFFFFFFFFFFFFULL);
  if (!EFI_ERROR (Status)) {
    (VOID)File->GetPosition (File, &Pos);
  }

  if ((MaxBytesTrim > 0) && (Pos >= (UINT64)MaxBytesTrim)) {
    VOID   *OldBuf = NULL;
    UINTN  OldLen  = 0;
    UINTN  KeepLen = 32768U;

    File->Close (File);
    Root->Close (Root);
    File = NULL;
    Root = NULL;

    if (!EFI_ERROR (AgentReadFileFromEsp (Path, MaxBytesTrim + 65536U, &OldBuf, &OldLen)) && (OldBuf != NULL)) {
      if (OldLen > KeepLen) {
        (VOID)AgentWriteFileToEsp (Path, (CONST UINT8 *)OldBuf + (OldLen - KeepLen), KeepLen);
      } else {
        (VOID)AgentWriteFileToEsp (Path, OldBuf, OldLen);
      }

      FreePool (OldBuf);
    } else {
      (VOID)AgentWriteFileToEsp (Path, "", 0);
    }

    Status = AgentOpenEspRoot (&Root);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Status = Root->Open (
                     Root,
                     &File,
                     (CHAR16 *)Path,
                     EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                     0
                     );
    if (EFI_ERROR (Status) || (File == NULL)) {
      goto Cleanup;
    }

    (VOID)File->SetPosition (File, 0xFFFFFFFFFFFFFFFFULL);
  }

  WriteSize = Size;
  if (WriteSize > 0) {
    Status = File->Write (File, &WriteSize, (VOID *)Buffer);
    if (EFI_ERROR (Status)) {
      goto Cleanup;
    }
  }

  (VOID)File->Flush (File);
  Status = EFI_SUCCESS;

Cleanup:
  if (File != NULL) {
    File->Close (File);
  }

  if (Root != NULL) {
    Root->Close (Root);
  }

  return Status;
}

STATIC UINT32   mRunLogSeq = 0;
STATIC BOOLEAN  mInRunLog  = FALSE;

STATIC
VOID
FormatRunLogTimestamp (
  OUT CHAR8  *Out,
  IN  UINTN  OutSz
  )
{
  EFI_TIME  Now;

  ZeroMem (&Now, sizeof (Now));
  if (!EFI_ERROR (gRT->GetTime (&Now, NULL)) && (Now.Year > 0)) {
    AsciiSPrint (
      Out,
      OutSz,
      "%04u-%02u-%02u %02u:%02u:%02u",
      (UINT32)Now.Year,
      (UINT32)Now.Month,
      (UINT32)Now.Day,
      (UINT32)Now.Hour,
      (UINT32)Now.Minute,
      (UINT32)Now.Second
      );
  } else {
    AsciiSPrint (Out, OutSz, "0000-00-00 00:00:00");
  }
}

VOID
AgentRuntimeLogInit (
  IN CONST CHAR8  *Banner
  )
{
  CHAR8  Line[256];
  UINTN  Len;

  if (mInRunLog) {
    return;
  }

  mInRunLog  = TRUE;
  mRunLogSeq = 0;
  Len = AsciiSPrint (
          Line,
          sizeof (Line),
          "\r\n========== START %a (UEFI %u.%u) ==========\r\n",
          (Banner != NULL) ? Banner : "UefiAiAgent",
          (UINT32)(gST->Hdr.Revision >> 16),
          (UINT32)(gST->Hdr.Revision & 0xFFFFU)
          );
  DEBUG ((DEBUG_INFO, "%a", Line));
  (VOID)AgentAppendFileToEsp (AGENT_RUNTIME_LOG_PATH, Line, Len, AGENT_RUNTIME_LOG_MAX_BYTES);
  mInRunLog = FALSE;
}

VOID
EFIAPI
AgentRuntimeLog (
  IN CONST CHAR8  *Tag,
  IN CONST CHAR8  *Format,
  ...
  )
{
  VA_LIST  Marker;
  CHAR8    Ts[32];
  CHAR8    Msg[768];
  CHAR8    Line[1024];
  UINTN    Len;

  if (mInRunLog || (Format == NULL)) {
    return;
  }

  mInRunLog = TRUE;
  mRunLogSeq++;
  FormatRunLogTimestamp (Ts, sizeof (Ts));

  VA_START (Marker, Format);
  AsciiVSPrint (Msg, sizeof (Msg), Format, Marker);
  VA_END (Marker);

  Len = AsciiSPrint (
          Line,
          sizeof (Line),
          "[#%u %a] [%a] %a\r\n",
          mRunLogSeq,
          Ts,
          (Tag != NULL) ? Tag : "LOG",
          Msg
          );
  DEBUG ((DEBUG_INFO, "%a", Line));
  (VOID)AgentAppendFileToEsp (AGENT_RUNTIME_LOG_PATH, Line, Len, AGENT_RUNTIME_LOG_MAX_BYTES);
  mInRunLog = FALSE;
}

VOID
AgentRuntimeLogBlock (
  IN CONST CHAR8  *Tag,
  IN CONST CHAR8  *Label,
  IN CONST CHAR8  *Text,
  IN UINTN        MaxLen
  )
{
  CHAR8         Ts[32];
  UINTN         TotalLen;
  UINTN         LogLen;
  AGENT_STRBUF  Buf;

  if (mInRunLog) {
    return;
  }

  mInRunLog = TRUE;
  mRunLogSeq++;
  FormatRunLogTimestamp (Ts, sizeof (Ts));

  TotalLen = (Text != NULL) ? AsciiStrLen (Text) : 0;
  LogLen   = (TotalLen > MaxLen) ? MaxLen : TotalLen;

  if (!EFI_ERROR (AgentStrBufInit (&Buf, LogLen + 256U))) {
    AgentStrBufAppendFmt (
      &Buf,
      "[#%u %a] [%a] --- BEGIN %a (len=%u, logged=%u) ---\r\n",
      mRunLogSeq,
      Ts,
      (Tag != NULL) ? Tag : "BLK",
      (Label != NULL) ? Label : "text",
      (UINT32)TotalLen,
      (UINT32)LogLen
      );
    if ((Text != NULL) && (LogLen > 0)) {
      AgentStrBufAppendLen (&Buf, Text, LogLen);
    }

    AgentStrBufAppendFmt (
      &Buf,
      "\r\n--- END %a ---\r\n",
      (Label != NULL) ? Label : "text"
      );
    (VOID)AgentAppendFileToEsp (AGENT_RUNTIME_LOG_PATH, Buf.Data, Buf.Length, AGENT_RUNTIME_LOG_MAX_BYTES);
    AgentStrBufFree (&Buf);
  }

  mInRunLog = FALSE;
}
