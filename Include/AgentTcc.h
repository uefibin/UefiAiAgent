/** @file
  Embedded TinyCC (X86_64 PE32+/UEFI) compiler library interface.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"

typedef struct {
  CONST CHAR8  *Code;           /* Inline C source code (optional if SourcePath set) */
  CONST CHAR8  *SourcePath;     /* Optional ESP/fsN: path to .c source file */
  CONST CHAR8  *OutputPath;     /* Optional ESP/fsN: path to save compiled .efi */
  CONST CHAR8  *Subsystem;      /* "efiapp" (default), "efiboot", or "efiruntime" */
  CONST CHAR8  *EntrySymbol;    /* "auto" (default), "EfiMain", "efi_main", "main", or custom */
  CONST CHAR8  *IncludeDir;     /* Optional extra include directory */
  BOOLEAN      NoCrt;           /* Omit built-in UEFI CRT & entry wrapper */
} AGENT_TCC_OPTIONS;

typedef struct {
  BOOLEAN       Success;
  CHAR8         Subsystem[16];
  CHAR8         EntryUsed[64];
  UINT8         *ImageData;     /* Allocated with AllocatePool; caller FreePool() */
  UINTN         ImageSize;
  UINT32        CompileMs;
  AGENT_STRBUF  Diagnostics;    /* Compiler warnings/errors (caller AgentStrBufFree) */
} AGENT_TCC_RESULT;

/**
  Compile C source into a PE32+ X64 UEFI image in memory (and optionally save to disk).
**/
EFI_STATUS
AgentTccCompile (
  IN  CONST AGENT_TCC_OPTIONS  *Options,
  OUT AGENT_TCC_RESULT         *Result
  );

/**
  Free dynamically allocated members inside AGENT_TCC_RESULT.
**/
VOID
AgentTccFreeResult (
  IN OUT AGENT_TCC_RESULT  *Result
  );

/**
  Check whether a built-in header name exists under /uefi/include/.
**/
BOOLEAN
AgentTccHasBuiltinHeader (
  IN CONST CHAR8  *RelName
  );
