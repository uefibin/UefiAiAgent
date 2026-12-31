/** @file
  Common string buffer, UTF-8/UCS-2 conversion, and ESP file I/O helpers.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/SimpleFileSystem.h>

typedef struct {
  CHAR8    *Data;
  UINTN    Length;
  UINTN    Capacity;
} AGENT_STRBUF;

EFI_STATUS
AgentStrBufInit (
  OUT AGENT_STRBUF  *Buf,
  IN  UINTN         InitialCapacity
  );

VOID
AgentStrBufFree (
  IN OUT AGENT_STRBUF  *Buf
  );

VOID
AgentStrBufClear (
  IN OUT AGENT_STRBUF  *Buf
  );

EFI_STATUS
AgentStrBufAppendLen (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CONST CHAR8   *Str,
  IN     UINTN         Len
  );

EFI_STATUS
AgentStrBufAppend (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CONST CHAR8   *Str
  );

EFI_STATUS
AgentStrBufAppendChar (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CHAR8         Ch
  );

EFI_STATUS
EFIAPI
AgentStrBufAppendFmt (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CONST CHAR8   *Format,
  ...
  );

CHAR8 *
AgentAsciiStrDup (
  IN CONST CHAR8  *Str
  );

CHAR8 *
AgentAsciiStrNDup (
  IN CONST CHAR8  *Str,
  IN UINTN        Len
  );

UINTN
AgentUtf8SafeTruncLen (
  IN CONST CHAR8  *Str,
  IN UINTN        MaxBytes
  );

INTN
AgentAsciiStriCmp (
  IN CONST CHAR8  *A,
  IN CONST CHAR8  *B
  );

INTN
AgentAsciiStrniCmp (
  IN CONST CHAR8  *A,
  IN CONST CHAR8  *B,
  IN UINTN        Count
  );

CONST CHAR8 *
AgentAsciiStrStr (
  IN CONST CHAR8  *Haystack,
  IN CONST CHAR8  *Needle
  );

CONST CHAR8 *
AgentAsciiStriStr (
  IN CONST CHAR8  *Haystack,
  IN CONST CHAR8  *Needle
  );

CHAR8 *
AgentTrimAscii (
  IN CHAR8  *Str
  );

BOOLEAN
AgentParseUint64 (
  IN  CONST CHAR8  *Str,
  OUT UINT64       *OutVal
  );

EFI_STATUS
AgentHexStringToBytes (
  IN  CONST CHAR8  *HexStr,
  OUT UINT8        **OutBytes,
  OUT UINTN        *OutLen
  );

EFI_STATUS
AgentUtf8ToUcs2 (
  IN  CONST CHAR8  *Utf8,
  OUT CHAR16       **OutUcs2
  );

EFI_STATUS
AgentUcs2ToUtf8 (
  IN  CONST CHAR16  *Ucs2,
  OUT CHAR8         **OutUtf8
  );

EFI_STATUS
AgentOpenEspRoot (
  OUT EFI_FILE_PROTOCOL  **RootDir
  );

EFI_STATUS
AgentReadFileFromEsp (
  IN  CONST CHAR16  *Path,
  IN  UINTN         MaxBytes,
  OUT VOID          **OutBuffer,
  OUT UINTN         *OutSize
  );

EFI_STATUS
AgentWriteFileToEsp (
  IN CONST CHAR16  *Path,
  IN CONST VOID    *Buffer,
  IN UINTN         Size
  );

#define AGENT_RUNTIME_LOG_PATH       L"\\EFI\\AiAgent\\runtime.log"
#define AGENT_RUNTIME_LOG_MAX_BYTES  (256U * 1024U)

EFI_STATUS
AgentAppendFileToEsp (
  IN CONST CHAR16  *Path,
  IN CONST VOID    *Buffer,
  IN UINTN         Size,
  IN UINTN         MaxBytesTrim
  );

VOID
AgentRuntimeLogInit (
  IN CONST CHAR8  *Banner
  );

VOID
EFIAPI
AgentRuntimeLog (
  IN CONST CHAR8  *Tag,
  IN CONST CHAR8  *Format,
  ...
  );

VOID
AgentRuntimeLogBlock (
  IN CONST CHAR8  *Tag,
  IN CONST CHAR8  *Label,
  IN CONST CHAR8  *Text,
  IN UINTN        MaxLen
  );
