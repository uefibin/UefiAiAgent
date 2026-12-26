/** @file
  UEFI VFS/memory/FS shim, libc adapter, and AgentTccCompile() entry point
  for embedded TinyCC (X86_64 PE32+/UEFI).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTcc.h"
#include <Guid/FileInfo.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/SimpleFileSystem.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <ctype.h>

#ifndef EMFILE
#define EMFILE  24
#endif

#ifndef EINVAL
#define EINVAL  22
#endif

#ifndef ENOMEM
#define ENOMEM  12
#endif

#ifndef ENOENT
#define ENOENT  2
#endif

typedef intptr_t  ssize_t;

#include "src/libtcc.h"

/* From TccBuiltinHeaders.c */
CONST CHAR8 *TccBuiltinFindHeader (IN CONST CHAR8 *RelName);
extern CONST CHAR8  gTccUefiCrtCommon[];
extern CONST CHAR8  gTccEntryEfiMain[];
extern CONST CHAR8  gTccEntryEfiMainLower[];
extern CONST CHAR8  gTccEntryMain[];

/* From TccCoreUnit.c */
int tcc_uefi_has_defined_sym (TCCState *s, const char *name);

/* =========================================================================
 * Virtual file & memory stream layer
 * ========================================================================= */

#define TCC_UEFI_MAX_FDS   16
#define TCC_UEFI_MAX_PATH  260
#define TCC_OUT_MEM_PATH   "mem://out.efi"

typedef struct _TCC_UEFI_FILE {
  BOOLEAN  InUse;
  BOOLEAN  IsStdStream;
  BOOLEAN  Writable;
  BOOLEAN  IsMemOut;
  BOOLEAN  OwnsData;
  BOOLEAN  Eof;
  BOOLEAN  Err;
  int      UngetCh;
  UINT8    *Data;
  UINTN    Size;
  UINTN    Cap;
  UINTN    Pos;
  CHAR8    Path[TCC_UEFI_MAX_PATH];
} TCC_UEFI_FILE;

STATIC TCC_UEFI_FILE  mStdinObj  = { TRUE, TRUE, FALSE, FALSE, FALSE, TRUE,  FALSE, -1, NULL, 0, 0, 0, "stdin" };
STATIC TCC_UEFI_FILE  mStdoutObj = { TRUE, TRUE, TRUE,  FALSE, FALSE, FALSE, FALSE, -1, NULL, 0, 0, 0, "stdout" };
STATIC TCC_UEFI_FILE  mStderrObj = { TRUE, TRUE, TRUE,  FALSE, FALSE, FALSE, FALSE, -1, NULL, 0, 0, 0, "stderr" };

TCC_UEFI_FILE  *tcc_uefi_stdin  = &mStdinObj;
TCC_UEFI_FILE  *tcc_uefi_stdout = &mStdoutObj;
TCC_UEFI_FILE  *tcc_uefi_stderr = &mStderrObj;

STATIC TCC_UEFI_FILE  mFdTable[TCC_UEFI_MAX_FDS];

/* Active compilation context (guarded by mTccBusy) */
STATIC BOOLEAN                   mTccBusy      = FALSE;
STATIC AGENT_STRBUF              *mActiveDiag  = NULL;
STATIC UINT8                     *mMemOutBuf   = NULL;
STATIC UINTN                     mMemOutSize   = 0;
STATIC BASE_LIBRARY_JUMP_BUFFER  mAbortJmp;
STATIC BOOLEAN                   mAbortArmed   = FALSE;
STATIC CHAR8                     mAbortMsg[160];

STATIC
VOID
AppendDiag (
  IN CONST CHAR8  *Text
  )
{
  if ((mActiveDiag == NULL) || (Text == NULL) || (*Text == '\0')) {
    return;
  }

  if (mActiveDiag->Length < 16384U) {
    AgentStrBufAppend (mActiveDiag, Text);
  }
}

STATIC
VOID
AppendDiagLen (
  IN CONST CHAR8  *Text,
  IN UINTN        Len
  )
{
  if ((mActiveDiag == NULL) || (Text == NULL) || (Len == 0)) {
    return;
  }

  if (mActiveDiag->Length < 16384U) {
    UINTN  Room = 16384U - mActiveDiag->Length;
    AgentStrBufAppendLen (mActiveDiag, Text, (Len < Room) ? Len : Room);
  }
}

STATIC
BOOLEAN
StartsWithCi (
  IN CONST CHAR8  *Str,
  IN CONST CHAR8  *Prefix
  )
{
  while (*Prefix != '\0') {
    CHAR8  A = *Str++;
    CHAR8  B = *Prefix++;
    if ((A >= 'A') && (A <= 'Z')) A = (CHAR8)(A + ('a' - 'A'));
    if ((B >= 'A') && (B <= 'Z')) B = (CHAR8)(B + ('a' - 'A'));
    if (A != B) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
BOOLEAN
ParseFsPath (
  IN  CONST CHAR8  *RawPath,
  OUT INTN         *OutVolIdx,
  OUT CHAR16       **OutPath16
  )
{
  CONST CHAR8  *P = RawPath;
  CHAR8        Norm[TCC_UEFI_MAX_PATH];
  UINTN        Len = 0;

  *OutVolIdx = -1;
  *OutPath16 = NULL;
  if ((RawPath == NULL) || (*RawPath == '\0')) {
    return FALSE;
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
      *OutVolIdx = Vol;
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
      CHAR8  Ch = (*P == '/') ? '\\' : *P;
      if ((Ch == '\\') && (Len > 0) && (Norm[Len - 1] == '\\')) {
        P++;
        continue;
      }

      Norm[Len++] = Ch;
      P++;
    }
  }

  Norm[Len] = '\0';
  if (AsciiStrStr (Norm, "..") != NULL) {
    return FALSE;
  }

  return !EFI_ERROR (AgentUtf8ToUcs2 (Norm, OutPath16)) && (*OutPath16 != NULL);
}

STATIC
EFI_STATUS
OpenVolRoot (
  IN  INTN               VolIdx,
  OUT EFI_FILE_PROTOCOL  **OutRoot
  )
{
  EFI_HANDLE                       *Handles = NULL;
  UINTN                            Count    = 0;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs      = NULL;
  EFI_STATUS                       Status;

  *OutRoot = NULL;
  if (VolIdx < 0) {
    return AgentOpenEspRoot (OutRoot);
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL) || ((UINTN)VolIdx >= Count)) {
    if (Handles != NULL) FreePool (Handles);
    return EFI_NOT_FOUND;
  }

  Status = gBS->HandleProtocol (Handles[(UINTN)VolIdx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
  FreePool (Handles);
  if (EFI_ERROR (Status) || (Fs == NULL)) {
    return EFI_NOT_FOUND;
  }

  return Fs->OpenVolume (Fs, OutRoot);
}

STATIC
EFI_STATUS
ReadFsFileAll (
  IN  CONST CHAR8  *Path,
  OUT UINT8        **OutBuf,
  OUT UINTN        *OutSize
  )
{
  INTN               VolIdx = -1;
  CHAR16             *Path16 = NULL;
  EFI_FILE_PROTOCOL  *Root   = NULL;
  EFI_FILE_PROTOCOL  *File   = NULL;
  EFI_FILE_INFO      *Info   = NULL;
  UINTN              InfoSz  = 0;
  UINT8              *Buf    = NULL;
  UINTN              Size    = 0;
  EFI_STATUS         Status;

  *OutBuf  = NULL;
  *OutSize = 0;

  if (!ParseFsPath (Path, &VolIdx, &Path16)) {
    return EFI_INVALID_PARAMETER;
  }

  Status = OpenVolRoot (VolIdx, &Root);
  if (EFI_ERROR (Status) || (Root == NULL)) {
    FreePool (Path16);
    return Status;
  }

  Status = Root->Open (Root, &File, Path16, EFI_FILE_MODE_READ, 0);
  FreePool (Path16);
  if (EFI_ERROR (Status) || (File == NULL)) {
    Root->Close (Root);
    return Status;
  }

  InfoSz = 0;
  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSz, NULL);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    File->Close (File);
    Root->Close (Root);
    return EFI_DEVICE_ERROR;
  }

  Info = AllocateZeroPool (InfoSz);
  if (Info == NULL) {
    File->Close (File);
    Root->Close (Root);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSz, Info);
  if (EFI_ERROR (Status) || ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) || (Info->FileSize > (2U * 1024U * 1024U))) {
    FreePool (Info);
    File->Close (File);
    Root->Close (Root);
    return EFI_ERROR (Status) ? Status : EFI_UNSUPPORTED;
  }

  Size = (UINTN)Info->FileSize;
  FreePool (Info);
  Buf = AllocatePool (Size + 1U);
  if (Buf == NULL) {
    File->Close (File);
    Root->Close (Root);
    return EFI_OUT_OF_RESOURCES;
  }

  if (Size > 0) {
    UINTN  ReadSz = Size;
    Status = File->Read (File, &ReadSz, Buf);
    if (EFI_ERROR (Status)) {
      FreePool (Buf);
      File->Close (File);
      Root->Close (Root);
      return Status;
    }

    Size = ReadSz;
  }

  Buf[Size] = 0;
  File->Close (File);
  Root->Close (Root);
  *OutBuf  = Buf;
  *OutSize = Size;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
WriteFsFileAll (
  IN CONST CHAR8  *Path,
  IN CONST UINT8  *Data,
  IN UINTN        Size
  )
{
  INTN               VolIdx = -1;
  CHAR16             *Path16 = NULL;
  EFI_FILE_PROTOCOL  *Root   = NULL;
  EFI_FILE_PROTOCOL  *File   = NULL;
  CHAR16             *Scan;
  EFI_STATUS         Status;

  if (!ParseFsPath (Path, &VolIdx, &Path16)) {
    return EFI_INVALID_PARAMETER;
  }

  Status = OpenVolRoot (VolIdx, &Root);
  if (EFI_ERROR (Status) || (Root == NULL)) {
    FreePool (Path16);
    return Status;
  }

  /* Create parent directories if needed */
  for (Scan = Path16; *Scan != L'\0'; Scan++) {
    if ((*Scan == L'\\') && (Scan != Path16)) {
      EFI_FILE_PROTOCOL  *Dir = NULL;
      *Scan = L'\0';
      if (!EFI_ERROR (Root->Open (Root, &Dir, Path16, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_DIRECTORY)) &&
          (Dir != NULL))
      {
        Dir->Close (Dir);
      }

      *Scan = L'\\';
    }
  }

  /* Delete existing file first to truncate cleanly */
  if (!EFI_ERROR (Root->Open (Root, &File, Path16, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0)) && (File != NULL)) {
    File->Delete (File);
    File = NULL;
  }

  Status = Root->Open (Root, &File, Path16, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
  FreePool (Path16);
  if (EFI_ERROR (Status) || (File == NULL)) {
    Root->Close (Root);
    return Status;
  }

  if (Size > 0) {
    UINTN  WriteSz = Size;
    Status = File->Write (File, &WriteSz, (VOID *)Data);
    if (!EFI_ERROR (Status) && (WriteSz != Size)) {
      Status = EFI_DEVICE_ERROR;
    }
  }

  File->Flush (File);
  File->Close (File);
  Root->Close (Root);
  return Status;
}

STATIC
BOOLEAN
TryOpenBuiltinInclude (
  IN  CONST CHAR8  *Path,
  OUT CONST CHAR8  **OutContent
  )
{
  CONST CHAR8  *Rel = NULL;

  *OutContent = NULL;
  if (Path == NULL) {
    return FALSE;
  }

  if (StartsWithCi (Path, "/uefi/include/")) {
    Rel = Path + 14;
  } else if (StartsWithCi (Path, "\\uefi\\include\\")) {
    Rel = Path + 14;
  }

  if (Rel != NULL) {
    *OutContent = TccBuiltinFindHeader (Rel);
    if (*OutContent != NULL) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
TCC_UEFI_FILE *
AllocFdSlot (
  VOID
  )
{
  UINTN  Idx;

  for (Idx = 0; Idx < TCC_UEFI_MAX_FDS; Idx++) {
    if (!mFdTable[Idx].InUse) {
      ZeroMem (&mFdTable[Idx], sizeof (mFdTable[Idx]));
      mFdTable[Idx].InUse   = TRUE;
      mFdTable[Idx].UngetCh = -1;
      return &mFdTable[Idx];
    }
  }

  return NULL;
}

STATIC
INTN
FdSlotIndex (
  IN TCC_UEFI_FILE  *Fp
  )
{
  if ((Fp == NULL) || Fp->IsStdStream) {
    return -1;
  }

  if ((Fp >= &mFdTable[0]) && (Fp < &mFdTable[TCC_UEFI_MAX_FDS])) {
    return (INTN)(Fp - &mFdTable[0]) + 3;
  }

  return -1;
}

STATIC
VOID
CopyPathTrunc (
  OUT CHAR8        *Dst,
  IN  UINTN        DstSize,
  IN  CONST CHAR8  *Src
  )
{
  UINTN  Len = (Src != NULL) ? AsciiStrLen (Src) : 0;

  if (Len >= DstSize) {
    Len = DstSize - 1U;
  }

  if (Len > 0) {
    CopyMem (Dst, Src, Len);
  }

  Dst[Len] = '\0';
}

TCC_UEFI_FILE *
tcc_uefi_fopen (
  const char  *path,
  const char  *mode
  )
{
  BOOLEAN        WriteMode;
  TCC_UEFI_FILE  *Fp;
  CONST CHAR8    *Builtin = NULL;
  UINT8          *Buf     = NULL;
  UINTN          Size     = 0;

  if ((path == NULL) || (mode == NULL)) {
    errno = EINVAL;
    return NULL;
  }

  WriteMode = (strchr (mode, 'w') != NULL) || (strchr (mode, '+') != NULL) || (strchr (mode, 'a') != NULL);

  if (WriteMode) {
    Fp = AllocFdSlot ();
    if (Fp == NULL) {
      errno = EMFILE;
      return NULL;
    }

    Fp->Writable = TRUE;
    Fp->OwnsData = TRUE;
    Fp->Cap      = 4096U;
    Fp->Data     = AllocateZeroPool (Fp->Cap);
    if (Fp->Data == NULL) {
      Fp->InUse = FALSE;
      errno = ENOMEM;
      return NULL;
    }

    Fp->IsMemOut = StartsWithCi (path, "mem://");
    CopyPathTrunc (Fp->Path, sizeof (Fp->Path), path);
    return Fp;
  }

  /* Read mode: check built-in virtual headers first */
  if (TryOpenBuiltinInclude (path, &Builtin)) {
    Fp = AllocFdSlot ();
    if (Fp == NULL) {
      errno = EMFILE;
      return NULL;
    }

    Fp->Data     = (UINT8 *)Builtin;
    Fp->Size     = AsciiStrLen (Builtin);
    Fp->Cap      = Fp->Size;
    Fp->OwnsData = FALSE;
    CopyPathTrunc (Fp->Path, sizeof (Fp->Path), path);
    return Fp;
  }

  /* Fallback for /uefi/include/<name> -> \EFI\AiAgent\include\<name> */
  if (StartsWithCi (path, "/uefi/include/") || StartsWithCi (path, "\\uefi\\include\\")) {
    CHAR8  AltPath[TCC_UEFI_MAX_PATH];
    AsciiSPrint (AltPath, sizeof (AltPath), "\\EFI\\AiAgent\\include\\%a", path + 14);
    if (!EFI_ERROR (ReadFsFileAll (AltPath, &Buf, &Size))) {
      Fp = AllocFdSlot ();
      if (Fp == NULL) {
        FreePool (Buf);
        errno = EMFILE;
        return NULL;
      }

      Fp->Data     = Buf;
      Fp->Size     = Size;
      Fp->Cap      = Size + 1U;
      Fp->OwnsData = TRUE;
      CopyPathTrunc (Fp->Path, sizeof (Fp->Path), AltPath);
      return Fp;
    }

    errno = ENOENT;
    return NULL;
  }

  if (EFI_ERROR (ReadFsFileAll (path, &Buf, &Size))) {
    errno = ENOENT;
    return NULL;
  }

  Fp = AllocFdSlot ();
  if (Fp == NULL) {
    FreePool (Buf);
    errno = EMFILE;
    return NULL;
  }

  Fp->Data     = Buf;
  Fp->Size     = Size;
  Fp->Cap      = Size + 1U;
  Fp->OwnsData = TRUE;
  CopyPathTrunc (Fp->Path, sizeof (Fp->Path), path);
  return Fp;
}

int
tcc_uefi_open (
  const char  *pathname,
  int         flags,
  ...
  )
{
  CONST CHAR8    *Mode = ((flags & 3) != 0) ? "wb" : "rb";
  TCC_UEFI_FILE  *Fp   = tcc_uefi_fopen (pathname, Mode);
  INTN           Fd;

  if (Fp == NULL) {
    return -1;
  }

  Fd = FdSlotIndex (Fp);
  return (int)Fd;
}

TCC_UEFI_FILE *
tcc_uefi_fdopen (
  int         fd,
  const char  *mode
  )
{
  (void)mode;
  if ((fd >= 3) && (fd < 3 + TCC_UEFI_MAX_FDS)) {
    TCC_UEFI_FILE  *Fp = &mFdTable[fd - 3];
    return Fp->InUse ? Fp : NULL;
  }

  return NULL;
}

int
tcc_uefi_fclose (
  TCC_UEFI_FILE  *fp
  )
{
  int  Rc = 0;

  if ((fp == NULL) || fp->IsStdStream || !fp->InUse) {
    return 0;
  }

  if (fp->Writable) {
    if (fp->IsMemOut) {
      if (mMemOutBuf != NULL) {
        FreePool (mMemOutBuf);
        mMemOutBuf  = NULL;
        mMemOutSize = 0;
      }

      if (fp->Size > 0) {
        mMemOutBuf = AllocatePool (fp->Size);
        if (mMemOutBuf != NULL) {
          CopyMem (mMemOutBuf, fp->Data, fp->Size);
          mMemOutSize = fp->Size;
        } else {
          Rc = -1;
        }
      }
    } else if (fp->Path[0] != '\0') {
      if (EFI_ERROR (WriteFsFileAll (fp->Path, fp->Data, fp->Size))) {
        Rc = -1;
      }
    }
  }

  if (fp->OwnsData && (fp->Data != NULL)) {
    FreePool (fp->Data);
  }

  ZeroMem (fp, sizeof (*fp));
  return Rc;
}

int
tcc_uefi_close (
  int  fd
  )
{
  if ((fd >= 3) && (fd < 3 + TCC_UEFI_MAX_FDS)) {
    return tcc_uefi_fclose (&mFdTable[fd - 3]);
  }

  return 0;
}

size_t
tcc_uefi_fread (
  void           *ptr,
  size_t         size,
  size_t         nmemb,
  TCC_UEFI_FILE  *fp
  )
{
  size_t  Want = size * nmemb;
  size_t  Avail;
  size_t  Got  = 0;
  UINT8   *Out = (UINT8 *)ptr;

  if ((fp == NULL) || fp->IsStdStream || !fp->InUse || (Want == 0) || (ptr == NULL)) {
    return 0;
  }

  if (fp->UngetCh >= 0) {
    *Out++ = (UINT8)fp->UngetCh;
    fp->UngetCh = -1;
    Want--;
    Got = 1;
  }

  if (fp->Pos >= fp->Size) {
    fp->Eof = TRUE;
    return Got / size;
  }

  Avail = (size_t)(fp->Size - fp->Pos);
  if (Want > Avail) {
    Want    = Avail;
    fp->Eof = TRUE;
  }

  if (Want > 0) {
    CopyMem (Out, fp->Data + fp->Pos, Want);
    fp->Pos += (UINTN)Want;
    Got     += Want;
  }

  return Got / size;
}

ssize_t
tcc_uefi_read (
  int     fd,
  void    *buf,
  size_t  count
  )
{
  if ((fd >= 3) && (fd < 3 + TCC_UEFI_MAX_FDS) && mFdTable[fd - 3].InUse) {
    return (ssize_t)tcc_uefi_fread (buf, 1, count, &mFdTable[fd - 3]);
  }

  return -1;
}

STATIC
BOOLEAN
EnsureCap (
  IN OUT TCC_UEFI_FILE  *Fp,
  IN     UINTN          Need
  )
{
  UINTN  NewCap;
  UINT8  *NewBuf;

  if (Need <= Fp->Cap) {
    return TRUE;
  }

  NewCap = (Fp->Cap > 0) ? Fp->Cap : 4096U;
  while (NewCap < Need) {
    if (NewCap > (8U * 1024U * 1024U)) {
      return FALSE;
    }

    NewCap *= 2U;
  }

  NewBuf = AllocateZeroPool (NewCap);
  if (NewBuf == NULL) {
    return FALSE;
  }

  if ((Fp->Data != NULL) && (Fp->Size > 0)) {
    CopyMem (NewBuf, Fp->Data, Fp->Size);
  }

  if (Fp->OwnsData && (Fp->Data != NULL)) {
    FreePool (Fp->Data);
  }

  Fp->Data     = NewBuf;
  Fp->Cap      = NewCap;
  Fp->OwnsData = TRUE;
  return TRUE;
}

size_t
tcc_uefi_fwrite (
  const void     *ptr,
  size_t         size,
  size_t         nmemb,
  TCC_UEFI_FILE  *fp
  )
{
  size_t  Total = size * nmemb;

  if ((fp == NULL) || (ptr == NULL) || (Total == 0)) {
    return 0;
  }

  if (fp->IsStdStream) {
    AppendDiagLen ((CONST CHAR8 *)ptr, (UINTN)Total);
    return nmemb;
  }

  if (!fp->InUse || !fp->Writable) {
    fp->Err = TRUE;
    return 0;
  }

  if (!EnsureCap (fp, fp->Pos + (UINTN)Total)) {
    fp->Err = TRUE;
    return 0;
  }

  CopyMem (fp->Data + fp->Pos, ptr, Total);
  fp->Pos += (UINTN)Total;
  if (fp->Pos > fp->Size) {
    fp->Size = fp->Pos;
  }

  return nmemb;
}

ssize_t
tcc_uefi_write (
  int         fd,
  const void  *buf,
  size_t      count
  )
{
  if ((fd == 1) || (fd == 2)) {
    AppendDiagLen ((CONST CHAR8 *)buf, (UINTN)count);
    return (ssize_t)count;
  }

  if ((fd >= 3) && (fd < 3 + TCC_UEFI_MAX_FDS) && mFdTable[fd - 3].InUse) {
    return (ssize_t)tcc_uefi_fwrite (buf, 1, count, &mFdTable[fd - 3]);
  }

  return -1;
}

int
tcc_uefi_fseek (
  TCC_UEFI_FILE  *fp,
  long           offset,
  int            whence
  )
{
  INTN  Target = 0;

  if ((fp == NULL) || fp->IsStdStream || !fp->InUse) {
    return -1;
  }

  if (whence == 0) {
    Target = (INTN)offset;
  } else if (whence == 1) {
    Target = (INTN)fp->Pos + (INTN)offset;
  } else if (whence == 2) {
    Target = (INTN)fp->Size + (INTN)offset;
  } else {
    return -1;
  }

  if (Target < 0) {
    return -1;
  }

  if (fp->Writable && ((UINTN)Target > fp->Size)) {
    if (!EnsureCap (fp, (UINTN)Target)) {
      return -1;
    }

    fp->Size = (UINTN)Target;
  }

  fp->Pos     = (UINTN)Target;
  fp->UngetCh = -1;
  fp->Eof     = FALSE;
  return 0;
}

long
tcc_uefi_lseek (
  int   fd,
  long  offset,
  int   whence
  )
{
  if ((fd >= 3) && (fd < 3 + TCC_UEFI_MAX_FDS) && mFdTable[fd - 3].InUse) {
    if (tcc_uefi_fseek (&mFdTable[fd - 3], offset, whence) == 0) {
      return (long)mFdTable[fd - 3].Pos;
    }
  }

  return -1;
}

long
tcc_uefi_ftell (
  TCC_UEFI_FILE  *fp
  )
{
  if ((fp == NULL) || fp->IsStdStream || !fp->InUse) {
    return -1;
  }

  return (long)fp->Pos;
}

int
tcc_uefi_fflush (
  TCC_UEFI_FILE  *fp
  )
{
  (void)fp;
  return 0;
}

int
tcc_uefi_vsnprintf (
  char        *str,
  size_t      size,
  const char  *fmt,
  va_list     ap
  )
{
  return vsnprintf (str, size, fmt, ap);
}

int
tcc_uefi_snprintf (
  char        *str,
  size_t      size,
  const char  *fmt,
  ...
  )
{
  va_list  ap;
  int      r;

  va_start (ap, fmt);
  r = vsnprintf (str, size, fmt, ap);
  va_end (ap);
  return r;
}

int
tcc_uefi_sprintf (
  char        *str,
  const char  *fmt,
  ...
  )
{
  va_list  ap;
  int      r;

  va_start (ap, fmt);
  r = vsnprintf (str, 1024U, fmt, ap);
  va_end (ap);
  return r;
}

int
tcc_uefi_vfprintf (
  TCC_UEFI_FILE  *fp,
  const char     *fmt,
  va_list        ap
  )
{
  char  Buf[1024];
  int   Len = vsnprintf (Buf, sizeof (Buf), fmt, ap);

  if (Len <= 0) {
    return Len;
  }

  if ((UINTN)Len >= sizeof (Buf)) {
    Len = (int)(sizeof (Buf) - 1U);
  }

  tcc_uefi_fwrite (Buf, 1, (size_t)Len, fp);
  return Len;
}

int
tcc_uefi_fprintf (
  TCC_UEFI_FILE  *fp,
  const char     *fmt,
  ...
  )
{
  va_list  ap;
  int      r;

  va_start (ap, fmt);
  r = tcc_uefi_vfprintf (fp, fmt, ap);
  va_end (ap);
  return r;
}

int
tcc_uefi_printf (
  const char  *fmt,
  ...
  )
{
  va_list  ap;
  int      r;

  va_start (ap, fmt);
  r = tcc_uefi_vfprintf (tcc_uefi_stdout, fmt, ap);
  va_end (ap);
  return r;
}

int
tcc_uefi_fputs (
  const char     *s,
  TCC_UEFI_FILE  *fp
  )
{
  if (s == NULL) {
    return 0;
  }

  return (int)tcc_uefi_fwrite (s, 1, strlen (s), fp);
}

int
tcc_uefi_puts (
  const char  *s
  )
{
  if (s != NULL) {
    AppendDiag (s);
  }

  AppendDiag ("\n");
  return 1;
}

int
tcc_uefi_fputc (
  int            c,
  TCC_UEFI_FILE  *fp
  )
{
  unsigned char  Ch = (unsigned char)c;
  tcc_uefi_fwrite (&Ch, 1, 1, fp);
  return c;
}

int
tcc_uefi_putchar (
  int  c
  )
{
  return tcc_uefi_fputc (c, tcc_uefi_stdout);
}

int
tcc_uefi_getc (
  TCC_UEFI_FILE  *fp
  )
{
  unsigned char  Ch;

  if (tcc_uefi_fread (&Ch, 1, 1, fp) == 1) {
    return (int)Ch;
  }

  return EOF;
}

int
tcc_uefi_fgetc (
  TCC_UEFI_FILE  *fp
  )
{
  return tcc_uefi_getc (fp);
}

int
tcc_uefi_ungetc (
  int            c,
  TCC_UEFI_FILE  *fp
  )
{
  if ((fp == NULL) || (c == EOF)) {
    return EOF;
  }

  fp->UngetCh = c & 0xFF;
  fp->Eof     = FALSE;
  return fp->UngetCh;
}

int
tcc_uefi_ferror (
  TCC_UEFI_FILE  *fp
  )
{
  return (fp != NULL && fp->Err) ? 1 : 0;
}

int
tcc_uefi_feof (
  TCC_UEFI_FILE  *fp
  )
{
  return (fp != NULL && fp->Eof) ? 1 : 0;
}

int
tcc_uefi_remove (
  const char  *path
  )
{
  (void)path;
  return 0;
}

int
tcc_uefi_unlink (
  const char  *pathname
  )
{
  (void)pathname;
  return 0;
}

int
tcc_uefi_chmod (
  const char  *path,
  int         mode
  )
{
  (void)path;
  (void)mode;
  return 0;
}

char *
tcc_uefi_getcwd (
  char    *buf,
  size_t  size
  )
{
  if ((buf != NULL) && (size >= 2)) {
    buf[0] = '\\';
    buf[1] = '\0';
    return buf;
  }

  return NULL;
}

char *
tcc_uefi_realpath (
  const char  *path,
  char        *resolved
  )
{
  size_t  Len;
  char    *Out;

  if (path == NULL) {
    return NULL;
  }

  Len = strlen (path);
  Out = (resolved != NULL) ? resolved : (char *)malloc (Len + 1U);
  if (Out == NULL) {
    return NULL;
  }

  CopyMem (Out, path, Len + 1U);
  return Out;
}

/* Non-recursive shellsort so UEFI's 128KB stack is never stressed */
void
tcc_uefi_qsort (
  void    *base,
  size_t  nmemb,
  size_t  size,
  int     (*compar)(const void *, const void *)
  )
{
  unsigned char  *b = (unsigned char *)base;
  unsigned char  *tmp;
  size_t         gap;

  if ((base == NULL) || (compar == NULL) || (nmemb < 2) || (size == 0)) {
    return;
  }

  tmp = (unsigned char *)malloc (size);
  if (tmp == NULL) {
    return;
  }

  for (gap = nmemb / 2; gap > 0; gap /= 2) {
    size_t  i;
    for (i = gap; i < nmemb; i++) {
      size_t  j = i;
      CopyMem (tmp, b + i * size, size);
      while ((j >= gap) && (compar (b + (j - gap) * size, tmp) > 0)) {
        CopyMem (b + j * size, b + (j - gap) * size, size);
        j -= gap;
      }

      CopyMem (b + j * size, tmp, size);
    }
  }

  free (tmp);
}

long double
tcc_uefi_strtold (
  const char  *nptr,
  char        **endptr
  )
{
  return (long double)strtod (nptr, endptr);
}

double
tcc_uefi_ldexpl (
  double  x,
  int     exp
  )
{
  extern double ldexp (double, int);
  return ldexp (x, exp);
}

int
tcc_uefi_strcasecmp (
  const char  *a,
  const char  *b
  )
{
  return (int)AgentAsciiStriCmp (a, b);
}

int
tcc_uefi_strncasecmp (
  const char  *a,
  const char  *b,
  size_t      n
  )
{
  return (int)AgentAsciiStrniCmp (a, b, (UINTN)n);
}

char *
tcc_uefi_getenv (
  const char  *name
  )
{
  (void)name;
  return NULL;
}

int
tcc_uefi_gettimeofday (
  void  *tv,
  void  *tz
  )
{
  struct { long tv_sec; long tv_usec; }  *T = tv;
  EFI_TIME                               Now;

  (void)tz;
  if (T == NULL) {
    return 0;
  }

  ZeroMem (&Now, sizeof (Now));
  if (!EFI_ERROR (gRT->GetTime (&Now, NULL))) {
    T->tv_sec  = (long)(Now.Hour * 3600 + Now.Minute * 60 + Now.Second);
    T->tv_usec = (long)(Now.Nanosecond / 1000U);
  } else {
    T->tv_sec  = 0;
    T->tv_usec = 0;
  }

  return 0;
}

void
tcc_uefi_exit (
  int  status
  )
{
  if (mAbortArmed) {
    AsciiSPrint (mAbortMsg, sizeof (mAbortMsg), "TinyCC exited with status %d", status);
    mAbortArmed = FALSE;
    LongJump (&mAbortJmp, 1);
  }
}

void
tcc_uefi_abort (
  void
  )
{
  if (mAbortArmed) {
    AsciiSPrint (mAbortMsg, sizeof (mAbortMsg), "TinyCC internal abort");
    mAbortArmed = FALSE;
    LongJump (&mAbortJmp, 2);
  }
}

STATIC
void
OnTccError (
  void        *opaque,
  const char  *msg
  )
{
  (void)opaque;
  if (msg != NULL) {
    AppendDiag (msg);
    AppendDiag ("\n");
  }
}

/* =========================================================================
 * Public API
 * ========================================================================= */

STATIC
VOID
ExtractParentDir (
  IN  CONST CHAR8  *Path,
  OUT CHAR8        *OutDir,
  IN  UINTN        OutDirSize
  )
{
  INTN  LastSep = -1;
  INTN  Idx;

  OutDir[0] = '\0';
  if ((Path == NULL) || (*Path == '\0')) {
    return;
  }

  for (Idx = 0; Path[Idx] != '\0'; Idx++) {
    if ((Path[Idx] == '/') || (Path[Idx] == '\\')) {
      LastSep = Idx;
    }
  }

  if (LastSep > 0) {
    UINTN  Len = (UINTN)LastSep;
    if (Len >= OutDirSize) {
      Len = OutDirSize - 1U;
    }

    CopyMem (OutDir, Path, Len);
    OutDir[Len] = '\0';
  }
}

VOID
AgentTccFreeResult (
  IN OUT AGENT_TCC_RESULT  *Result
  )
{
  if (Result == NULL) {
    return;
  }

  if (Result->ImageData != NULL) {
    FreePool (Result->ImageData);
    Result->ImageData = NULL;
  }

  Result->ImageSize = 0;
  AgentStrBufFree (&Result->Diagnostics);
}

STATIC
UINT64
GetApproxTicksMs (
  VOID
  )
{
  EFI_TIME  Now;
  ZeroMem (&Now, sizeof (Now));
  if (EFI_ERROR (gRT->GetTime (&Now, NULL))) {
    return 0;
  }

  return (UINT64)Now.Day * 86400000ULL +
         (UINT64)Now.Hour * 3600000ULL +
         (UINT64)Now.Minute * 60000ULL +
         (UINT64)Now.Second * 1000ULL +
         (UINT64)(Now.Nanosecond / 1000000U);
}

EFI_STATUS
AgentTccCompile (
  IN  CONST AGENT_TCC_OPTIONS  *Options,
  OUT AGENT_TCC_RESULT         *Result
  )
{
  TCCState     *S       = NULL;
  CHAR8        *SrcBuf  = NULL;
  UINTN        SrcSize  = 0;
  BOOLEAN      OwnsSrc  = FALSE;
  CONST CHAR8  *Subsys;
  CHAR8        SubsysOpt[48];
  CHAR8        ParentDir[TCC_UEFI_MAX_PATH];
  UINT64       T0, T1;
  INTN         Rc       = -1;
  CONST CHAR8  *EntryChoice = "auto";
  CONST CHAR8  *ActualEntry = "_uefi_start";
  UINTN        Idx;

  if ((Options == NULL) || (Result == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Result, sizeof (*Result));
  if (EFI_ERROR (AgentStrBufInit (&Result->Diagnostics, 512))) {
    return EFI_OUT_OF_RESOURCES;
  }

  if (mTccBusy) {
    AgentStrBufAppend (&Result->Diagnostics, "Compiler is busy (re-entrant call rejected)\n");
    return EFI_NOT_READY;
  }

  /* Validate subsystem */
  Subsys = ((Options->Subsystem != NULL) && (Options->Subsystem[0] != '\0')) ? Options->Subsystem : "efiapp";
  if ((AgentAsciiStriCmp (Subsys, "efiapp") != 0) &&
      (AgentAsciiStriCmp (Subsys, "efiboot") != 0) &&
      (AgentAsciiStriCmp (Subsys, "efiruntime") != 0))
  {
    AgentStrBufAppendFmt (&Result->Diagnostics, "Invalid subsystem '%a' (use efiapp, efiboot, or efiruntime)\n", Subsys);
    return EFI_INVALID_PARAMETER;
  }

  AsciiSPrint (Result->Subsystem, sizeof (Result->Subsystem), "%a", Subsys);

  /* Load source code */
  if ((Options->Code != NULL) && (Options->Code[0] != '\0')) {
    SrcBuf  = (CHAR8 *)Options->Code;
    SrcSize = AsciiStrLen (Options->Code);
  } else if ((Options->SourcePath != NULL) && (Options->SourcePath[0] != '\0')) {
    UINT8  *FileData = NULL;
    if (EFI_ERROR (ReadFsFileAll (Options->SourcePath, &FileData, &SrcSize)) || (FileData == NULL)) {
      AgentStrBufAppendFmt (&Result->Diagnostics, "Failed to read source file '%a'\n", Options->SourcePath);
      return EFI_NOT_FOUND;
    }

    SrcBuf  = (CHAR8 *)FileData;
    OwnsSrc = TRUE;
  } else {
    AgentStrBufAppend (&Result->Diagnostics, "Missing 'code' or 'source_path'\n");
    return EFI_INVALID_PARAMETER;
  }

  if ((Options->EntrySymbol != NULL) && (Options->EntrySymbol[0] != '\0')) {
    EntryChoice = Options->EntrySymbol;
  }

  /* Reset global compiler state hooks */
  mTccBusy    = TRUE;
  mActiveDiag = &Result->Diagnostics;
  mAbortMsg[0] = '\0';
  if (mMemOutBuf != NULL) {
    FreePool (mMemOutBuf);
    mMemOutBuf  = NULL;
    mMemOutSize = 0;
  }

  T0 = GetApproxTicksMs ();
  mAbortArmed = TRUE;
  if (SetJump (&mAbortJmp) != 0) {
    mAbortArmed = FALSE;
    AppendDiag (mAbortMsg);
    AppendDiag ("\n");
    goto Cleanup;
  }

  S = tcc_new ();
  if (S == NULL) {
    AppendDiag ("tcc_new() failed (out of memory)\n");
    goto Cleanup;
  }

  tcc_set_error_func (S, NULL, OnTccError);
  tcc_add_include_path (S, "/uefi/include");

  if ((Options->SourcePath != NULL) && (Options->SourcePath[0] != '\0')) {
    ExtractParentDir (Options->SourcePath, ParentDir, sizeof (ParentDir));
    if (ParentDir[0] != '\0') {
      tcc_add_include_path (S, ParentDir);
    }
  }

  if ((Options->IncludeDir != NULL) && (Options->IncludeDir[0] != '\0')) {
    tcc_add_include_path (S, Options->IncludeDir);
  }

  AsciiSPrint (SubsysOpt, sizeof (SubsysOpt), "-nostdlib -Wl,-subsystem=%a", Subsys);
  tcc_set_options (S, SubsysOpt);
  tcc_set_output_type (S, TCC_OUTPUT_EXE);

  if (tcc_compile_string (S, SrcBuf) != 0) {
    goto Cleanup;
  }

  if (!Options->NoCrt) {
    CONST CHAR8   *Wrapper = NULL;
    AGENT_STRBUF  CrtBuf;

    if (AgentAsciiStriCmp (EntryChoice, "auto") == 0) {
      if (tcc_uefi_has_defined_sym (S, "EfiMain")) {
        Wrapper     = gTccEntryEfiMain;
        ActualEntry = "EfiMain";
      } else if (tcc_uefi_has_defined_sym (S, "efi_main")) {
        Wrapper     = gTccEntryEfiMainLower;
        ActualEntry = "efi_main";
      } else if (tcc_uefi_has_defined_sym (S, "main")) {
        Wrapper     = gTccEntryMain;
        ActualEntry = "main";
      } else {
        AppendDiag ("No entry point found (define EfiMain, efi_main, or main)\n");
        goto Cleanup;
      }
    } else if (AsciiStrCmp (EntryChoice, "EfiMain") == 0) {
      Wrapper     = gTccEntryEfiMain;
      ActualEntry = "EfiMain";
    } else if (AsciiStrCmp (EntryChoice, "efi_main") == 0) {
      Wrapper     = gTccEntryEfiMainLower;
      ActualEntry = "efi_main";
    } else if (AsciiStrCmp (EntryChoice, "main") == 0) {
      Wrapper     = gTccEntryMain;
      ActualEntry = "main";
    } else {
      ActualEntry = EntryChoice;
    }

    if (EFI_ERROR (AgentStrBufInit (&CrtBuf, 8192))) {
      AppendDiag ("Out of memory assembling UEFI CRT\n");
      goto Cleanup;
    }

    AgentStrBufAppend (&CrtBuf, gTccUefiCrtCommon);
    if (Wrapper != NULL) {
      AgentStrBufAppendChar (&CrtBuf, '\n');
      AgentStrBufAppend (&CrtBuf, Wrapper);
    }

    if (tcc_compile_string (S, CrtBuf.Data) != 0) {
      AgentStrBufFree (&CrtBuf);
      goto Cleanup;
    }

    AgentStrBufFree (&CrtBuf);

    if (Wrapper != NULL) {
      tcc_set_options (S, "-Wl,-e,_uefi_start");
    } else {
      CHAR8  EntOpt[96];
      AsciiSPrint (EntOpt, sizeof (EntOpt), "-Wl,-e,%a", ActualEntry);
      tcc_set_options (S, EntOpt);
    }
  } else {
    CHAR8  EntOpt[96];
    ActualEntry = (AgentAsciiStriCmp (EntryChoice, "auto") == 0) ? "EfiMain" : EntryChoice;
    AsciiSPrint (EntOpt, sizeof (EntOpt), "-Wl,-e,%a", ActualEntry);
    tcc_set_options (S, EntOpt);
  }

  AsciiSPrint (Result->EntryUsed, sizeof (Result->EntryUsed), "%a", ActualEntry);

  Rc = tcc_output_file (S, TCC_OUT_MEM_PATH);
  if ((Rc != 0) || (mMemOutBuf == NULL) || (mMemOutSize == 0)) {
    if (Result->Diagnostics.Length == 0) {
      AppendDiag ("Failed to link PE32+ EFI image\n");
    }

    goto Cleanup;
  }

  /* Transfer ownership of generated PE32+ image */
  Result->ImageData = mMemOutBuf;
  Result->ImageSize = mMemOutSize;
  mMemOutBuf        = NULL;
  mMemOutSize       = 0;
  Result->Success   = TRUE;

  /* Optionally persist compiled .efi to disk */
  if ((Options->OutputPath != NULL) && (Options->OutputPath[0] != '\0')) {
    EFI_STATUS  WriteSt = WriteFsFileAll (Options->OutputPath, Result->ImageData, Result->ImageSize);
    if (EFI_ERROR (WriteSt)) {
      Result->Success = FALSE;
      AgentStrBufAppendFmt (&Result->Diagnostics, "Failed to save '%a': %r\n", Options->OutputPath, WriteSt);
    }
  }

Cleanup:
  mAbortArmed = FALSE;
  T1 = GetApproxTicksMs ();
  Result->CompileMs = (T1 >= T0) ? (UINT32)(T1 - T0) : 0U;

  if (S != NULL) {
    tcc_delete (S);
  }

  /* Close any leaked FD slots */
  for (Idx = 0; Idx < TCC_UEFI_MAX_FDS; Idx++) {
    if (mFdTable[Idx].InUse) {
      if (mFdTable[Idx].OwnsData && (mFdTable[Idx].Data != NULL)) {
        FreePool (mFdTable[Idx].Data);
      }

      ZeroMem (&mFdTable[Idx], sizeof (mFdTable[Idx]));
    }
  }

  if (mMemOutBuf != NULL) {
    FreePool (mMemOutBuf);
    mMemOutBuf  = NULL;
    mMemOutSize = 0;
  }

  if (OwnsSrc && (SrcBuf != NULL)) {
    FreePool (SrcBuf);
  }

  mActiveDiag = NULL;
  mTccBusy    = FALSE;
  return Result->Success ? EFI_SUCCESS : EFI_LOAD_ERROR;
}
