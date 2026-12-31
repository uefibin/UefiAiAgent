/** @file
  Embedded Lua 5.4.7 scripting engine with direct native UEFI & hardware bindings.
  Replaces shell_exec with zero dependency on EFI_SHELL_PROTOCOL or Shell.efi.

  Exposed modules:
    uefi : call, tools, hex, unhex, json_encode, json_decode
    mem  : read, read_u8/u16/u32/u64, write, write_u8/u16/u32/u64, map
    hw   : io_read, io_write, msr_read, msr_write, cpuid, cmos_read,
           pci_scan, pci_read, pci_write
    fs   : volumes, list, stat, read, write, mkdir, delete, copy
    disk : list, read, write
    efi  : info, time, stall, handles, protocols, start_image, connect,
           disconnect, nvram_list, nvram_get, nvram_set, acpi_list,
           acpi_table, smbios, boot_list, boot_set, hii_list, hii_get,
           hii_set, reset
    gop  : info, read_rect

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include "AgentPolicy.h"
#include "AgentSafeHw.h"
#include "AgentUi.h"

#include <Guid/Acpi.h>
#include <Guid/FileInfo.h>
#include <Guid/FileSystemInfo.h>
#include <Guid/GlobalVariable.h>
#include <IndustryStandard/Acpi.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePathToText.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/PciIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextOut.h>
#include <Protocol/SimpleNetwork.h>
#include <Protocol/Http.h>
#include <Protocol/Tls.h>
#include <Protocol/UsbIo.h>
#include <Protocol/HiiDatabase.h>

#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

extern void LuaUefiSetAbortHook (void (*Hook)(void));

/* Limits */
#define LUA_DEFAULT_TIMEOUT_SEC   15U
#define LUA_MAX_TIMEOUT_SEC       120U
#define LUA_MEM_LIMIT_BYTES       (8U * 1024U * 1024U)
#define LUA_OUTPUT_MAX_BYTES      65536U
#define LUA_SCRIPT_MAX_BYTES      (256U * 1024U)
#define LUA_MAX_INSTRUCTIONS      20000000ULL
#define LUA_HOOK_INTERVAL         4096
#define LUA_MEM_READ_MAX          (1024U * 1024U)
#define LUA_MEM_WRITE_MAX         65536U
#define LUA_FS_MAX_BYTES          (4U * 1024U * 1024U)
#define LUA_DISK_MAX_BYTES        65536U
#define LUA_GOP_READ_MAX_BYTES    (1024U * 1024U)
#define LUA_IMAGE_CAP_MAX_BYTES   32768U
#define LUA_IMAGE_CAP_COLS        120U
#define LUA_IMAGE_CAP_ROWS        40U
#define LUA_MAX_HANDLES_RET       512U

typedef struct {
  BOOLEAN                   ReadOnly;
  AGENT_STRBUF              Output;
  BOOLEAN                   OutputTruncated;
  UINTN                     MemUsed;
  UINTN                     MemPeak;
  UINTN                     MemLimit;
  UINT64                    HookTicks;
  UINT64                    MaxInstructions;
  EFI_EVENT                 WatchdogTimer;
  BOOLEAN                   TimedOut;
  BOOLEAN                   Cancelled;
  UINT32                    Mutations;
  UINT32                    TimeoutSec;
  BASE_LIBRARY_JUMP_BUFFER  PanicJmp;
  CHAR8                     PanicMsg[192];
  BOOLEAN                   PanicArmed;
} LUA_EXEC_CTX;

STATIC LUA_EXEC_CTX  *mActiveLuaCtx = NULL;

/* =========================================================================
 * Common helpers
 * ========================================================================= */

STATIC
VOID
LuaAbortTrampoline (
  VOID
  )
{
  if ((mActiveLuaCtx != NULL) && mActiveLuaCtx->PanicArmed) {
    AsciiSPrint (mActiveLuaCtx->PanicMsg, sizeof (mActiveLuaCtx->PanicMsg), "Lua runtime aborted");
    mActiveLuaCtx->PanicArmed = FALSE;
    LongJump (&mActiveLuaCtx->PanicJmp, 1);
  }
}

STATIC
LUA_EXEC_CTX *
GetLuaCtx (
  IN lua_State  *L
  )
{
  LUA_EXEC_CTX  *Ctx = NULL;
  lua_getallocf (L, (void **)&Ctx);
  return Ctx;
}

STATIC
int
EFIAPI
LuaErrFmt (
  IN lua_State    *L,
  IN CONST CHAR8  *Fmt,
  ...
  )
{
  CHAR8    Buf[192];
  VA_LIST  Args;

  VA_START (Args, Fmt);
  AsciiVSPrint (Buf, sizeof (Buf), Fmt, Args);
  VA_END (Args);
  return luaL_error (L, "%s", Buf);
}

STATIC
VOID
CheckWritable (
  IN lua_State    *L,
  IN CONST CHAR8  *OpName
  )
{
  LUA_EXEC_CTX  *Ctx = GetLuaCtx (L);
  if ((Ctx == NULL) || Ctx->ReadOnly) {
    luaL_error (L, "%s blocked in read_only Lua sandbox", (OpName != NULL) ? OpName : "mutation");
  }

  Ctx->Mutations++;
}

STATIC
VOID *
LuaPoolAlloc (
  IN VOID    *Ud,
  IN VOID    *Ptr,
  IN size_t  Osize,
  IN size_t  Nsize
  )
{
  LUA_EXEC_CTX  *Ctx = (LUA_EXEC_CTX *)Ud;

  if (Nsize == 0) {
    if (Ptr != NULL) {
      FreePool (Ptr);
      if (Ctx != NULL) {
        if (Ctx->MemUsed >= Osize) {
          Ctx->MemUsed -= Osize;
        } else {
          Ctx->MemUsed = 0;
        }
      }
    }

    return NULL;
  }

  if (Ctx != NULL) {
    UINTN  DeltaOld = (Ptr != NULL) ? (UINTN)Osize : 0U;
    UINTN  NewUsed  = (Ctx->MemUsed >= DeltaOld) ? (Ctx->MemUsed - DeltaOld) : 0U;
    if ((UINTN)Nsize > Ctx->MemLimit || (NewUsed + (UINTN)Nsize) > Ctx->MemLimit) {
      return NULL;
    }

    if (Ptr == NULL) {
      VOID  *NewPtr = AllocatePool ((UINTN)Nsize);
      if (NewPtr != NULL) {
        Ctx->MemUsed = NewUsed + (UINTN)Nsize;
        if (Ctx->MemUsed > Ctx->MemPeak) {
          Ctx->MemPeak = Ctx->MemUsed;
        }
      }

      return NewPtr;
    }

    if ((UINTN)Nsize <= (UINTN)Osize) {
      Ctx->MemUsed = NewUsed + (UINTN)Nsize;
      return Ptr;
    }

    {
      VOID  *NewPtr = AllocatePool ((UINTN)Nsize);
      if (NewPtr == NULL) {
        return NULL;
      }

      CopyMem (NewPtr, Ptr, (UINTN)Osize);
      FreePool (Ptr);
      Ctx->MemUsed = NewUsed + (UINTN)Nsize;
      if (Ctx->MemUsed > Ctx->MemPeak) {
        Ctx->MemPeak = Ctx->MemUsed;
      }

      return NewPtr;
    }
  }

  return NULL;
}

STATIC
int
LuaPanicHandler (
  IN lua_State  *L
  )
{
  LUA_EXEC_CTX  *Ctx = GetLuaCtx (L);
  CONST CHAR8   *Msg = lua_tostring (L, -1);

  if ((Ctx != NULL) && Ctx->PanicArmed) {
    AsciiSPrint (
      Ctx->PanicMsg,
      sizeof (Ctx->PanicMsg),
      "%a",
      (Msg != NULL) ? Msg : "Lua panic"
      );
    Ctx->PanicArmed = FALSE;
    LongJump (&Ctx->PanicJmp, 1);
  }

  return 0;
}

STATIC
VOID
LuaWatchdogHook (
  IN lua_State  *L,
  IN lua_Debug  *Ar
  )
{
  LUA_EXEC_CTX  *Ctx = GetLuaCtx (L);
  (VOID)Ar;

  if (Ctx == NULL) {
    return;
  }

  if ((Ctx->WatchdogTimer != NULL) && (gBS->CheckEvent (Ctx->WatchdogTimer) == EFI_SUCCESS)) {
    Ctx->TimedOut = TRUE;
    LuaErrFmt (L, "Lua execution timed out (%us limit)", Ctx->TimeoutSec);
  }

  Ctx->HookTicks++;
  if ((Ctx->HookTicks * (UINT64)LUA_HOOK_INTERVAL) >= Ctx->MaxInstructions) {
    Ctx->TimedOut = TRUE;
    luaL_error (L, "Lua instruction limit exceeded");
  }

  if ((Ctx->HookTicks & 7ULL) == 0ULL) {
    if (AgentUiPollCancel (NULL)) {
      Ctx->Cancelled = TRUE;
      luaL_error (L, "Lua execution cancelled by user");
    }
  }
}

STATIC
VOID
AppendOutputLen (
  IN OUT LUA_EXEC_CTX  *Ctx,
  IN     CONST CHAR8   *Str,
  IN     UINTN         Len
  )
{
  UINTN  Avail;

  if ((Ctx == NULL) || (Str == NULL) || (Len == 0) || Ctx->OutputTruncated) {
    return;
  }

  if (Ctx->Output.Length >= LUA_OUTPUT_MAX_BYTES) {
    Ctx->OutputTruncated = TRUE;
    return;
  }

  Avail = LUA_OUTPUT_MAX_BYTES - Ctx->Output.Length;
  if (Len > Avail) {
    Len                  = Avail;
    Ctx->OutputTruncated = TRUE;
  }

  AgentStrBufAppendLen (&Ctx->Output, Str, Len);
}

STATIC
VOID
FormatGuidStr (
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
ParseHexNibbleL (
  IN  CHAR8  Ch,
  OUT UINT8  *OutVal
  )
{
  if ((Ch >= '0') && (Ch <= '9')) { *OutVal = (UINT8)(Ch - '0'); return TRUE; }
  if ((Ch >= 'a') && (Ch <= 'f')) { *OutVal = (UINT8)(Ch - 'a' + 10); return TRUE; }
  if ((Ch >= 'A') && (Ch <= 'F')) { *OutVal = (UINT8)(Ch - 'A' + 10); return TRUE; }
  return FALSE;
}

STATIC
BOOLEAN
ParseHexRange (
  IN  CONST CHAR8  *S,
  IN  UINTN        Digits,
  OUT UINT64       *OutVal
  )
{
  UINT64  V = 0;
  UINTN   I;
  UINT8   Nib;

  for (I = 0; I < Digits; I++) {
    if (!ParseHexNibbleL (S[I], &Nib)) {
      return FALSE;
    }

    V = (V << 4) | (UINT64)Nib;
  }

  *OutVal = V;
  return TRUE;
}

STATIC
BOOLEAN
ParseGuidStr (
  IN  CONST CHAR8  *Str,
  OUT EFI_GUID     *OutGuid
  )
{
  UINT64  T;
  UINTN   I;

  if ((Str == NULL) || (OutGuid == NULL)) {
    return FALSE;
  }

  if (AsciiStrLen (Str) != 36) {
    return FALSE;
  }

  if ((Str[8] != '-') || (Str[13] != '-') || (Str[18] != '-') || (Str[23] != '-')) {
    return FALSE;
  }

  if (!ParseHexRange (Str, 8, &T)) return FALSE;
  OutGuid->Data1 = (UINT32)T;
  if (!ParseHexRange (Str + 9, 4, &T)) return FALSE;
  OutGuid->Data2 = (UINT16)T;
  if (!ParseHexRange (Str + 14, 4, &T)) return FALSE;
  OutGuid->Data3 = (UINT16)T;
  if (!ParseHexRange (Str + 19, 2, &T)) return FALSE;
  OutGuid->Data4[0] = (UINT8)T;
  if (!ParseHexRange (Str + 21, 2, &T)) return FALSE;
  OutGuid->Data4[1] = (UINT8)T;
  for (I = 0; I < 6; I++) {
    if (!ParseHexRange (Str + 24 + (I * 2), 2, &T)) return FALSE;
    OutGuid->Data4[2 + I] = (UINT8)T;
  }

  return TRUE;
}

STATIC
UINT64
LuaCheckUint64 (
  IN lua_State  *L,
  IN int        Idx
  )
{
  if (lua_isinteger (L, Idx)) {
    return (UINT64)lua_tointeger (L, Idx);
  }

  if (lua_type (L, Idx) == LUA_TSTRING) {
    CONST CHAR8  *S = lua_tostring (L, Idx);
    UINT64       Val = 0;
    if ((S != NULL) && AgentParseUint64 (S, &Val)) {
      return Val;
    }

    luaL_error (L, "argument #%d: invalid integer string '%s'", Idx, (S != NULL) ? S : "");
  }

  if (lua_isnumber (L, Idx)) {
    return (UINT64)lua_tonumber (L, Idx);
  }

  return (UINT64)luaL_checkinteger (L, Idx);
}

STATIC
VOID
PushDevicePathText (
  IN lua_State   *L,
  IN EFI_HANDLE  Handle
  )
{
  EFI_DEVICE_PATH_PROTOCOL          *Dp     = DevicePathFromHandle (Handle);
  EFI_DEVICE_PATH_TO_TEXT_PROTOCOL  *ToText = NULL;
  CHAR16                            *Text   = NULL;
  CHAR8                             *Utf8   = NULL;

  if (Dp == NULL) {
    lua_pushnil (L);
    return;
  }

  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiDevicePathToTextProtocolGuid, NULL, (VOID **)&ToText)) &&
      (ToText != NULL))
  {
    Text = ToText->ConvertDevicePathToText (Dp, TRUE, TRUE);
    if (Text != NULL) {
      if (!EFI_ERROR (AgentUcs2ToUtf8 (Text, &Utf8)) && (Utf8 != NULL)) {
        lua_pushstring (L, Utf8);
        FreePool (Utf8);
      } else {
        lua_pushnil (L);
      }

      FreePool (Text);
      return;
    }
  }

  lua_pushnil (L);
}

/* =========================================================================
 * JSON <-> Lua conversion
 * ========================================================================= */

STATIC
VOID
JsonToLua (
  IN lua_State         *L,
  IN CONST JSON_VALUE  *Val
  )
{
  UINTN  I;

  if ((Val == NULL) || (Val->Type == JSON_NULL)) {
    lua_pushnil (L);
    return;
  }

  switch (Val->Type) {
    case JSON_BOOL:
      lua_pushboolean (L, Val->U.BoolVal ? 1 : 0);
      break;

    case JSON_NUMBER:
      if ((Val->U.NumVal.Raw != NULL) &&
          ((AgentAsciiStrStr (Val->U.NumVal.Raw, ".") != NULL) ||
           (AgentAsciiStrStr (Val->U.NumVal.Raw, "e") != NULL) ||
           (AgentAsciiStrStr (Val->U.NumVal.Raw, "E") != NULL)))
      {
        lua_pushnumber (L, strtod (Val->U.NumVal.Raw, NULL));
      } else {
        lua_pushinteger (L, (lua_Integer)Val->U.NumVal.IntVal);
      }

      break;

    case JSON_STRING:
      lua_pushstring (L, (Val->U.StrVal != NULL) ? Val->U.StrVal : "");
      break;

    case JSON_ARRAY:
      lua_createtable (L, (int)Val->U.ArrayVal.Count, 0);
      for (I = 0; I < Val->U.ArrayVal.Count; I++) {
        JsonToLua (L, Val->U.ArrayVal.Items[I]);
        lua_rawseti (L, -2, (lua_Integer)(I + 1));
      }

      break;

    case JSON_OBJECT:
      lua_createtable (L, 0, (int)Val->U.ObjectVal.Count);
      for (I = 0; I < Val->U.ObjectVal.Count; I++) {
        CONST CHAR8  *Key = Val->U.ObjectVal.Entries[I].Key;
        if (Key != NULL) {
          lua_pushstring (L, Key);
          JsonToLua (L, Val->U.ObjectVal.Entries[I].Value);
          lua_rawset (L, -3);
        }
      }

      break;

    default:
      lua_pushnil (L);
      break;
  }
}

STATIC
BOOLEAN
IsLuaArrayTable (
  IN  lua_State  *L,
  IN  int        Idx,
  OUT UINTN      *OutLen
  )
{
  UINTN  Count  = 0;
  UINTN  MaxIdx = 0;
  int    AbsIdx = lua_absindex (L, Idx);

  lua_pushnil (L);
  while (lua_next (L, AbsIdx) != 0) {
    lua_pop (L, 1);
    if (!lua_isinteger (L, -1)) {
      lua_pop (L, 1);
      return FALSE;
    }

    {
      lua_Integer  K = lua_tointeger (L, -1);
      if (K < 1) {
        lua_pop (L, 1);
        return FALSE;
      }

      Count++;
      if ((UINTN)K > MaxIdx) {
        MaxIdx = (UINTN)K;
      }
    }
  }

  if (Count == 0) {
    *OutLen = 0;
    return FALSE;
  }

  if (MaxIdx != Count) {
    return FALSE;
  }

  *OutLen = Count;
  return TRUE;
}

STATIC
VOID
JsonEscapeAppendLen (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CONST CHAR8   *Str,
  IN     UINTN         Len
  )
{
  UINTN  I;

  AgentStrBufAppendChar (Buf, '"');
  for (I = 0; I < Len; I++) {
    UINT8  Ch = (UINT8)Str[I];
    switch (Ch) {
      case '"':  AgentStrBufAppend (Buf, "\\\""); break;
      case '\\': AgentStrBufAppend (Buf, "\\\\"); break;
      case '\b': AgentStrBufAppend (Buf, "\\b"); break;
      case '\f': AgentStrBufAppend (Buf, "\\f"); break;
      case '\n': AgentStrBufAppend (Buf, "\\n"); break;
      case '\r': AgentStrBufAppend (Buf, "\\r"); break;
      case '\t': AgentStrBufAppend (Buf, "\\t"); break;
      default:
        if (Ch < 0x20U) {
          AgentStrBufAppendFmt (Buf, "\\u%04x", (UINT32)Ch);
        } else {
          AgentStrBufAppendChar (Buf, (CHAR8)Ch);
        }

        break;
    }
  }

  AgentStrBufAppendChar (Buf, '"');
}

STATIC
VOID
LuaToJson (
  IN     lua_State     *L,
  IN     int           Idx,
  IN OUT AGENT_STRBUF  *Buf,
  IN     UINTN         Depth
  )
{
  int  AbsIdx = lua_absindex (L, Idx);
  int  Type   = lua_type (L, AbsIdx);

  if (Depth > 12) {
    AgentStrBufAppend (Buf, "null");
    return;
  }

  if (Buf->Length > LUA_OUTPUT_MAX_BYTES) {
    AgentStrBufAppend (Buf, "\"[truncated]\"");
    return;
  }

  switch (Type) {
    case LUA_TNIL:
    case LUA_TNONE:
      AgentStrBufAppend (Buf, "null");
      break;

    case LUA_TBOOLEAN:
      AgentStrBufAppend (Buf, lua_toboolean (L, AbsIdx) ? "true" : "false");
      break;

    case LUA_TNUMBER:
      if (lua_isinteger (L, AbsIdx)) {
        AgentStrBufAppendFmt (Buf, "%ld", (INT64)lua_tointeger (L, AbsIdx));
      } else {
        CHAR8   NumBuf[48];
        double  Dv = (double)lua_tonumber (L, AbsIdx);
        if (isnan (Dv) || isinf (Dv)) {
          AgentStrBufAppend (Buf, "null");
        } else {
          snprintf (NumBuf, sizeof (NumBuf), "%.14g", Dv);
          AgentStrBufAppend (Buf, NumBuf);
        }
      }

      break;

    case LUA_TSTRING: {
      size_t       Len = 0;
      CONST CHAR8  *S  = lua_tolstring (L, AbsIdx, &Len);
      JsonEscapeAppendLen (Buf, (S != NULL) ? S : "", (UINTN)Len);
      break;
    }

    case LUA_TTABLE: {
      UINTN  ArrLen = 0;
      if (IsLuaArrayTable (L, AbsIdx, &ArrLen)) {
        UINTN  I;
        AgentStrBufAppendChar (Buf, '[');
        for (I = 1; I <= ArrLen; I++) {
          if (I > 1) {
            AgentStrBufAppendChar (Buf, ',');
          }

          lua_rawgeti (L, AbsIdx, (lua_Integer)I);
          LuaToJson (L, -1, Buf, Depth + 1);
          lua_pop (L, 1);
        }

        AgentStrBufAppendChar (Buf, ']');
      } else {
        BOOLEAN  First = TRUE;
        AgentStrBufAppendChar (Buf, '{');
        lua_pushnil (L);
        while (lua_next (L, AbsIdx) != 0) {
          CHAR8        KeyBuf[64];
          CONST CHAR8  *Key = NULL;
          size_t       KLen = 0;

          if (!First) {
            AgentStrBufAppendChar (Buf, ',');
          }

          First = FALSE;
          if (lua_type (L, -2) == LUA_TSTRING) {
            Key = lua_tolstring (L, -2, &KLen);
            JsonEscapeAppendLen (Buf, Key, (UINTN)KLen);
          } else if (lua_isinteger (L, -2)) {
            AsciiSPrint (KeyBuf, sizeof (KeyBuf), "%ld", (INT64)lua_tointeger (L, -2));
            JsonEscapeAppend (Buf, KeyBuf);
          } else {
            Key = luaL_tolstring (L, -2, &KLen);
            JsonEscapeAppendLen (Buf, (Key != NULL) ? Key : "?", (UINTN)KLen);
            lua_pop (L, 1);
          }

          AgentStrBufAppendChar (Buf, ':');
          LuaToJson (L, -1, Buf, Depth + 1);
          lua_pop (L, 1);
        }

        AgentStrBufAppendChar (Buf, '}');
      }

      break;
    }

    default: {
      size_t       Len = 0;
      CONST CHAR8  *S  = luaL_tolstring (L, AbsIdx, &Len);
      JsonEscapeAppendLen (Buf, (S != NULL) ? S : "", (UINTN)Len);
      lua_pop (L, 1);
      break;
    }
  }
}

/* =========================================================================
 * Custom print() capturing into Ctx->Output
 * ========================================================================= */

STATIC
int
LuaPrint (
  IN lua_State  *L
  )
{
  LUA_EXEC_CTX  *Ctx = GetLuaCtx (L);
  int           N    = lua_gettop (L);
  int           I;

  for (I = 1; I <= N; I++) {
    size_t       Len = 0;
    CONST CHAR8  *S  = luaL_tolstring (L, I, &Len);
    if (I > 1) {
      AppendOutputLen (Ctx, "\t", 1);
    }

    if (S != NULL) {
      AppendOutputLen (Ctx, S, (UINTN)Len);
    }

    lua_pop (L, 1);
  }

  AppendOutputLen (Ctx, "\n", 1);
  return 0;
}

/* =========================================================================
 * Module: uefi (bridge to native tools + hex/json helpers)
 * ========================================================================= */

STATIC
int
LuaUefiCall (
  IN lua_State  *L
  )
{
  CONST CHAR8           *ToolName = luaL_checkstring (L, 1);
  CONST AGENT_TOOL_DEF  *Def;
  AGENT_STRBUF          ArgsBuf;
  AGENT_STRBUF          ResBuf;
  JSON_VALUE            *Root = NULL;
  EFI_STATUS            Status;

  if (AgentAsciiStriCmp (ToolName, "lua_exec") == 0) {
    return luaL_error (L, "recursive uefi.call('lua_exec') is not allowed");
  }

  Def = AgentToolsFind (ToolName);
  if (Def == NULL) {
    return luaL_error (L, "unknown tool '%s'", ToolName);
  }

  if (Def->Safety != TOOL_SAFE_READONLY) {
    CheckWritable (L, ToolName);
  }

  if (EFI_ERROR (AgentStrBufInit (&ArgsBuf, 128))) {
    return luaL_error (L, "out of memory");
  }

  if ((lua_gettop (L) >= 2) && !lua_isnil (L, 2)) {
    if (lua_type (L, 2) == LUA_TSTRING) {
      size_t       Len = 0;
      CONST CHAR8  *S  = lua_tolstring (L, 2, &Len);
      AgentStrBufAppendLen (&ArgsBuf, S, (UINTN)Len);
    } else {
      LuaToJson (L, 2, &ArgsBuf, 0);
    }
  } else {
    AgentStrBufAppend (&ArgsBuf, "{}");
  }

  if (EFI_ERROR (AgentStrBufInit (&ResBuf, 512))) {
    AgentStrBufFree (&ArgsBuf);
    return luaL_error (L, "out of memory");
  }

  Status = AgentToolsExecute (ToolName, ArgsBuf.Data, &ResBuf);
  AgentStrBufFree (&ArgsBuf);

  if (EFI_ERROR (Status) && ((ResBuf.Data == NULL) || (ResBuf.Length == 0))) {
    AgentStrBufFree (&ResBuf);
    return LuaErrFmt (L, "tool '%a' failed: %r", ToolName, Status);
  }

  if ((ResBuf.Data != NULL) && (ResBuf.Length > 0) &&
      !EFI_ERROR (JsonParse (ResBuf.Data, ResBuf.Length, &Root)) && (Root != NULL))
  {
    JsonToLua (L, Root);
    JsonFree (Root);
    AgentStrBufFree (&ResBuf);
    return 1;
  }

  lua_pushlstring (L, (ResBuf.Data != NULL) ? ResBuf.Data : "", (size_t)ResBuf.Length);
  AgentStrBufFree (&ResBuf);
  return 1;
}

STATIC
int
LuaUefiTools (
  IN lua_State  *L
  )
{
  UINTN  Count = AgentToolsCount ();
  UINTN  I;

  lua_createtable (L, (int)Count, 0);
  for (I = 0; I < Count; I++) {
    CONST AGENT_TOOL_DEF  *Def = AgentToolsGet (I);
    CONST CHAR8           *Saf = "readonly";
    if (Def->Safety == TOOL_MUTATING) {
      Saf = "mutating";
    } else if (Def->Safety == TOOL_HIGH_RISK) {
      Saf = "high_risk";
    }

    lua_createtable (L, 0, 3);
    lua_pushstring (L, Def->Name);
    lua_setfield (L, -2, "name");
    lua_pushstring (L, Saf);
    lua_setfield (L, -2, "safety");
    lua_pushstring (L, (Def->Description != NULL) ? Def->Description : "");
    lua_setfield (L, -2, "description");
    lua_rawseti (L, -2, (lua_Integer)(I + 1));
  }

  return 1;
}

STATIC
int
LuaUefiHex (
  IN lua_State  *L
  )
{
  STATIC CONST CHAR8  Dig[] = "0123456789ABCDEF";
  size_t              Len   = 0;
  CONST UINT8         *Data = (CONST UINT8 *)luaL_checklstring (L, 1, &Len);
  size_t              SepLen = 0;
  CONST CHAR8         *Sep   = luaL_optlstring (L, 2, "", &SepLen);
  AGENT_STRBUF        Buf;
  size_t              I;

  if (EFI_ERROR (AgentStrBufInit (&Buf, Len * (2 + SepLen) + 1))) {
    return luaL_error (L, "out of memory");
  }

  for (I = 0; I < Len; I++) {
    if ((I > 0) && (SepLen > 0)) {
      AgentStrBufAppendLen (&Buf, Sep, (UINTN)SepLen);
    }

    AgentStrBufAppendChar (&Buf, Dig[(Data[I] >> 4) & 0xFU]);
    AgentStrBufAppendChar (&Buf, Dig[Data[I] & 0xFU]);
  }

  lua_pushlstring (L, (Buf.Data != NULL) ? Buf.Data : "", (size_t)Buf.Length);
  AgentStrBufFree (&Buf);
  return 1;
}

STATIC
int
LuaUefiUnhex (
  IN lua_State  *L
  )
{
  CONST CHAR8  *Hex   = luaL_checkstring (L, 1);
  UINT8        *Bytes = NULL;
  UINTN        Len    = 0;
  EFI_STATUS   Status = AgentHexStringToBytes (Hex, &Bytes, &Len);

  if (EFI_ERROR (Status)) {
    return luaL_error (L, "invalid hex string");
  }

  lua_pushlstring (L, (CONST CHAR8 *)Bytes, (size_t)Len);
  if (Bytes != NULL) {
    FreePool (Bytes);
  }

  return 1;
}

STATIC
int
LuaUefiJsonEncode (
  IN lua_State  *L
  )
{
  AGENT_STRBUF  Buf;
  if (EFI_ERROR (AgentStrBufInit (&Buf, 128))) {
    return luaL_error (L, "out of memory");
  }

  LuaToJson (L, 1, &Buf, 0);
  lua_pushlstring (L, (Buf.Data != NULL) ? Buf.Data : "null", (size_t)Buf.Length);
  AgentStrBufFree (&Buf);
  return 1;
}

STATIC
int
LuaUefiJsonDecode (
  IN lua_State  *L
  )
{
  size_t       Len  = 0;
  CONST CHAR8  *S   = luaL_checklstring (L, 1, &Len);
  JSON_VALUE   *Val = NULL;
  EFI_STATUS   St   = JsonParse (S, (UINTN)Len, &Val);

  if (EFI_ERROR (St) || (Val == NULL)) {
    return luaL_error (L, "invalid JSON");
  }

  JsonToLua (L, Val);
  JsonFree (Val);
  return 1;
}

/* =========================================================================
 * Module: mem (IDT-guarded physical memory/MMIO read & write)
 * ========================================================================= */

STATIC
int
LuaMemRead (
  IN lua_State  *L
  )
{
  LUA_EXEC_CTX  *Ctx = GetLuaCtx (L);
  UINT64        Addr = LuaCheckUint64 (L, 1);
  UINT64        Len  = LuaCheckUint64 (L, 2);
  UINT8         *Buf;
  UINTN         Off  = 0;
  UINTN         Iter = 0;
  UINT32        Vec  = 0;
  UINT64        Err  = 0;

  if ((Len == 0) || (Len > LUA_MEM_READ_MAX)) {
    return LuaErrFmt (L, "mem.read length must be 1..%u", (UINT32)LUA_MEM_READ_MAX);
  }

  Buf = AllocatePool ((UINTN)Len);
  if (Buf == NULL) {
    return luaL_error (L, "out of memory");
  }

  while (Off < (UINTN)Len) {
    UINTN   Rem = (UINTN)Len - Off;
    UINT64  Cur = Addr + Off;
    UINT64  Val = 0;
    UINT32  W;

    if ((++Iter & 255U) == 0U) {
      if ((Ctx != NULL) && (Ctx->WatchdogTimer != NULL) && (gBS->CheckEvent (Ctx->WatchdogTimer) == EFI_SUCCESS)) {
        Ctx->TimedOut = TRUE;
        FreePool (Buf);
        return LuaErrFmt (L, "Lua execution timed out during mem.read (%us limit)", Ctx->TimeoutSec);
      }

      if (AgentUiPollCancel (NULL)) {
        if (Ctx != NULL) {
          Ctx->Cancelled = TRUE;
        }

        FreePool (Buf);
        return luaL_error (L, "Lua execution cancelled by user");
      }
    }

    if ((Rem >= 8) && ((Cur & 7ULL) == 0ULL))      W = 64;
    else if ((Rem >= 4) && ((Cur & 3ULL) == 0ULL)) W = 32;
    else if ((Rem >= 2) && ((Cur & 1ULL) == 0ULL)) W = 16;
    else                                           W = 8;

    if (!AgentSafeMemRead ((UINTN)Cur, W, &Val, &Vec, &Err)) {
      FreePool (Buf);
      return LuaErrFmt (L, "mem.read fault %a at 0x%lX (err=0x%lX)", AgentSafeFaultName (Vec), (UINT64)Cur, (UINT64)Err);
    }

    CopyMem (Buf + Off, &Val, W / 8);
    Off += W / 8;
  }

  lua_pushlstring (L, (CONST CHAR8 *)Buf, (size_t)Len);
  FreePool (Buf);
  return 1;
}

STATIC
int
LuaMemReadInt (
  IN lua_State  *L,
  IN UINT32     WidthBits
  )
{
  UINT64  Addr = LuaCheckUint64 (L, 1);
  UINT64  Val  = 0;
  UINT32  Vec  = 0;
  UINT64  Err  = 0;

  if (!AgentSafeMemRead ((UINTN)Addr, WidthBits, &Val, &Vec, &Err)) {
    return LuaErrFmt (L, "mem.read_u%u fault %a at 0x%lX", WidthBits, AgentSafeFaultName (Vec), (UINT64)Addr);
  }

  lua_pushinteger (L, (lua_Integer)Val);
  return 1;
}

STATIC int LuaMemReadU8  (lua_State *L) { return LuaMemReadInt (L, 8); }
STATIC int LuaMemReadU16 (lua_State *L) { return LuaMemReadInt (L, 16); }
STATIC int LuaMemReadU32 (lua_State *L) { return LuaMemReadInt (L, 32); }
STATIC int LuaMemReadU64 (lua_State *L) { return LuaMemReadInt (L, 64); }

STATIC
int
LuaMemWrite (
  IN lua_State  *L
  )
{
  LUA_EXEC_CTX  *Ctx = GetLuaCtx (L);
  UINT64        Addr = LuaCheckUint64 (L, 1);
  size_t        Len  = 0;
  CONST UINT8   *Src = (CONST UINT8 *)luaL_checklstring (L, 2, &Len);
  UINTN         Off  = 0;
  UINTN         Iter = 0;
  UINT32        Vec  = 0;
  UINT64        Err  = 0;
  CHAR8         Detail[96];

  CheckWritable (L, "mem.write");
  if ((Len == 0) || (Len > LUA_MEM_WRITE_MAX)) {
    return LuaErrFmt (L, "mem.write length must be 1..%u", (UINT32)LUA_MEM_WRITE_MAX);
  }

  while (Off < (UINTN)Len) {
    UINTN   Rem = (UINTN)Len - Off;
    UINT64  Cur = Addr + Off;
    UINT64  Val = 0;
    UINT32  W;

    if ((++Iter & 255U) == 0U) {
      if ((Ctx != NULL) && (Ctx->WatchdogTimer != NULL) && (gBS->CheckEvent (Ctx->WatchdogTimer) == EFI_SUCCESS)) {
        Ctx->TimedOut = TRUE;
        return LuaErrFmt (L, "Lua execution timed out during mem.write (%us limit)", Ctx->TimeoutSec);
      }

      if (AgentUiPollCancel (NULL)) {
        if (Ctx != NULL) {
          Ctx->Cancelled = TRUE;
        }

        return luaL_error (L, "Lua execution cancelled by user");
      }
    }

    if ((Rem >= 8) && ((Cur & 7ULL) == 0ULL))      W = 64;
    else if ((Rem >= 4) && ((Cur & 3ULL) == 0ULL)) W = 32;
    else if ((Rem >= 2) && ((Cur & 1ULL) == 0ULL)) W = 16;
    else                                           W = 8;

    CopyMem (&Val, Src + Off, W / 8);
    if (!AgentSafeMemWrite ((UINTN)Cur, W, Val, &Vec, &Err)) {
      return LuaErrFmt (L, "mem.write fault %a at 0x%lX", AgentSafeFaultName (Vec), (UINT64)Cur);
    }

    Off += W / 8;
  }

  AsciiSPrint (Detail, sizeof (Detail), "addr=0x%lx len=%u", Addr, (UINT32)Len);
  AgentAuditRecordGeneric ("lua_mem_write", Detail, TRUE);
  lua_pushboolean (L, 1);
  return 1;
}

STATIC
int
LuaMemWriteInt (
  IN lua_State  *L,
  IN UINT32     WidthBits
  )
{
  UINT64   Addr     = LuaCheckUint64 (L, 1);
  UINT64   Val      = LuaCheckUint64 (L, 2);
  UINT64   OldVal   = 0;
  BOOLEAN  OldValid = FALSE;
  UINT32   Vec      = 0;
  UINT64   Err      = 0;

  CheckWritable (L, "mem.write");
  OldValid = AgentSafeMemRead ((UINTN)Addr, WidthBits, &OldVal, NULL, NULL);
  if (!AgentSafeMemWrite ((UINTN)Addr, WidthBits, Val, &Vec, &Err)) {
    AgentAuditRecordMemWrite (Addr, WidthBits, OldVal, Val, OldValid, FALSE);
    return LuaErrFmt (L, "mem.write_u%u fault %a at 0x%lX", WidthBits, AgentSafeFaultName (Vec), (UINT64)Addr);
  }

  AgentAuditRecordMemWrite (Addr, WidthBits, OldVal, Val, OldValid, TRUE);
  lua_pushboolean (L, 1);
  return 1;
}

STATIC int LuaMemWriteU8  (lua_State *L) { return LuaMemWriteInt (L, 8); }
STATIC int LuaMemWriteU16 (lua_State *L) { return LuaMemWriteInt (L, 16); }
STATIC int LuaMemWriteU32 (lua_State *L) { return LuaMemWriteInt (L, 32); }
STATIC int LuaMemWriteU64 (lua_State *L) { return LuaMemWriteInt (L, 64); }

STATIC
int
LuaMemMap (
  IN lua_State  *L
  )
{
  lua_pushcfunction (L, LuaUefiCall);
  lua_pushstring (L, "mem_map");
  lua_call (L, 1, 1);
  return 1;
}

/* =========================================================================
 * Module: hw (Port I/O, MSR, CPUID, CMOS, PCI config space)
 * ========================================================================= */

STATIC
int
LuaHwIoRead (
  IN lua_State  *L
  )
{
  UINT16  Port  = (UINT16)LuaCheckUint64 (L, 1);
  UINT32  Width = (UINT32)luaL_optinteger (L, 2, 8);
  UINT64  Val;

  if (Width == 8)       Val = (UINT64)IoRead8 (Port);
  else if (Width == 16) Val = (UINT64)IoRead16 (Port);
  else if (Width == 32) Val = (UINT64)IoRead32 (Port);
  else return luaL_error (L, "io_read width must be 8, 16, or 32");

  lua_pushinteger (L, (lua_Integer)Val);
  return 1;
}

STATIC
int
LuaHwIoWrite (
  IN lua_State  *L
  )
{
  UINT16  Port  = (UINT16)LuaCheckUint64 (L, 1);
  UINT32  Width = (UINT32)LuaCheckUint64 (L, 2);
  UINT64  Val   = LuaCheckUint64 (L, 3);
  CHAR8   Detail[64];

  CheckWritable (L, "hw.io_write");
  if (Width == 8)       IoWrite8 (Port, (UINT8)Val);
  else if (Width == 16) IoWrite16 (Port, (UINT16)Val);
  else if (Width == 32) IoWrite32 (Port, (UINT32)Val);
  else return luaL_error (L, "io_write width must be 8, 16, or 32");

  AsciiSPrint (Detail, sizeof (Detail), "port=0x%x w=%u val=0x%lx", (UINT32)Port, Width, Val);
  AgentAuditRecordGeneric ("lua_io_write", Detail, TRUE);
  lua_pushboolean (L, 1);
  return 1;
}

STATIC
int
LuaHwMsrRead (
  IN lua_State  *L
  )
{
  UINT32  Msr = (UINT32)LuaCheckUint64 (L, 1);
  UINT64  Val = 0;
  UINT32  Vec = 0;
  UINT64  Err = 0;

  if (!AgentSafeReadMsr64 (Msr, &Val, &Vec, &Err)) {
    return LuaErrFmt (L, "msr_read(0x%X) fault %a", Msr, AgentSafeFaultName (Vec));
  }

  lua_pushinteger (L, (lua_Integer)Val);
  return 1;
}

STATIC
int
LuaHwMsrWrite (
  IN lua_State  *L
  )
{
  UINT32   Msr      = (UINT32)LuaCheckUint64 (L, 1);
  UINT64   Val      = LuaCheckUint64 (L, 2);
  UINT64   OldVal   = 0;
  BOOLEAN  OldValid = FALSE;
  UINT32   Vec      = 0;
  UINT64   Err      = 0;

  CheckWritable (L, "hw.msr_write");
  OldValid = AgentSafeReadMsr64 (Msr, &OldVal, NULL, NULL);
  if (!AgentSafeWriteMsr64 (Msr, Val, &Vec, &Err)) {
    AgentAuditRecordMsrWrite (Msr, OldVal, Val, OldValid, FALSE);
    return LuaErrFmt (L, "msr_write(0x%X) fault %a", Msr, AgentSafeFaultName (Vec));
  }

  AgentAuditRecordMsrWrite (Msr, OldVal, Val, OldValid, TRUE);
  lua_pushboolean (L, 1);
  return 1;
}

STATIC
int
LuaHwCpuid (
  IN lua_State  *L
  )
{
  UINT32  Leaf    = (UINT32)LuaCheckUint64 (L, 1);
  UINT32  SubLeaf = (UINT32)((lua_gettop (L) >= 2 && !lua_isnil (L, 2)) ? LuaCheckUint64 (L, 2) : 0);
  UINT32  Eax = 0, Ebx = 0, Ecx = 0, Edx = 0;

  AsmCpuidEx (Leaf, SubLeaf, &Eax, &Ebx, &Ecx, &Edx);
  lua_createtable (L, 0, 4);
  lua_pushinteger (L, (lua_Integer)Eax); lua_setfield (L, -2, "eax");
  lua_pushinteger (L, (lua_Integer)Ebx); lua_setfield (L, -2, "ebx");
  lua_pushinteger (L, (lua_Integer)Ecx); lua_setfield (L, -2, "ecx");
  lua_pushinteger (L, (lua_Integer)Edx); lua_setfield (L, -2, "edx");
  return 1;
}

STATIC
int
LuaHwCmosRead (
  IN lua_State  *L
  )
{
  UINTN  Off = (UINTN)luaL_optinteger (L, 1, 0);
  UINTN  Len = (UINTN)luaL_optinteger (L, 2, 16);
  UINT8  Buf[128];
  UINTN  I;

  if ((Off >= 128) || (Len == 0)) {
    lua_pushlstring (L, "", 0);
    return 1;
  }

  if (Off + Len > 128) {
    Len = 128 - Off;
  }

  for (I = 0; I < Len; I++) {
    IoWrite8 (0x70, (UINT8)((Off + I) & 0x7FU));
    Buf[I] = IoRead8 (0x71);
  }

  lua_pushlstring (L, (CONST CHAR8 *)Buf, (size_t)Len);
  return 1;
}

STATIC
EFI_PCI_IO_PROTOCOL *
FindPciIoByBdf (
  IN UINTN  Seg,
  IN UINTN  Bus,
  IN UINTN  Dev,
  IN UINTN  Func
  )
{
  EFI_HANDLE           *Handles = NULL;
  UINTN                Count    = 0;
  UINTN                I;
  EFI_PCI_IO_PROTOCOL  *Found   = NULL;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles)) ||
      (Handles == NULL))
  {
    return NULL;
  }

  for (I = 0; I < Count; I++) {
    EFI_PCI_IO_PROTOCOL  *Pci = NULL;
    UINTN                S = 0, B = 0, D = 0, F = 0;
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiPciIoProtocolGuid, (VOID **)&Pci)) &&
        (Pci != NULL) &&
        !EFI_ERROR (Pci->GetLocation (Pci, &S, &B, &D, &F)) &&
        (S == Seg) && (B == Bus) && (D == Dev) && (F == Func))
    {
      Found = Pci;
      break;
    }
  }

  FreePool (Handles);
  return Found;
}

STATIC
int
LuaHwPciScan (
  IN lua_State  *L
  )
{
  lua_pushcfunction (L, LuaUefiCall);
  lua_pushstring (L, "pci_scan");
  lua_call (L, 1, 1);
  return 1;
}

STATIC
int
LuaHwPciRead (
  IN lua_State  *L
  )
{
  UINTN                   Bus    = (UINTN)LuaCheckUint64 (L, 1);
  UINTN                   Dev    = (UINTN)LuaCheckUint64 (L, 2);
  UINTN                   Func   = (UINTN)LuaCheckUint64 (L, 3);
  UINT32                  Off    = (UINT32)LuaCheckUint64 (L, 4);
  UINT32                  Width  = (UINT32)luaL_optinteger (L, 5, 32);
  UINTN                   Seg    = (UINTN)luaL_optinteger (L, 6, 0);
  EFI_PCI_IO_PROTOCOL     *Pci   = FindPciIoByBdf (Seg, Bus, Dev, Func);
  EFI_PCI_IO_PROTOCOL_WIDTH  Pw;
  UINT32                  Val    = 0;
  EFI_STATUS              St;

  if (Pci == NULL) {
    return LuaErrFmt (L, "PCI device %04u:%02u:%02u.%u not found", (UINT32)Seg, (UINT32)Bus, (UINT32)Dev, (UINT32)Func);
  }

  if (Width == 8)       Pw = EfiPciIoWidthUint8;
  else if (Width == 16) Pw = EfiPciIoWidthUint16;
  else if (Width == 32) Pw = EfiPciIoWidthUint32;
  else return luaL_error (L, "pci_read width must be 8, 16, or 32");

  St = Pci->Pci.Read (Pci, Pw, Off, 1, &Val);
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "pci_read failed: %r", St);
  }

  lua_pushinteger (L, (lua_Integer)Val);
  return 1;
}

STATIC
int
LuaHwPciWrite (
  IN lua_State  *L
  )
{
  UINTN                      Bus      = (UINTN)LuaCheckUint64 (L, 1);
  UINTN                      Dev      = (UINTN)LuaCheckUint64 (L, 2);
  UINTN                      Func     = (UINTN)LuaCheckUint64 (L, 3);
  UINT32                     Off      = (UINT32)LuaCheckUint64 (L, 4);
  UINT32                     Width    = (UINT32)LuaCheckUint64 (L, 5);
  UINT32                     Val      = (UINT32)LuaCheckUint64 (L, 6);
  UINTN                      Seg      = (UINTN)luaL_optinteger (L, 7, 0);
  EFI_PCI_IO_PROTOCOL        *Pci;
  EFI_PCI_IO_PROTOCOL_WIDTH  Pw;
  UINT32                     OldVal   = 0;
  BOOLEAN                    OldValid = FALSE;
  EFI_STATUS                 St;

  CheckWritable (L, "hw.pci_write");
  Pci = FindPciIoByBdf (Seg, Bus, Dev, Func);
  if (Pci == NULL) {
    return LuaErrFmt (L, "PCI device %04u:%02u:%02u.%u not found", (UINT32)Seg, (UINT32)Bus, (UINT32)Dev, (UINT32)Func);
  }

  if (Width == 8)       Pw = EfiPciIoWidthUint8;
  else if (Width == 16) Pw = EfiPciIoWidthUint16;
  else if (Width == 32) Pw = EfiPciIoWidthUint32;
  else return luaL_error (L, "pci_write width must be 8, 16, or 32");

  OldValid = !EFI_ERROR (Pci->Pci.Read (Pci, Pw, Off, 1, &OldVal));
  St       = Pci->Pci.Write (Pci, Pw, Off, 1, &Val);
  AgentAuditRecordPciWrite ((UINT16)Seg, (UINT8)Bus, (UINT8)Dev, (UINT8)Func, Off, Width, OldVal, Val, OldValid, !EFI_ERROR (St));
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "pci_write failed: %r", St);
  }

  lua_pushboolean (L, 1);
  return 1;
}

/* =========================================================================
 * Module: fs (multi-volume binary filesystem operations)
 * ========================================================================= */

STATIC
EFI_STATUS
OpenVolumeAndNormPath (
  IN  CONST CHAR8        *RawPath,
  OUT EFI_FILE_PROTOCOL  **OutRoot,
  OUT EFI_HANDLE         *OutFsHandle,
  OUT BOOLEAN            *OutIsDefaultEsp,
  OUT CHAR16             **OutPath16
  )
{
  CONST CHAR8                        *P;
  CONST CHAR8                        *Scan;
  INTN                               VolIdx = -1;
  CHAR8                              *Norm;
  UINTN                              I;
  EFI_STATUS                         St;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL    *Sfs = NULL;
  EFI_LOADED_IMAGE_PROTOCOL          *Li  = NULL;

  *OutRoot         = NULL;
  *OutFsHandle     = NULL;
  *OutIsDefaultEsp = FALSE;
  *OutPath16       = NULL;

  if ((RawPath == NULL) || (*RawPath == '\0') || (AgentAsciiStrStr (RawPath, "..") != NULL)) {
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
        VolIdx = Parsed;
        P      = Scan + 1;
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

      for (I = 0; P[I] != '\0'; I++) {
        CHAR8  Ch = (P[I] == '/') ? '\\' : P[I];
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

  if (AgentAsciiStrStr (Norm, "..") != NULL) {
    FreePool (Norm);
    return EFI_INVALID_PARAMETER;
  }

  St = AgentUtf8ToUcs2 (Norm, OutPath16);
  FreePool (Norm);
  if (EFI_ERROR (St) || (*OutPath16 == NULL)) {
    return EFI_OUT_OF_RESOURCES;
  }

  if (VolIdx < 0) {
    *OutIsDefaultEsp = TRUE;
    if (!EFI_ERROR (gBS->HandleProtocol (gImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Li)) &&
        (Li != NULL) && (Li->DeviceHandle != NULL))
    {
      *OutFsHandle = Li->DeviceHandle;
    }

    St = AgentOpenEspRoot (OutRoot);
    if (EFI_ERROR (St)) {
      FreePool (*OutPath16);
      *OutPath16 = NULL;
      return St;
    }

    return EFI_SUCCESS;
  }

  {
    EFI_HANDLE  *Handles = NULL;
    UINTN       Count    = 0;

    St = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
    if (EFI_ERROR (St) || (Handles == NULL) || ((UINTN)VolIdx >= Count)) {
      if (Handles != NULL) {
        FreePool (Handles);
      }

      FreePool (*OutPath16);
      *OutPath16 = NULL;
      return EFI_NOT_FOUND;
    }

    *OutFsHandle = Handles[VolIdx];
    St           = gBS->HandleProtocol (Handles[VolIdx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Sfs);
    FreePool (Handles);
    if (EFI_ERROR (St) || (Sfs == NULL)) {
      FreePool (*OutPath16);
      *OutPath16 = NULL;
      return EFI_NOT_FOUND;
    }

    St = Sfs->OpenVolume (Sfs, OutRoot);
    if (EFI_ERROR (St)) {
      FreePool (*OutPath16);
      *OutPath16 = NULL;
      return St;
    }
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
OpenPathRobust (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CONST CHAR16       *Path16,
  IN  UINT64             Mode,
  IN  UINT64             Attr,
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

  St = Root->Open (Root, OutFile, (CHAR16 *)Path16, Mode, Attr);
  if (!EFI_ERROR (St) && (*OutFile != NULL)) {
    return EFI_SUCCESS;
  }

  if ((StrCmp (Path16, L"\\") == 0) || (Path16[0] == L'\0')) {
    return St;
  }

  Copy = AllocateCopyPool ((StrLen (Path16) + 1) * sizeof (CHAR16), Path16);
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
    UINT64   SegMode;
    UINT64   SegAttr;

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

    Next    = NULL;
    SegMode = IsLast ? Mode : EFI_FILE_MODE_READ;
    SegAttr = IsLast ? Attr : 0;
    St      = Cur->Open (Cur, &Next, Seg, SegMode, SegAttr);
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
EFI_STATUS
GetFileInfoSafe (
  IN  EFI_FILE_PROTOCOL  *File,
  OUT EFI_FILE_INFO      **OutInfo
  )
{
  UINTN          InfoSz;
  EFI_FILE_INFO  *Fi;
  EFI_STATUS     St;

  *OutInfo = NULL;
  if (File == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  InfoSz = sizeof (EFI_FILE_INFO) + 512U;
  Fi     = AllocateZeroPool (InfoSz);
  if (Fi == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  St = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSz, Fi);
  if (St == EFI_BUFFER_TOO_SMALL) {
    FreePool (Fi);
    Fi = AllocateZeroPool (InfoSz + 64U);
    if (Fi == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    InfoSz += 64U;
    St = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSz, Fi);
  }

  if (EFI_ERROR (St)) {
    FreePool (Fi);
    return St;
  }

  *OutInfo = Fi;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EnsureParentDirs (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CONST CHAR16       *FilePath
  )
{
  CHAR16             *Buf;
  UINTN              Len;
  UINTN              I;
  EFI_FILE_PROTOCOL  *Dir;
  EFI_STATUS         St;

  Len = StrLen (FilePath);
  Buf = AllocateCopyPool ((Len + 1) * sizeof (CHAR16), FilePath);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (I = 1; I < Len; I++) {
    if (Buf[I] == L'\\') {
      Buf[I] = L'\0';
      Dir    = NULL;
      St     = Root->Open (Root, &Dir, Buf, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_DIRECTORY);
      if (!EFI_ERROR (St) && (Dir != NULL)) {
        Dir->Close (Dir);
      }

      Buf[I] = L'\\';
    }
  }

  FreePool (Buf);
  return EFI_SUCCESS;
}

STATIC
int
LuaFsVolumes (
  IN lua_State  *L
  )
{
  EFI_HANDLE                       *Handles = NULL;
  UINTN                            Count    = 0;
  UINTN                            I;
  EFI_STATUS                       St;

  St = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (St) || (Handles == NULL)) {
    lua_newtable (L);
    return 1;
  }

  lua_createtable (L, (int)Count, 0);
  for (I = 0; I < Count; I++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Sfs  = NULL;
    EFI_FILE_PROTOCOL                *Root = NULL;
    EFI_FILE_SYSTEM_INFO             *Info = NULL;
    UINTN                            InfoSz = 0;
    CHAR8                            NameBuf[16];
    CHAR8                            *LabelUtf8 = NULL;

    AsciiSPrint (NameBuf, sizeof (NameBuf), "fs%u:", (UINT32)I);
    lua_createtable (L, 0, 7);
    lua_pushinteger (L, (lua_Integer)I);
    lua_setfield (L, -2, "index");
    lua_pushstring (L, NameBuf);
    lua_setfield (L, -2, "name");
    PushDevicePathText (L, Handles[I]);
    lua_setfield (L, -2, "device_path");

    if (!EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Sfs)) &&
        (Sfs != NULL) && !EFI_ERROR (Sfs->OpenVolume (Sfs, &Root)) && (Root != NULL))
    {
      InfoSz = sizeof (EFI_FILE_SYSTEM_INFO) + 256U;
      Info   = AllocateZeroPool (InfoSz);
      if (Info != NULL) {
        St = Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &InfoSz, Info);
        if (St == EFI_BUFFER_TOO_SMALL) {
          FreePool (Info);
          InfoSz += 64U;
          Info    = AllocateZeroPool (InfoSz);
          if (Info != NULL) {
            St = Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &InfoSz, Info);
          }
        }

        if ((Info != NULL) && !EFI_ERROR (St)) {
          lua_pushinteger (L, (lua_Integer)(Info->VolumeSize / (1024ULL * 1024ULL)));
          lua_setfield (L, -2, "size_mb");
          lua_pushinteger (L, (lua_Integer)(Info->FreeSpace / (1024ULL * 1024ULL)));
          lua_setfield (L, -2, "free_mb");
          lua_pushboolean (L, Info->ReadOnly ? 1 : 0);
          lua_setfield (L, -2, "read_only");
          if (!EFI_ERROR (AgentUcs2ToUtf8 (Info->VolumeLabel, &LabelUtf8)) && (LabelUtf8 != NULL)) {
            lua_pushstring (L, LabelUtf8);
            lua_setfield (L, -2, "label");
            FreePool (LabelUtf8);
          }
        }

        if (Info != NULL) {
          FreePool (Info);
        }
      }

      Root->Close (Root);
    }

    lua_rawseti (L, -2, (lua_Integer)(I + 1));
  }

  FreePool (Handles);
  return 1;
}

STATIC
int
LuaFsList (
  IN lua_State  *L
  )
{
  CONST CHAR8        *RawPath = luaL_optstring (L, 1, "\\");
  EFI_FILE_PROTOCOL  *Root    = NULL;
  EFI_FILE_PROTOCOL  *Dir     = NULL;
  EFI_HANDLE         FsH      = NULL;
  BOOLEAN            IsEsp    = FALSE;
  CHAR16             *Path16  = NULL;
  EFI_STATUS         St;
  UINT8              *Buf;
  UINTN              BufSz    = 1024;
  int                Idx      = 1;

  St = OpenVolumeAndNormPath (RawPath, &Root, &FsH, &IsEsp, &Path16);
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "fs.list cannot open '%a': %r", RawPath, St);
  }

  if ((StrCmp (Path16, L"\\") == 0) || (StrCmp (Path16, L"") == 0)) {
    Dir = Root;
  } else {
    St = OpenPathRobust (Root, Path16, EFI_FILE_MODE_READ, 0, &Dir);
    if (EFI_ERROR (St) || (Dir == NULL)) {
      Root->Close (Root);
      FreePool (Path16);
      return LuaErrFmt (L, "fs.list failed for '%a': %r", RawPath, St);
    }
  }

  Buf = AllocateZeroPool (BufSz);
  if (Buf == NULL) {
    if (Dir != Root) Dir->Close (Dir);
    Root->Close (Root);
    FreePool (Path16);
    return luaL_error (L, "out of memory");
  }

  lua_newtable (L);
  for (;;) {
    UINTN           ReadSz = BufSz;
    EFI_FILE_INFO   *Fi;
    CHAR8           *NameUtf8 = NULL;

    St = Dir->Read (Dir, &ReadSz, Buf);
    if (St == EFI_BUFFER_TOO_SMALL) {
      FreePool (Buf);
      BufSz = ReadSz + 64;
      Buf   = AllocateZeroPool (BufSz);
      if (Buf == NULL) {
        break;
      }

      St = Dir->Read (Dir, &ReadSz, Buf);
    }

    if (EFI_ERROR (St) || (ReadSz == 0)) {
      break;
    }

    Fi = (EFI_FILE_INFO *)Buf;
    if ((StrCmp (Fi->FileName, L".") == 0) || (StrCmp (Fi->FileName, L"..") == 0)) {
      continue;
    }

    lua_createtable (L, 0, 3);
    if (!EFI_ERROR (AgentUcs2ToUtf8 (Fi->FileName, &NameUtf8)) && (NameUtf8 != NULL)) {
      lua_pushstring (L, NameUtf8);
      FreePool (NameUtf8);
    } else {
      lua_pushstring (L, "");
    }

    lua_setfield (L, -2, "name");
    lua_pushboolean (L, ((Fi->Attribute & EFI_FILE_DIRECTORY) != 0) ? 1 : 0);
    lua_setfield (L, -2, "is_dir");
    lua_pushinteger (L, (lua_Integer)Fi->FileSize);
    lua_setfield (L, -2, "size");
    lua_rawseti (L, -2, Idx++);
  }

  FreePool (Buf);
  if (Dir != Root) Dir->Close (Dir);
  Root->Close (Root);
  FreePool (Path16);
  return 1;
}

STATIC
int
LuaFsStat (
  IN lua_State  *L
  )
{
  CONST CHAR8        *RawPath = luaL_checkstring (L, 1);
  EFI_FILE_PROTOCOL  *Root    = NULL;
  EFI_FILE_PROTOCOL  *File    = NULL;
  EFI_HANDLE         FsH      = NULL;
  BOOLEAN            IsEsp    = FALSE;
  CHAR16             *Path16  = NULL;
  EFI_FILE_INFO      *Fi      = NULL;
  EFI_STATUS         St;

  St = OpenVolumeAndNormPath (RawPath, &Root, &FsH, &IsEsp, &Path16);
  if (EFI_ERROR (St)) {
    lua_createtable (L, 0, 1);
    lua_pushboolean (L, 0);
    lua_setfield (L, -2, "exists");
    return 1;
  }

  St = OpenPathRobust (Root, Path16, EFI_FILE_MODE_READ, 0, &File);
  if (EFI_ERROR (St) || (File == NULL)) {
    Root->Close (Root);
    FreePool (Path16);
    lua_createtable (L, 0, 1);
    lua_pushboolean (L, 0);
    lua_setfield (L, -2, "exists");
    return 1;
  }

  lua_createtable (L, 0, 3);
  lua_pushboolean (L, 1);
  lua_setfield (L, -2, "exists");

  if (!EFI_ERROR (GetFileInfoSafe (File, &Fi)) && (Fi != NULL)) {
    lua_pushboolean (L, ((Fi->Attribute & EFI_FILE_DIRECTORY) != 0) ? 1 : 0);
    lua_setfield (L, -2, "is_dir");
    lua_pushinteger (L, (lua_Integer)Fi->FileSize);
    lua_setfield (L, -2, "size");
    FreePool (Fi);
  }

  File->Close (File);
  Root->Close (Root);
  FreePool (Path16);
  return 1;
}

STATIC
int
LuaFsRead (
  IN lua_State  *L
  )
{
  CONST CHAR8        *RawPath = luaL_checkstring (L, 1);
  UINT64             Offset   = (lua_gettop (L) >= 2 && !lua_isnil (L, 2)) ? LuaCheckUint64 (L, 2) : 0ULL;
  BOOLEAN            HasLen   = (lua_gettop (L) >= 3 && !lua_isnil (L, 3));
  UINT64             ReqLen   = HasLen ? LuaCheckUint64 (L, 3) : LUA_FS_MAX_BYTES;
  EFI_FILE_PROTOCOL  *Root    = NULL;
  EFI_FILE_PROTOCOL  *File    = NULL;
  EFI_HANDLE         FsH      = NULL;
  BOOLEAN            IsEsp    = FALSE;
  CHAR16             *Path16  = NULL;
  EFI_FILE_INFO      *Fi      = NULL;
  UINT64             FileSize = 0;
  UINTN              ReadLen;
  UINT8              *Buf;
  EFI_STATUS         St;

  St = OpenVolumeAndNormPath (RawPath, &Root, &FsH, &IsEsp, &Path16);
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "fs.read cannot open '%a': %r", RawPath, St);
  }

  St = OpenPathRobust (Root, Path16, EFI_FILE_MODE_READ, 0, &File);
  if (EFI_ERROR (St) || (File == NULL)) {
    Root->Close (Root);
    FreePool (Path16);
    return LuaErrFmt (L, "fs.read failed to open '%a': %r", RawPath, St);
  }

  if (!EFI_ERROR (GetFileInfoSafe (File, &Fi)) && (Fi != NULL)) {
    FileSize = Fi->FileSize;
    FreePool (Fi);
  }

  {
    BOOLEAN  DirectFallback = (FileSize == 0) && (Offset == 0);

    if (!DirectFallback && (Offset >= FileSize)) {
      File->Close (File);
      Root->Close (Root);
      FreePool (Path16);
      lua_pushlstring (L, "", 0);
      return 1;
    }

    if (DirectFallback) {
      ReadLen = (ReqLen > LUA_FS_MAX_BYTES) ? (UINTN)LUA_FS_MAX_BYTES : (UINTN)ReqLen;
    } else {
      UINT64  Avail = FileSize - Offset;
      UINT64  Want  = (ReqLen < Avail) ? ReqLen : Avail;
      if (Want > LUA_FS_MAX_BYTES) {
        Want = LUA_FS_MAX_BYTES;
      }

      ReadLen = (UINTN)Want;
    }
  }

  Buf = AllocatePool ((ReadLen > 0) ? ReadLen : 1);
  if (Buf == NULL) {
    File->Close (File);
    Root->Close (Root);
    FreePool (Path16);
    return luaL_error (L, "out of memory");
  }

  if (Offset > 0) {
    File->SetPosition (File, Offset);
  }

  {
    UINTN  Got = ReadLen;
    St = File->Read (File, &Got, Buf);
    File->Close (File);
    Root->Close (Root);
    FreePool (Path16);
    if (EFI_ERROR (St)) {
      FreePool (Buf);
      return LuaErrFmt (L, "fs.read error: %r", St);
    }

    lua_pushlstring (L, (CONST CHAR8 *)Buf, (size_t)Got);
    FreePool (Buf);
    return 1;
  }
}

STATIC
int
LuaFsWrite (
  IN lua_State  *L
  )
{
  CONST CHAR8        *RawPath = luaL_checkstring (L, 1);
  size_t             Len      = 0;
  CONST UINT8        *Data    = (CONST UINT8 *)luaL_checklstring (L, 2, &Len);
  BOOLEAN            Append   = (lua_gettop (L) >= 3) ? (lua_toboolean (L, 3) != 0) : FALSE;
  EFI_FILE_PROTOCOL  *Root    = NULL;
  EFI_FILE_PROTOCOL  *File    = NULL;
  EFI_HANDLE         FsH      = NULL;
  BOOLEAN            IsEsp    = FALSE;
  CHAR16             *Path16  = NULL;
  BOOLEAN            Existed  = FALSE;
  UINT8              *OldData = NULL;
  UINTN              OldSize  = 0;
  EFI_STATUS         St;

  CheckWritable (L, "fs.write");
  if (Len > LUA_FS_MAX_BYTES) {
    return LuaErrFmt (L, "fs.write exceeds %u bytes limit", (UINT32)LUA_FS_MAX_BYTES);
  }

  St = OpenVolumeAndNormPath (RawPath, &Root, &FsH, &IsEsp, &Path16);
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "fs.write cannot open volume for '%a': %r", RawPath, St);
  }

  EnsureParentDirs (Root, Path16);

  if (IsEsp) {
    if (!EFI_ERROR (AgentReadFileFromEsp (Path16, 65536, (VOID **)&OldData, &OldSize))) {
      Existed = TRUE;
    }
  }

  if (Append) {
    St = OpenPathRobust (Root, Path16, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0, &File);
    if (!EFI_ERROR (St) && (File != NULL)) {
      File->SetPosition (File, 0xFFFFFFFFFFFFFFFFULL);
    }
  } else {
    EFI_FILE_PROTOCOL  *Old = NULL;
    if (!EFI_ERROR (OpenPathRobust (Root, Path16, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0, &Old)) && (Old != NULL)) {
      Old->Delete (Old);
    }

    St = OpenPathRobust (Root, Path16, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0, &File);
  }

  if (EFI_ERROR (St) || (File == NULL)) {
    if (OldData != NULL) FreePool (OldData);
    Root->Close (Root);
    FreePool (Path16);
    return LuaErrFmt (L, "fs.write failed to create '%a': %r", RawPath, St);
  }

  {
    UINTN  WriteSz = (UINTN)Len;
    St = (WriteSz > 0) ? File->Write (File, &WriteSz, (VOID *)Data) : EFI_SUCCESS;
    File->Flush (File);
    File->Close (File);
    Root->Close (Root);
    if (IsEsp) {
      AgentAuditRecordFsWrite (Path16, Existed, OldData, OldSize, (UINTN)Len, !EFI_ERROR (St));
    } else {
      CHAR8  Detail[128];
      AsciiSPrint (Detail, sizeof (Detail), "%a (%u B)", RawPath, (UINT32)Len);
      AgentAuditRecordGeneric ("lua_fs_write", Detail, !EFI_ERROR (St));
    }

    if (OldData != NULL) FreePool (OldData);
    FreePool (Path16);
    if (EFI_ERROR (St)) {
      return LuaErrFmt (L, "fs.write error: %r", St);
    }

    lua_pushinteger (L, (lua_Integer)WriteSz);
    return 1;
  }
}

STATIC
int
LuaFsMkdir (
  IN lua_State  *L
  )
{
  CONST CHAR8        *RawPath = luaL_checkstring (L, 1);
  EFI_FILE_PROTOCOL  *Root    = NULL;
  EFI_FILE_PROTOCOL  *Dir     = NULL;
  EFI_HANDLE         FsH      = NULL;
  BOOLEAN            IsEsp    = FALSE;
  CHAR16             *Path16  = NULL;
  EFI_STATUS         St;

  CheckWritable (L, "fs.mkdir");
  St = OpenVolumeAndNormPath (RawPath, &Root, &FsH, &IsEsp, &Path16);
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "fs.mkdir cannot open volume: %r", St);
  }

  EnsureParentDirs (Root, Path16);
  St = Root->Open (Root, &Dir, Path16, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_DIRECTORY);
  if (!EFI_ERROR (St) && (Dir != NULL)) {
    Dir->Close (Dir);
  }

  Root->Close (Root);
  AgentAuditRecordGeneric ("lua_fs_mkdir", RawPath, !EFI_ERROR (St));
  FreePool (Path16);
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "fs.mkdir failed: %r", St);
  }

  lua_pushboolean (L, 1);
  return 1;
}

STATIC
int
LuaFsDelete (
  IN lua_State  *L
  )
{
  CONST CHAR8        *RawPath = luaL_checkstring (L, 1);
  EFI_FILE_PROTOCOL  *Root    = NULL;
  EFI_FILE_PROTOCOL  *File    = NULL;
  EFI_HANDLE         FsH      = NULL;
  BOOLEAN            IsEsp    = FALSE;
  CHAR16             *Path16  = NULL;
  EFI_STATUS         St;

  CheckWritable (L, "fs.delete");
  St = OpenVolumeAndNormPath (RawPath, &Root, &FsH, &IsEsp, &Path16);
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "fs.delete cannot open volume: %r", St);
  }

  St = OpenPathRobust (Root, Path16, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0, &File);
  if (EFI_ERROR (St) || (File == NULL)) {
    Root->Close (Root);
    FreePool (Path16);
    return luaL_error (L, "fs.delete not found: '%s'", RawPath);
  }

  St = File->Delete (File);
  Root->Close (Root);
  AgentAuditRecordGeneric ("lua_fs_delete", RawPath, !EFI_ERROR (St));
  FreePool (Path16);
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "fs.delete failed: %r", St);
  }

  lua_pushboolean (L, 1);
  return 1;
}

STATIC
int
LuaFsCopy (
  IN lua_State  *L
  )
{
  CONST CHAR8        *SrcPath = luaL_checkstring (L, 1);
  CONST CHAR8        *DstPath = luaL_checkstring (L, 2);
  EFI_FILE_PROTOCOL  *SRoot = NULL, *DRoot = NULL, *SF = NULL, *DF = NULL, *Old = NULL;
  EFI_HANDLE         SFsh = NULL, DFsh = NULL;
  BOOLEAN            SIsp = FALSE, DIsp = FALSE;
  CHAR16             *SP16 = NULL, *DP16 = NULL;
  UINT8              *Buf  = NULL;
  UINT64             Total = 0;
  EFI_STATUS         St;

  CheckWritable (L, "fs.copy");
  St = OpenVolumeAndNormPath (SrcPath, &SRoot, &SFsh, &SIsp, &SP16);
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "fs.copy src volume error: %r", St);
  }

  St = OpenVolumeAndNormPath (DstPath, &DRoot, &DFsh, &DIsp, &DP16);
  if (EFI_ERROR (St)) {
    SRoot->Close (SRoot); FreePool (SP16);
    return LuaErrFmt (L, "fs.copy dst volume error: %r", St);
  }

  St = SRoot->Open (SRoot, &SF, SP16, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (St) || (SF == NULL)) {
    DRoot->Close (DRoot); FreePool (DP16);
    SRoot->Close (SRoot); FreePool (SP16);
    return LuaErrFmt (L, "fs.copy cannot open src '%a': %r", SrcPath, St);
  }

  EnsureParentDirs (DRoot, DP16);
  if (!EFI_ERROR (DRoot->Open (DRoot, &Old, DP16, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0)) && (Old != NULL)) {
    Old->Delete (Old);
  }

  St = DRoot->Open (DRoot, &DF, DP16, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
  if (EFI_ERROR (St) || (DF == NULL)) {
    SF->Close (SF);
    DRoot->Close (DRoot); FreePool (DP16);
    SRoot->Close (SRoot); FreePool (SP16);
    return LuaErrFmt (L, "fs.copy cannot create dst '%a': %r", DstPath, St);
  }

  Buf = AllocatePool (65536);
  if (Buf == NULL) {
    DF->Close (DF); SF->Close (SF);
    DRoot->Close (DRoot); FreePool (DP16);
    SRoot->Close (SRoot); FreePool (SP16);
    return luaL_error (L, "out of memory");
  }

  for (;;) {
    UINTN  Rn = 65536;
    UINTN  Wn;
    St = SF->Read (SF, &Rn, Buf);
    if (EFI_ERROR (St) || (Rn == 0)) {
      break;
    }

    Wn = Rn;
    St = DF->Write (DF, &Wn, Buf);
    if (EFI_ERROR (St)) {
      break;
    }

    Total += Wn;
    if (Total > (32ULL * 1024ULL * 1024ULL)) {
      break;
    }
  }

  DF->Flush (DF);
  FreePool (Buf);
  DF->Close (DF);
  SF->Close (SF);
  DRoot->Close (DRoot); FreePool (DP16);
  SRoot->Close (SRoot); FreePool (SP16);

  {
    CHAR8  Detail[160];
    AsciiSPrint (Detail, sizeof (Detail), "%a -> %a (%lu B)", SrcPath, DstPath, Total);
    AgentAuditRecordGeneric ("lua_fs_copy", Detail, !EFI_ERROR (St));
  }

  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "fs.copy failed: %r", St);
  }

  lua_pushinteger (L, (lua_Integer)Total);
  return 1;
}

/* =========================================================================
 * Module: disk (Block I/O enumeration & raw binary LBA R/W)
 * ========================================================================= */

STATIC
EFI_BLOCK_IO_PROTOCOL *
GetBlockIoByIndex (
  IN UINTN  Idx
  )
{
  EFI_HANDLE             *Handles = NULL;
  UINTN                  Count    = 0;
  EFI_BLOCK_IO_PROTOCOL  *Blk     = NULL;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles)) ||
      (Handles == NULL) || (Idx >= Count))
  {
    if (Handles != NULL) FreePool (Handles);
    return NULL;
  }

  gBS->HandleProtocol (Handles[Idx], &gEfiBlockIoProtocolGuid, (VOID **)&Blk);
  FreePool (Handles);
  return Blk;
}

STATIC
int
LuaDiskList (
  IN lua_State  *L
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles)) ||
      (Handles == NULL))
  {
    lua_newtable (L);
    return 1;
  }

  lua_createtable (L, (int)Count, 0);
  for (I = 0; I < Count; I++) {
    EFI_BLOCK_IO_PROTOCOL  *Blk = NULL;
    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiBlockIoProtocolGuid, (VOID **)&Blk)) ||
        (Blk == NULL) || (Blk->Media == NULL))
    {
      continue;
    }

    lua_createtable (L, 0, 8);
    lua_pushinteger (L, (lua_Integer)I);
    lua_setfield (L, -2, "index");
    lua_pushinteger (L, (lua_Integer)Blk->Media->BlockSize);
    lua_setfield (L, -2, "block_size");
    lua_pushinteger (L, (lua_Integer)Blk->Media->LastBlock);
    lua_setfield (L, -2, "last_lba");
    lua_pushinteger (L, (lua_Integer)(((Blk->Media->LastBlock + 1ULL) * Blk->Media->BlockSize) / (1024ULL * 1024ULL)));
    lua_setfield (L, -2, "size_mb");
    lua_pushboolean (L, Blk->Media->RemovableMedia ? 1 : 0);
    lua_setfield (L, -2, "removable");
    lua_pushboolean (L, Blk->Media->LogicalPartition ? 1 : 0);
    lua_setfield (L, -2, "logical_partition");
    lua_pushboolean (L, Blk->Media->ReadOnly ? 1 : 0);
    lua_setfield (L, -2, "read_only");
    PushDevicePathText (L, Handles[I]);
    lua_setfield (L, -2, "device_path");
    lua_rawseti (L, -2, (lua_Integer)(I + 1));
  }

  FreePool (Handles);
  return 1;
}

STATIC
int
LuaDiskRead (
  IN lua_State  *L
  )
{
  UINTN                  Idx   = (UINTN)LuaCheckUint64 (L, 1);
  UINT64                 Lba   = LuaCheckUint64 (L, 2);
  UINTN                  Count = (UINTN)luaL_optinteger (L, 3, 1);
  EFI_BLOCK_IO_PROTOCOL  *Blk  = GetBlockIoByIndex (Idx);
  UINTN                  Total;
  UINT8                  *Buf;
  EFI_STATUS             St;

  if ((Blk == NULL) || (Blk->Media == NULL) || (Blk->Media->BlockSize == 0)) {
    return LuaErrFmt (L, "disk #%u not found", (UINT32)Idx);
  }

  Total = Count * Blk->Media->BlockSize;
  if ((Count == 0) || (Total > LUA_DISK_MAX_BYTES)) {
    return LuaErrFmt (L, "disk.read size exceeds %u bytes", (UINT32)LUA_DISK_MAX_BYTES);
  }

  Buf = AllocatePool (Total);
  if (Buf == NULL) {
    return luaL_error (L, "out of memory");
  }

  St = Blk->ReadBlocks (Blk, Blk->Media->MediaId, Lba, Total, Buf);
  if (EFI_ERROR (St)) {
    FreePool (Buf);
    return LuaErrFmt (L, "disk.read failed: %r", St);
  }

  lua_pushlstring (L, (CONST CHAR8 *)Buf, (size_t)Total);
  FreePool (Buf);
  return 1;
}

STATIC
int
LuaDiskWrite (
  IN lua_State  *L
  )
{
  UINTN                  Idx   = (UINTN)LuaCheckUint64 (L, 1);
  UINT64                 Lba   = LuaCheckUint64 (L, 2);
  size_t                 Len   = 0;
  CONST UINT8            *Data = (CONST UINT8 *)luaL_checklstring (L, 3, &Len);
  EFI_BLOCK_IO_PROTOCOL  *Blk;
  EFI_STATUS             St;
  CHAR8                  Detail[96];

  CheckWritable (L, "disk.write");
  Blk = GetBlockIoByIndex (Idx);
  if ((Blk == NULL) || (Blk->Media == NULL) || (Blk->Media->BlockSize == 0)) {
    return LuaErrFmt (L, "disk #%u not found", (UINT32)Idx);
  }

  if ((Len == 0) || (Len > LUA_DISK_MAX_BYTES) || ((Len % Blk->Media->BlockSize) != 0)) {
    return LuaErrFmt (L, "disk.write length must be non-zero multiple of block size %u (max %u)", (UINT32)Blk->Media->BlockSize, (UINT32)LUA_DISK_MAX_BYTES);
  }

  St = Blk->WriteBlocks (Blk, Blk->Media->MediaId, Lba, (UINTN)Len, (VOID *)Data);
  AsciiSPrint (Detail, sizeof (Detail), "disk=%u lba=%lu len=%u", (UINT32)Idx, Lba, (UINT32)Len);
  AgentAuditRecordGeneric ("lua_disk_write", Detail, !EFI_ERROR (St));
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "disk.write failed: %r", St);
  }

  lua_pushboolean (L, 1);
  return 1;
}

/* =========================================================================
 * Module: efi (Core services, handles/protocols, start_image, NVRAM, ACPI)
 * ========================================================================= */

typedef struct {
  CONST CHAR8     *Name;
  CONST EFI_GUID  *Guid;
} KNOWN_PROTO_MAP;

STATIC CONST KNOWN_PROTO_MAP  mKnownProtos[] = {
  { "pci",           &gEfiPciIoProtocolGuid },
  { "blockio",       &gEfiBlockIoProtocolGuid },
  { "fs",            &gEfiSimpleFileSystemProtocolGuid },
  { "gop",           &gEfiGraphicsOutputProtocolGuid },
  { "snp",           &gEfiSimpleNetworkProtocolGuid },
  { "http",          &gEfiHttpProtocolGuid },
  { "tls",           &gEfiTlsProtocolGuid },
  { "usb",           &gEfiUsbIoProtocolGuid },
  { "hii",           &gEfiHiiDatabaseProtocolGuid },
  { "loaded_image",  &gEfiLoadedImageProtocolGuid },
  { "device_path",   &gEfiDevicePathProtocolGuid },
  { "con_out",       &gEfiSimpleTextOutProtocolGuid },
  { "con_in",        &gEfiSimpleTextInProtocolGuid }
};

STATIC
CONST CHAR8 *
LookupProtoName (
  IN CONST EFI_GUID  *Guid
  )
{
  UINTN  I;
  for (I = 0; I < (sizeof (mKnownProtos) / sizeof (mKnownProtos[0])); I++) {
    if (CompareGuid (Guid, mKnownProtos[I].Guid)) {
      return mKnownProtos[I].Name;
    }
  }

  return NULL;
}

STATIC
BOOLEAN
ResolveProtoGuid (
  IN  CONST CHAR8  *NameOrGuid,
  OUT EFI_GUID     *OutGuid
  )
{
  UINTN  I;
  for (I = 0; I < (sizeof (mKnownProtos) / sizeof (mKnownProtos[0])); I++) {
    if (AgentAsciiStriCmp (NameOrGuid, mKnownProtos[I].Name) == 0) {
      CopyGuid (OutGuid, mKnownProtos[I].Guid);
      return TRUE;
    }
  }

  return ParseGuidStr (NameOrGuid, OutGuid);
}

STATIC
int
LuaEfiInfo (
  IN lua_State  *L
  )
{
  CHAR8  *Vendor = NULL;

  lua_createtable (L, 0, 5);
  lua_pushinteger (L, (lua_Integer)(gST->Hdr.Revision >> 16));
  lua_setfield (L, -2, "uefi_major");
  lua_pushinteger (L, (lua_Integer)(gST->Hdr.Revision & 0xFFFF));
  lua_setfield (L, -2, "uefi_minor");
  lua_pushinteger (L, (lua_Integer)gST->FirmwareRevision);
  lua_setfield (L, -2, "fw_rev");

  {
    CHAR8  RevStr[24];
    AsciiSPrint (RevStr, sizeof (RevStr), "%u.%u", (UINT32)(gST->Hdr.Revision >> 16), (UINT32)(gST->Hdr.Revision & 0xFFFF));
    lua_pushstring (L, RevStr);
    lua_setfield (L, -2, "uefi_rev");
  }

  if ((gST->FirmwareVendor != NULL) && !EFI_ERROR (AgentUcs2ToUtf8 (gST->FirmwareVendor, &Vendor)) && (Vendor != NULL)) {
    lua_pushstring (L, Vendor);
    FreePool (Vendor);
  } else {
    lua_pushstring (L, "");
  }

  lua_setfield (L, -2, "vendor");
  return 1;
}

STATIC
int
LuaEfiTime (
  IN lua_State  *L
  )
{
  EFI_TIME  T;
  ZeroMem (&T, sizeof (T));
  gRT->GetTime (&T, NULL);

  lua_createtable (L, 0, 8);
  lua_pushinteger (L, T.Year);       lua_setfield (L, -2, "year");
  lua_pushinteger (L, T.Month);      lua_setfield (L, -2, "month");
  lua_pushinteger (L, T.Day);        lua_setfield (L, -2, "day");
  lua_pushinteger (L, T.Hour);       lua_setfield (L, -2, "hour");
  lua_pushinteger (L, T.Minute);     lua_setfield (L, -2, "minute");
  lua_pushinteger (L, T.Second);     lua_setfield (L, -2, "second");
  lua_pushinteger (L, T.Nanosecond); lua_setfield (L, -2, "nanosecond");
  lua_pushinteger (L, T.TimeZone);   lua_setfield (L, -2, "timezone");
  return 1;
}

STATIC
int
LuaEfiStall (
  IN lua_State  *L
  )
{
  LUA_EXEC_CTX  *Ctx = GetLuaCtx (L);
  UINT64        Us   = LuaCheckUint64 (L, 1);

  if (Us > 10000000ULL) {
    Us = 10000000ULL;
  }

  while (Us > 0) {
    UINTN  Chunk = (Us > 50000ULL) ? 50000U : (UINTN)Us;
    gBS->Stall (Chunk);
    Us -= Chunk;
    if ((Ctx != NULL) && (Ctx->WatchdogTimer != NULL) && (gBS->CheckEvent (Ctx->WatchdogTimer) == EFI_SUCCESS)) {
      Ctx->TimedOut = TRUE;
      return luaL_error (L, "Lua execution timed out during stall");
    }

    if (AgentUiPollCancel (NULL)) {
      if (Ctx != NULL) Ctx->Cancelled = TRUE;
      return luaL_error (L, "Lua execution cancelled by user");
    }
  }

  return 0;
}

STATIC
int
LuaEfiHandles (
  IN lua_State  *L
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       MaxEmit;
  UINTN       I;
  EFI_STATUS  St;

  if ((lua_gettop (L) >= 1) && !lua_isnil (L, 1)) {
    CONST CHAR8  *Filter = luaL_checkstring (L, 1);
    EFI_GUID     Guid;
    if (!ResolveProtoGuid (Filter, &Guid)) {
      return luaL_error (L, "unknown protocol name or invalid GUID: '%s'", Filter);
    }

    St = gBS->LocateHandleBuffer (ByProtocol, &Guid, NULL, &Count, &Handles);
  } else {
    St = gBS->LocateHandleBuffer (AllHandles, NULL, NULL, &Count, &Handles);
  }

  if (EFI_ERROR (St) || (Handles == NULL)) {
    lua_newtable (L);
    return 1;
  }

  MaxEmit = (Count > LUA_MAX_HANDLES_RET) ? LUA_MAX_HANDLES_RET : Count;
  lua_createtable (L, (int)MaxEmit, 0);
  for (I = 0; I < MaxEmit; I++) {
    EFI_GUID  **Protos = NULL;
    UINTN     PCount   = 0;

    lua_createtable (L, 0, 3);
    lua_pushinteger (L, (lua_Integer)(UINTN)Handles[I]);
    lua_setfield (L, -2, "handle");
    PushDevicePathText (L, Handles[I]);
    lua_setfield (L, -2, "device_path");
    if (!EFI_ERROR (gBS->ProtocolsPerHandle (Handles[I], &Protos, &PCount)) && (Protos != NULL)) {
      lua_pushinteger (L, (lua_Integer)PCount);
      lua_setfield (L, -2, "protocol_count");
      FreePool (Protos);
    } else {
      lua_pushinteger (L, 0);
      lua_setfield (L, -2, "protocol_count");
    }

    lua_rawseti (L, -2, (lua_Integer)(I + 1));
  }

  FreePool (Handles);
  return 1;
}

STATIC
int
LuaEfiProtocols (
  IN lua_State  *L
  )
{
  EFI_HANDLE  Handle = (EFI_HANDLE)(UINTN)LuaCheckUint64 (L, 1);
  EFI_GUID    **Protos = NULL;
  UINTN       PCount   = 0;
  UINTN       I;
  EFI_STATUS  St;

  St = gBS->ProtocolsPerHandle (Handle, &Protos, &PCount);
  if (EFI_ERROR (St) || (Protos == NULL)) {
    return LuaErrFmt (L, "efi.protocols failed: %r", St);
  }

  lua_createtable (L, (int)PCount, 0);
  for (I = 0; I < PCount; I++) {
    CHAR8        GStr[40];
    CONST CHAR8  *Name = LookupProtoName (Protos[I]);

    FormatGuidStr (Protos[I], GStr, sizeof (GStr));
    lua_createtable (L, 0, 2);
    lua_pushstring (L, GStr);
    lua_setfield (L, -2, "guid");
    if (Name != NULL) {
      lua_pushstring (L, Name);
      lua_setfield (L, -2, "name");
    }

    lua_rawseti (L, -2, (lua_Integer)(I + 1));
  }

  FreePool (Protos);
  return 1;
}

/* Console capture wrapper for efi.start_image (zero Shell protocol dependency) */
typedef struct {
  UINT32                           Signature;
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  ConOut;
  EFI_SIMPLE_TEXT_OUTPUT_MODE      ModeData;
  EFI_SIMPLE_TEXT_INPUT_PROTOCOL   ConIn;
  UINT32                           ConInReads;
  AGENT_STRBUF                     Buffer;
  BOOLEAN                          Truncated;
} IMG_CAPTURE_CTX;

#define IMG_CAP_SIG   SIGNATURE_32 ('L', 'C', 'A', 'P')
#define IMG_FROM_OUT(P)  CR ((P), IMG_CAPTURE_CTX, ConOut, IMG_CAP_SIG)
#define IMG_FROM_IN(P)   CR ((P), IMG_CAPTURE_CTX, ConIn, IMG_CAP_SIG)

STATIC EFI_STATUS EFIAPI ImgCapReset (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN BOOLEAN Ext) {
  IMG_CAPTURE_CTX *C = IMG_FROM_OUT (This);
  (VOID)Ext; C->ModeData.CursorColumn = 0; C->ModeData.CursorRow = 0; return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI ImgCapOutput (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN CHAR16 *Str) {
  IMG_CAPTURE_CTX *C = IMG_FROM_OUT (This);
  CONST CHAR16    *P;
  CHAR8           U8[4];
  if ((Str == NULL) || C->Truncated) return EFI_SUCCESS;
  for (P = Str; *P != L'\0'; P++) {
    UINT16 Ch = (UINT16)*P;
    if (Ch == L'\r') { C->ModeData.CursorColumn = 0; continue; }
    if (Ch == L'\b') { if (C->ModeData.CursorColumn > 0) C->ModeData.CursorColumn--; continue; }
    if (C->Buffer.Length >= LUA_IMAGE_CAP_MAX_BYTES) { C->Truncated = TRUE; return EFI_DEVICE_ERROR; }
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

STATIC EFI_STATUS EFIAPI ImgCapTest (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN CHAR16 *Str) { (VOID)This; (VOID)Str; return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI ImgCapQuery (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN UINTN Mode, OUT UINTN *Cols, OUT UINTN *Rows) {
  (VOID)This; if (Mode != 0) return EFI_UNSUPPORTED;
  if (Cols != NULL) *Cols = LUA_IMAGE_CAP_COLS;
  if (Rows != NULL) *Rows = LUA_IMAGE_CAP_ROWS;
  return EFI_SUCCESS;
}
STATIC EFI_STATUS EFIAPI ImgCapSetMode (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN UINTN Mode) { (VOID)This; return (Mode == 0) ? EFI_SUCCESS : EFI_UNSUPPORTED; }
STATIC EFI_STATUS EFIAPI ImgCapSetAttr (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN UINTN Attr) { IMG_CAPTURE_CTX *C = IMG_FROM_OUT (This); C->ModeData.Attribute = (INT32)Attr; return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI ImgCapClear (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This) { IMG_CAPTURE_CTX *C = IMG_FROM_OUT (This); C->ModeData.CursorColumn = 0; C->ModeData.CursorRow = 0; return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI ImgCapSetPos (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN UINTN Col, IN UINTN Row) {
  IMG_CAPTURE_CTX *C = IMG_FROM_OUT (This);
  if ((Col >= LUA_IMAGE_CAP_COLS) || (Row >= LUA_IMAGE_CAP_ROWS)) return EFI_UNSUPPORTED;
  C->ModeData.CursorColumn = (INT32)Col; C->ModeData.CursorRow = (INT32)Row; return EFI_SUCCESS;
}
STATIC EFI_STATUS EFIAPI ImgCapEnableCursor (IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, IN BOOLEAN Vis) { IMG_CAPTURE_CTX *C = IMG_FROM_OUT (This); C->ModeData.CursorVisible = Vis; return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI ImgCapInReset (IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, IN BOOLEAN Ext) { IMG_CAPTURE_CTX *C = IMG_FROM_IN (This); (VOID)Ext; C->ConInReads = 0; return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI ImgCapInRead (IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL *This, OUT EFI_INPUT_KEY *Key) {
  IMG_CAPTURE_CTX *C = IMG_FROM_IN (This);
  if (Key == NULL) return EFI_INVALID_PARAMETER;
  C->ConInReads++;
  if (C->ConInReads > 4) return EFI_DEVICE_ERROR;
  Key->ScanCode = SCAN_NULL; Key->UnicodeChar = L'q'; return EFI_SUCCESS;
}
STATIC VOID EFIAPI ImgCapWaitNotify (IN EFI_EVENT Ev, IN VOID *Ctx) { (VOID)Ctx; gBS->SignalEvent (Ev); }

STATIC
VOID
UpdateStCrc (
  VOID
  )
{
  gST->Hdr.CRC32 = 0;
  gBS->CalculateCrc32 ((UINT8 *)&gST->Hdr, gST->Hdr.HeaderSize, &gST->Hdr.CRC32);
}

STATIC
int
LuaEfiStartImage (
  IN lua_State  *L
  )
{
  CONST CHAR8                      *RawPath   = luaL_checkstring (L, 1);
  CONST CHAR8                      *ArgsUtf8  = luaL_optstring (L, 2, "");
  EFI_FILE_PROTOCOL                *Root      = NULL;
  EFI_HANDLE                       FsHandle   = NULL;
  BOOLEAN                          IsEsp      = FALSE;
  CHAR16                           *Path16    = NULL;
  EFI_DEVICE_PATH_PROTOCOL         *DevPath   = NULL;
  EFI_HANDLE                       ImgHandle  = NULL;
  EFI_LOADED_IMAGE_PROTOCOL        *LoadedImg = NULL;
  CHAR16                           *Args16    = NULL;
  CHAR16                           *OptBuf    = NULL;
  IMG_CAPTURE_CTX                  *Cap       = NULL;
  EFI_HANDLE                       CapOutH    = NULL, CapInH = NULL;
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *OrigOut   = NULL, *OrigErr = NULL;
  EFI_HANDLE                       OrigOutH   = NULL, OrigErrH = NULL, OrigInH = NULL;
  EFI_SIMPLE_TEXT_INPUT_PROTOCOL   *OrigIn    = NULL;
  BOOLEAN                          Swapped    = FALSE;
  EFI_STATUS                       LoadSt;
  EFI_STATUS                       StartSt    = EFI_SUCCESS;
  CHAR8                            StText[64];

  CheckWritable (L, "efi.start_image");
  LoadSt = OpenVolumeAndNormPath (RawPath, &Root, &FsHandle, &IsEsp, &Path16);
  if (EFI_ERROR (LoadSt) || (FsHandle == NULL)) {
    if (Root != NULL) Root->Close (Root);
    if (Path16 != NULL) FreePool (Path16);
    return LuaErrFmt (L, "efi.start_image cannot resolve volume for '%a': %r", RawPath, LoadSt);
  }

  Root->Close (Root);
  DevPath = FileDevicePath (FsHandle, Path16);
  if (DevPath == NULL) {
    FreePool (Path16);
    return luaL_error (L, "efi.start_image FileDevicePath failed");
  }

  LoadSt = gBS->LoadImage (FALSE, gImageHandle, DevPath, NULL, 0, &ImgHandle);
  FreePool (DevPath);
  if (EFI_ERROR (LoadSt) || (ImgHandle == NULL)) {
    FreePool (Path16);
    AgentAuditRecordGeneric ("lua_start_image", RawPath, FALSE);
    return LuaErrFmt (L, "efi.start_image LoadImage failed for '%a': %r", RawPath, LoadSt);
  }

  if ((ArgsUtf8 != NULL) && (*ArgsUtf8 != '\0') &&
      !EFI_ERROR (gBS->HandleProtocol (ImgHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImg)) &&
      (LoadedImg != NULL))
  {
    if (!EFI_ERROR (AgentUtf8ToUcs2 (ArgsUtf8, &Args16)) && (Args16 != NULL)) {
      UINTN  OptSz = (StrLen (Path16) + StrLen (Args16) + 4) * sizeof (CHAR16);
      OptBuf = AllocateZeroPool (OptSz);
      if (OptBuf != NULL) {
        UnicodeSPrint (OptBuf, OptSz, L"%s %s", Path16, Args16);
        LoadedImg->LoadOptions     = OptBuf;
        LoadedImg->LoadOptionsSize = (UINT32)StrSize (OptBuf);
      }

      FreePool (Args16);
    }
  }

  Cap = AllocateZeroPool (sizeof (*Cap));
  if (Cap != NULL) {
    Cap->Signature        = IMG_CAP_SIG;
    Cap->ModeData.MaxMode = 1;
    Cap->ModeData.Attribute = EFI_TEXT_ATTR (EFI_LIGHTGRAY, EFI_BLACK);
    Cap->ConOut.Reset             = ImgCapReset;
    Cap->ConOut.OutputString      = ImgCapOutput;
    Cap->ConOut.TestString        = ImgCapTest;
    Cap->ConOut.QueryMode         = ImgCapQuery;
    Cap->ConOut.SetMode           = ImgCapSetMode;
    Cap->ConOut.SetAttribute      = ImgCapSetAttr;
    Cap->ConOut.ClearScreen       = ImgCapClear;
    Cap->ConOut.SetCursorPosition = ImgCapSetPos;
    Cap->ConOut.EnableCursor      = ImgCapEnableCursor;
    Cap->ConOut.Mode              = &Cap->ModeData;
    Cap->ConIn.Reset              = ImgCapInReset;
    Cap->ConIn.ReadKeyStroke      = ImgCapInRead;

    if (!EFI_ERROR (AgentStrBufInit (&Cap->Buffer, 512)) &&
        !EFI_ERROR (gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, ImgCapWaitNotify, Cap, &Cap->ConIn.WaitForKey)) &&
        !EFI_ERROR (gBS->InstallProtocolInterface (&CapOutH, &gEfiSimpleTextOutProtocolGuid, EFI_NATIVE_INTERFACE, &Cap->ConOut)) &&
        !EFI_ERROR (gBS->InstallProtocolInterface (&CapInH, &gEfiSimpleTextInProtocolGuid, EFI_NATIVE_INTERFACE, &Cap->ConIn)))
    {
      OrigOut  = gST->ConOut;  OrigOutH = gST->ConsoleOutHandle;
      OrigErr  = gST->StdErr;  OrigErrH = gST->StandardErrorHandle;
      OrigIn   = gST->ConIn;   OrigInH  = gST->ConsoleInHandle;
      gST->ConOut = &Cap->ConOut; gST->ConsoleOutHandle    = CapOutH;
      gST->StdErr = &Cap->ConOut; gST->StandardErrorHandle = CapOutH;
      gST->ConIn  = &Cap->ConIn;  gST->ConsoleInHandle     = CapInH;
      UpdateStCrc ();
      Swapped = TRUE;
    }
  }

  {
    UINTN   ExitDataSz = 0;
    CHAR16  *ExitData  = NULL;
    StartSt = gBS->StartImage (ImgHandle, &ExitDataSz, &ExitData);
    if (ExitData != NULL) {
      FreePool (ExitData);
    }
  }

  if (Swapped) {
    gST->ConOut = OrigOut; gST->ConsoleOutHandle    = OrigOutH;
    gST->StdErr = OrigErr; gST->StandardErrorHandle = OrigErrH;
    gST->ConIn  = OrigIn;  gST->ConsoleInHandle     = OrigInH;
    UpdateStCrc ();
  }

  if (CapInH != NULL) gBS->UninstallProtocolInterface (CapInH, &gEfiSimpleTextInProtocolGuid, &Cap->ConIn);
  if (CapOutH != NULL) gBS->UninstallProtocolInterface (CapOutH, &gEfiSimpleTextOutProtocolGuid, &Cap->ConOut);
  if ((Cap != NULL) && (Cap->ConIn.WaitForKey != NULL)) gBS->CloseEvent (Cap->ConIn.WaitForKey);
  if (OptBuf != NULL) FreePool (OptBuf);
  FreePool (Path16);

  AgentAuditRecordGeneric ("lua_start_image", RawPath, !EFI_ERROR (StartSt));
  AsciiSPrint (StText, sizeof (StText), "%r", StartSt);
  lua_createtable (L, 0, 4);
  lua_pushstring (L, StText);
  lua_setfield (L, -2, "status");
  lua_pushinteger (L, (lua_Integer)StartSt);
  lua_setfield (L, -2, "exit_code");
  lua_pushlstring (L, ((Cap != NULL) && (Cap->Buffer.Data != NULL)) ? Cap->Buffer.Data : "", (Cap != NULL) ? (size_t)Cap->Buffer.Length : 0);
  lua_setfield (L, -2, "output");
  lua_pushboolean (L, ((Cap != NULL) && Cap->Truncated) ? 1 : 0);
  lua_setfield (L, -2, "truncated");

  if (Cap != NULL) {
    AgentStrBufFree (&Cap->Buffer);
    FreePool (Cap);
  }

  return 1;
}

STATIC
int
LuaEfiConnect (
  IN lua_State  *L
  )
{
  BOOLEAN  Recursive = (lua_gettop (L) >= 2) ? (lua_toboolean (L, 2) != 0) : TRUE;
  UINTN    Connected = 0;

  CheckWritable (L, "efi.connect");
  if ((lua_gettop (L) >= 1) && !lua_isnil (L, 1)) {
    EFI_HANDLE  H  = (EFI_HANDLE)(UINTN)LuaCheckUint64 (L, 1);
    EFI_STATUS  St = gBS->ConnectController (H, NULL, NULL, Recursive);
    AgentAuditRecordGeneric ("lua_efi_connect", "single", !EFI_ERROR (St));
    lua_pushboolean (L, !EFI_ERROR (St) ? 1 : 0);
    return 1;
  }

  {
    EFI_HANDLE  *Handles = NULL;
    UINTN       Count    = 0;
    UINTN       I;
    if (!EFI_ERROR (gBS->LocateHandleBuffer (AllHandles, NULL, NULL, &Count, &Handles)) && (Handles != NULL)) {
      for (I = 0; I < Count; I++) {
        if (!EFI_ERROR (gBS->ConnectController (Handles[I], NULL, NULL, Recursive))) {
          Connected++;
        }
      }

      FreePool (Handles);
    }
  }

  AgentAuditRecordGeneric ("lua_efi_connect", "all", TRUE);
  lua_pushinteger (L, (lua_Integer)Connected);
  return 1;
}

STATIC
int
LuaEfiDisconnect (
  IN lua_State  *L
  )
{
  EFI_HANDLE  H  = (EFI_HANDLE)(UINTN)LuaCheckUint64 (L, 1);
  EFI_STATUS  St;

  CheckWritable (L, "efi.disconnect");
  St = gBS->DisconnectController (H, NULL, NULL);
  AgentAuditRecordGeneric ("lua_efi_disconnect", "single", !EFI_ERROR (St));
  lua_pushboolean (L, !EFI_ERROR (St) ? 1 : 0);
  return 1;
}

STATIC
int
LuaEfiNvramList (
  IN lua_State  *L
  )
{
  CONST CHAR8  *Prefix  = luaL_optstring (L, 1, "");
  UINTN        NameSz   = 256;
  CHAR16       *Name    = AllocateZeroPool (NameSz);
  EFI_GUID     Guid     = { 0 };
  UINTN        Idx      = 1;
  UINTN        Safety   = 0;

  if (Name == NULL) {
    return luaL_error (L, "out of memory");
  }

  lua_newtable (L);
  while (Safety++ < 1024) {
    UINTN       CurSz = NameSz;
    EFI_STATUS  St    = gRT->GetNextVariableName (&CurSz, Name, &Guid);
    if (St == EFI_BUFFER_TOO_SMALL) {
      CHAR16  *NewName = AllocateZeroPool (CurSz + 64);
      if (NewName == NULL) break;
      CopyMem (NewName, Name, NameSz);
      FreePool (Name);
      Name   = NewName;
      NameSz = CurSz + 64;
      St     = gRT->GetNextVariableName (&CurSz, Name, &Guid);
    }

    if (EFI_ERROR (St)) {
      break;
    }

    {
      CHAR8   *Utf8 = NULL;
      CHAR8   GStr[40];
      UINT32  Attr  = 0;
      UINTN   DSz   = 0;

      if (EFI_ERROR (AgentUcs2ToUtf8 (Name, &Utf8)) || (Utf8 == NULL)) {
        continue;
      }

      if ((*Prefix != '\0') && (AgentAsciiStrniCmp (Utf8, Prefix, AsciiStrLen (Prefix)) != 0)) {
        FreePool (Utf8);
        continue;
      }

      gRT->GetVariable (Name, &Guid, &Attr, &DSz, NULL);
      FormatGuidStr (&Guid, GStr, sizeof (GStr));

      lua_createtable (L, 0, 4);
      lua_pushstring (L, Utf8);
      lua_setfield (L, -2, "name");
      lua_pushstring (L, GStr);
      lua_setfield (L, -2, "guid");
      lua_pushinteger (L, (lua_Integer)DSz);
      lua_setfield (L, -2, "size");
      lua_pushinteger (L, (lua_Integer)Attr);
      lua_setfield (L, -2, "attr");
      lua_rawseti (L, -2, (lua_Integer)Idx++);
      FreePool (Utf8);
    }
  }

  FreePool (Name);
  return 1;
}

STATIC
int
LuaEfiNvramGet (
  IN lua_State  *L
  )
{
  CONST CHAR8  *NameUtf8 = luaL_checkstring (L, 1);
  CONST CHAR8  *GuidStr  = (lua_gettop (L) >= 2 && !lua_isnil (L, 2)) ? luaL_checkstring (L, 2) : NULL;
  CHAR16       *Name16   = NULL;
  EFI_GUID     Guid      = gEfiGlobalVariableGuid;
  UINT32       Attr      = 0;
  UINTN        Sz        = 0;
  UINT8        *Buf      = NULL;
  EFI_STATUS   St;
  CHAR8        GStr[40];

  if ((GuidStr != NULL) && !ParseGuidStr (GuidStr, &Guid)) {
    return luaL_error (L, "invalid GUID '%s'", GuidStr);
  }

  if (EFI_ERROR (AgentUtf8ToUcs2 (NameUtf8, &Name16)) || (Name16 == NULL)) {
    return luaL_error (L, "out of memory");
  }

  St = gRT->GetVariable (Name16, &Guid, &Attr, &Sz, NULL);
  if ((St != EFI_BUFFER_TOO_SMALL) && EFI_ERROR (St)) {
    FreePool (Name16);
    lua_pushnil (L);
    return 1;
  }

  Buf = AllocatePool ((Sz > 0) ? Sz : 1);
  if (Buf == NULL) {
    FreePool (Name16);
    return luaL_error (L, "out of memory");
  }

  St = gRT->GetVariable (Name16, &Guid, &Attr, &Sz, Buf);
  FreePool (Name16);
  if (EFI_ERROR (St)) {
    FreePool (Buf);
    lua_pushnil (L);
    return 1;
  }

  FormatGuidStr (&Guid, GStr, sizeof (GStr));
  lua_pushlstring (L, (CONST CHAR8 *)Buf, (size_t)Sz);
  lua_pushinteger (L, (lua_Integer)Attr);
  lua_pushstring (L, GStr);
  FreePool (Buf);
  return 3;
}

STATIC
int
LuaEfiNvramSet (
  IN lua_State  *L
  )
{
  CONST CHAR8  *NameUtf8 = luaL_checkstring (L, 1);
  BOOLEAN      IsDelete  = lua_isnil (L, 2);
  size_t       Len       = 0;
  CONST UINT8  *Data     = IsDelete ? NULL : (CONST UINT8 *)luaL_checklstring (L, 2, &Len);
  CONST CHAR8  *GuidStr  = (lua_gettop (L) >= 3 && !lua_isnil (L, 3)) ? luaL_checkstring (L, 3) : NULL;
  UINT32       Attr      = (UINT32)((lua_gettop (L) >= 4 && !lua_isnil (L, 4))
                                    ? LuaCheckUint64 (L, 4)
                                    : (EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS));
  CHAR16       *Name16   = NULL;
  EFI_GUID     Guid      = gEfiGlobalVariableGuid;
  BOOLEAN      Existed   = FALSE;
  UINT32       OldAttr   = 0;
  UINTN        OldSz     = 0;
  UINT8        *OldData  = NULL;
  EFI_STATUS   St;

  CheckWritable (L, "efi.nvram_set");

  if ((AgentAsciiStriCmp (NameUtf8, "PK") == 0) ||
      (AgentAsciiStriCmp (NameUtf8, "KEK") == 0) ||
      (AgentAsciiStriCmp (NameUtf8, "db") == 0) ||
      (AgentAsciiStriCmp (NameUtf8, "dbx") == 0))
  {
    return luaL_error (L, "modifying Secure Boot variable '%s' is blocked", NameUtf8);
  }

  if ((GuidStr != NULL) && !ParseGuidStr (GuidStr, &Guid)) {
    return luaL_error (L, "invalid GUID '%s'", GuidStr);
  }

  if (EFI_ERROR (AgentUtf8ToUcs2 (NameUtf8, &Name16)) || (Name16 == NULL)) {
    return luaL_error (L, "out of memory");
  }

  if (gRT->GetVariable (Name16, &Guid, &OldAttr, &OldSz, NULL) == EFI_BUFFER_TOO_SMALL) {
    Existed = TRUE;
    if (OldSz <= 16384) {
      OldData = AllocatePool (OldSz);
      if ((OldData != NULL) && EFI_ERROR (gRT->GetVariable (Name16, &Guid, &OldAttr, &OldSz, OldData))) {
        FreePool (OldData);
        OldData = NULL;
        OldSz   = 0;
      }
    }
  }

  St = gRT->SetVariable (Name16, &Guid, IsDelete ? 0 : Attr, IsDelete ? 0 : (UINTN)Len, (VOID *)Data);
  AgentAuditRecordNvramWrite ("lua_nvram_set", Name16, &Guid, Existed, OldAttr, OldData, OldSz, IsDelete ? 0 : (UINTN)Len, !EFI_ERROR (St));
  if (OldData != NULL) FreePool (OldData);
  FreePool (Name16);
  if (EFI_ERROR (St)) {
    return LuaErrFmt (L, "efi.nvram_set failed: %r", St);
  }

  lua_pushboolean (L, 1);
  return 1;
}

STATIC
EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER *
FindAcpiRsdp (
  VOID
  )
{
  UINTN  I;
  for (I = 0; I < gST->NumberOfTableEntries; I++) {
    if (CompareGuid (&gST->ConfigurationTable[I].VendorGuid, &gEfiAcpi20TableGuid)) {
      return (EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER *)gST->ConfigurationTable[I].VendorTable;
    }
  }

  for (I = 0; I < gST->NumberOfTableEntries; I++) {
    if (CompareGuid (&gST->ConfigurationTable[I].VendorGuid, &gEfiAcpiTableGuid)) {
      return (EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER *)gST->ConfigurationTable[I].VendorTable;
    }
  }

  return NULL;
}

STATIC
VOID
Sig4ToStr (
  IN  UINT32  Sig,
  OUT CHAR8   Out[5]
  )
{
  CopyMem (Out, &Sig, 4);
  Out[4] = '\0';
}

STATIC
VOID
PushAcpiTableEntry (
  IN lua_State                        *L,
  IN EFI_ACPI_DESCRIPTION_HEADER      *Hdr,
  IN int                              Idx
  )
{
  CHAR8  Sig[5];
  CHAR8  Oem[7];

  Sig4ToStr (Hdr->Signature, Sig);
  CopyMem (Oem, Hdr->OemId, 6);
  Oem[6] = '\0';

  lua_createtable (L, 0, 4);
  lua_pushstring (L, Sig);
  lua_setfield (L, -2, "signature");
  lua_pushinteger (L, (lua_Integer)(UINTN)Hdr);
  lua_setfield (L, -2, "address");
  lua_pushinteger (L, (lua_Integer)Hdr->Length);
  lua_setfield (L, -2, "length");
  lua_pushstring (L, Oem);
  lua_setfield (L, -2, "oem_id");
  lua_rawseti (L, -2, Idx);
}

STATIC
int
LuaEfiAcpiList (
  IN lua_State  *L
  )
{
  EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER  *Rsdp = FindAcpiRsdp ();
  int                                           Idx   = 1;

  lua_newtable (L);
  if (Rsdp == NULL) {
    return 1;
  }

  if ((Rsdp->Revision >= 2) && (Rsdp->XsdtAddress != 0)) {
    EFI_ACPI_DESCRIPTION_HEADER  *Xsdt  = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Rsdp->XsdtAddress;
    UINTN                        Count  = (Xsdt->Length > sizeof (*Xsdt)) ? ((Xsdt->Length - sizeof (*Xsdt)) / 8) : 0;
    UINT64                       *Ents  = (UINT64 *)(Xsdt + 1);
    UINTN                        I;
    PushAcpiTableEntry (L, Xsdt, Idx++);
    for (I = 0; I < Count; I++) {
      EFI_ACPI_DESCRIPTION_HEADER  *Tbl = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Ents[I];
      if (Tbl == NULL) continue;
      PushAcpiTableEntry (L, Tbl, Idx++);
      if (Tbl->Signature == EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE) {
        EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE  *Fadt = (EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE *)Tbl;
        UINT64  Dsdt = (Fadt->XDsdt != 0) ? Fadt->XDsdt : (UINT64)Fadt->Dsdt;
        if (Dsdt != 0) PushAcpiTableEntry (L, (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Dsdt, Idx++);
      }
    }
  } else if (Rsdp->RsdtAddress != 0) {
    EFI_ACPI_DESCRIPTION_HEADER  *Rsdt  = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Rsdp->RsdtAddress;
    UINTN                        Count  = (Rsdt->Length > sizeof (*Rsdt)) ? ((Rsdt->Length - sizeof (*Rsdt)) / 4) : 0;
    UINT32                       *Ents  = (UINT32 *)(Rsdt + 1);
    UINTN                        I;
    PushAcpiTableEntry (L, Rsdt, Idx++);
    for (I = 0; I < Count; I++) {
      EFI_ACPI_DESCRIPTION_HEADER  *Tbl = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Ents[I];
      if (Tbl == NULL) continue;
      PushAcpiTableEntry (L, Tbl, Idx++);
      if (Tbl->Signature == EFI_ACPI_1_0_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE) {
        EFI_ACPI_1_0_FIXED_ACPI_DESCRIPTION_TABLE  *Fadt = (EFI_ACPI_1_0_FIXED_ACPI_DESCRIPTION_TABLE *)Tbl;
        if (Fadt->Dsdt != 0) PushAcpiTableEntry (L, (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Fadt->Dsdt, Idx++);
      }
    }
  }

  return 1;
}

STATIC
int
LuaEfiAcpiTable (
  IN lua_State  *L
  )
{
  CONST CHAR8                                   *Want = luaL_checkstring (L, 1);
  EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER  *Rsdp = FindAcpiRsdp ();
  EFI_ACPI_DESCRIPTION_HEADER                   *Hit  = NULL;

  if ((Rsdp == NULL) || (AsciiStrLen (Want) < 4)) {
    lua_pushnil (L);
    return 1;
  }

  if ((Rsdp->Revision >= 2) && (Rsdp->XsdtAddress != 0)) {
    EFI_ACPI_DESCRIPTION_HEADER  *Xsdt  = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Rsdp->XsdtAddress;
    UINTN                        Count  = (Xsdt->Length > sizeof (*Xsdt)) ? ((Xsdt->Length - sizeof (*Xsdt)) / 8) : 0;
    UINT64                       *Ents  = (UINT64 *)(Xsdt + 1);
    UINTN                        I;
    for (I = 0; I < Count; I++) {
      EFI_ACPI_DESCRIPTION_HEADER  *Tbl = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Ents[I];
      CHAR8                        Sig[5];
      if (Tbl == NULL) continue;
      Sig4ToStr (Tbl->Signature, Sig);
      if (AgentAsciiStriCmp (Sig, Want) == 0) { Hit = Tbl; break; }
      if ((Tbl->Signature == EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE) && (AgentAsciiStriCmp (Want, "DSDT") == 0)) {
        EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE  *Fadt = (EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE *)Tbl;
        UINT64  Dsdt = (Fadt->XDsdt != 0) ? Fadt->XDsdt : (UINT64)Fadt->Dsdt;
        if (Dsdt != 0) { Hit = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Dsdt; break; }
      }
    }
  } else if (Rsdp->RsdtAddress != 0) {
    EFI_ACPI_DESCRIPTION_HEADER  *Rsdt  = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Rsdp->RsdtAddress;
    UINTN                        Count  = (Rsdt->Length > sizeof (*Rsdt)) ? ((Rsdt->Length - sizeof (*Rsdt)) / 4) : 0;
    UINT32                       *Ents  = (UINT32 *)(Rsdt + 1);
    UINTN                        I;
    for (I = 0; I < Count; I++) {
      EFI_ACPI_DESCRIPTION_HEADER  *Tbl = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Ents[I];
      CHAR8                        Sig[5];
      if (Tbl == NULL) continue;
      Sig4ToStr (Tbl->Signature, Sig);
      if (AgentAsciiStriCmp (Sig, Want) == 0) { Hit = Tbl; break; }
      if ((Tbl->Signature == EFI_ACPI_1_0_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE) && (AgentAsciiStriCmp (Want, "DSDT") == 0)) {
        EFI_ACPI_1_0_FIXED_ACPI_DESCRIPTION_TABLE  *Fadt = (EFI_ACPI_1_0_FIXED_ACPI_DESCRIPTION_TABLE *)Tbl;
        if (Fadt->Dsdt != 0) { Hit = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Fadt->Dsdt; break; }
      }
    }
  }

  if (Hit == NULL) {
    lua_pushnil (L);
    return 1;
  }

  {
    UINTN  Len = (Hit->Length > LUA_MEM_READ_MAX) ? LUA_MEM_READ_MAX : (UINTN)Hit->Length;
    lua_pushlstring (L, (CONST CHAR8 *)Hit, (size_t)Len);
    lua_pushinteger (L, (lua_Integer)(UINTN)Hit);
    return 2;
  }
}

STATIC
int
LuaEfiBridgeTool (
  IN lua_State    *L,
  IN CONST CHAR8  *ToolName
  )
{
  int  HasArg = (lua_gettop (L) >= 1) && !lua_isnil (L, 1);
  lua_pushcfunction (L, LuaUefiCall);
  lua_pushstring (L, ToolName);
  if (HasArg) {
    lua_pushvalue (L, 1);
    lua_call (L, 2, 1);
  } else {
    lua_call (L, 1, 1);
  }

  return 1;
}

STATIC int LuaEfiSmbios   (lua_State *L) { return LuaEfiBridgeTool (L, "smbios_dump"); }
STATIC int LuaEfiBootList (lua_State *L) { return LuaEfiBridgeTool (L, "boot_list"); }
STATIC int LuaEfiBootSet  (lua_State *L) { return LuaEfiBridgeTool (L, "boot_set"); }
STATIC int LuaEfiHiiList  (lua_State *L) { return LuaEfiBridgeTool (L, "hii_list"); }
STATIC int LuaEfiHiiGet   (lua_State *L) { return LuaEfiBridgeTool (L, "hii_get"); }
STATIC int LuaEfiHiiSet   (lua_State *L) { return LuaEfiBridgeTool (L, "hii_set"); }

STATIC
int
LuaEfiReset (
  IN lua_State  *L
  )
{
  CONST CHAR8     *Mode = luaL_optstring (L, 1, "warm");
  EFI_RESET_TYPE  Rt;

  CheckWritable (L, "efi.reset");
  if (AgentAsciiStriCmp (Mode, "cold") == 0)          Rt = EfiResetCold;
  else if (AgentAsciiStriCmp (Mode, "shutdown") == 0) Rt = EfiResetShutdown;
  else                                                Rt = EfiResetWarm;

  AgentAuditRecordGeneric ("lua_efi_reset", Mode, TRUE);
  gRT->ResetSystem (Rt, EFI_SUCCESS, 0, NULL);
  return 0;
}

/* =========================================================================
 * Module: gop (Graphics Output info & pixel capture)
 * ========================================================================= */

STATIC
int
LuaGopInfo (
  IN lua_State  *L
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop = NULL;

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop)) ||
      (Gop == NULL) || (Gop->Mode == NULL) || (Gop->Mode->Info == NULL))
  {
    lua_pushnil (L);
    return 1;
  }

  lua_createtable (L, 0, 8);
  lua_pushinteger (L, (lua_Integer)Gop->Mode->Info->HorizontalResolution);
  lua_setfield (L, -2, "width");
  lua_pushinteger (L, (lua_Integer)Gop->Mode->Info->VerticalResolution);
  lua_setfield (L, -2, "height");
  lua_pushinteger (L, (lua_Integer)Gop->Mode->Info->PixelsPerScanLine);
  lua_setfield (L, -2, "stride");
  lua_pushinteger (L, (lua_Integer)Gop->Mode->Info->PixelFormat);
  lua_setfield (L, -2, "format");
  lua_pushinteger (L, (lua_Integer)Gop->Mode->FrameBufferBase);
  lua_setfield (L, -2, "fb_base");
  lua_pushinteger (L, (lua_Integer)Gop->Mode->FrameBufferSize);
  lua_setfield (L, -2, "fb_size");
  lua_pushinteger (L, (lua_Integer)Gop->Mode->Mode);
  lua_setfield (L, -2, "mode");
  lua_pushinteger (L, (lua_Integer)Gop->Mode->MaxMode);
  lua_setfield (L, -2, "max_mode");
  return 1;
}

STATIC
int
LuaGopReadRect (
  IN lua_State  *L
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop = NULL;
  UINTN                         X    = (UINTN)LuaCheckUint64 (L, 1);
  UINTN                         Y    = (UINTN)LuaCheckUint64 (L, 2);
  UINTN                         W    = (UINTN)LuaCheckUint64 (L, 3);
  UINTN                         H    = (UINTN)LuaCheckUint64 (L, 4);
  UINTN                         Bytes;
  UINT8                         *Buf;
  EFI_STATUS                    St;

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop)) ||
      (Gop == NULL) || (Gop->Mode == NULL) || (Gop->Mode->Info == NULL))
  {
    return luaL_error (L, "GOP unavailable");
  }

  Bytes = W * H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
  if ((W == 0) || (H == 0) || (Bytes > LUA_GOP_READ_MAX_BYTES)) {
    return LuaErrFmt (L, "gop.read_rect exceeds %u bytes", (UINT32)LUA_GOP_READ_MAX_BYTES);
  }

  Buf = AllocatePool (Bytes);
  if (Buf == NULL) {
    return luaL_error (L, "out of memory");
  }

  St = Gop->Blt (Gop, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)Buf, EfiBltVideoToBltBuffer, X, Y, 0, 0, W, H, 0);
  if (EFI_ERROR (St)) {
    FreePool (Buf);
    return LuaErrFmt (L, "gop.read_rect Blt failed: %r", St);
  }

  lua_pushlstring (L, (CONST CHAR8 *)Buf, (size_t)Bytes);
  FreePool (Buf);
  return 1;
}

/* =========================================================================
 * Module registration & ToolExecLuaExec entry point
 * ========================================================================= */

STATIC CONST luaL_Reg  mUefiLib[] = {
  { "call",        LuaUefiCall },
  { "tools",       LuaUefiTools },
  { "hex",         LuaUefiHex },
  { "unhex",       LuaUefiUnhex },
  { "json_encode", LuaUefiJsonEncode },
  { "json_decode", LuaUefiJsonDecode },
  { NULL, NULL }
};

STATIC CONST luaL_Reg  mMemLib[] = {
  { "read",      LuaMemRead },
  { "read_u8",   LuaMemReadU8 },
  { "read_u16",  LuaMemReadU16 },
  { "read_u32",  LuaMemReadU32 },
  { "read_u64",  LuaMemReadU64 },
  { "write",     LuaMemWrite },
  { "write_u8",  LuaMemWriteU8 },
  { "write_u16", LuaMemWriteU16 },
  { "write_u32", LuaMemWriteU32 },
  { "write_u64", LuaMemWriteU64 },
  { "map",       LuaMemMap },
  { NULL, NULL }
};

STATIC CONST luaL_Reg  mHwLib[] = {
  { "io_read",   LuaHwIoRead },
  { "io_write",  LuaHwIoWrite },
  { "msr_read",  LuaHwMsrRead },
  { "msr_write", LuaHwMsrWrite },
  { "cpuid",     LuaHwCpuid },
  { "cmos_read", LuaHwCmosRead },
  { "pci_scan",  LuaHwPciScan },
  { "pci_read",  LuaHwPciRead },
  { "pci_write", LuaHwPciWrite },
  { NULL, NULL }
};

STATIC CONST luaL_Reg  mFsLib[] = {
  { "volumes", LuaFsVolumes },
  { "list",    LuaFsList },
  { "stat",    LuaFsStat },
  { "read",    LuaFsRead },
  { "write",   LuaFsWrite },
  { "mkdir",   LuaFsMkdir },
  { "delete",  LuaFsDelete },
  { "copy",    LuaFsCopy },
  { NULL, NULL }
};

STATIC CONST luaL_Reg  mDiskLib[] = {
  { "list",  LuaDiskList },
  { "read",  LuaDiskRead },
  { "write", LuaDiskWrite },
  { NULL, NULL }
};

STATIC CONST luaL_Reg  mEfiLib[] = {
  { "info",        LuaEfiInfo },
  { "time",        LuaEfiTime },
  { "stall",       LuaEfiStall },
  { "handles",     LuaEfiHandles },
  { "protocols",   LuaEfiProtocols },
  { "start_image", LuaEfiStartImage },
  { "connect",     LuaEfiConnect },
  { "disconnect",  LuaEfiDisconnect },
  { "nvram_list",  LuaEfiNvramList },
  { "nvram_get",   LuaEfiNvramGet },
  { "nvram_set",   LuaEfiNvramSet },
  { "acpi_list",   LuaEfiAcpiList },
  { "acpi_table",  LuaEfiAcpiTable },
  { "smbios",      LuaEfiSmbios },
  { "boot_list",   LuaEfiBootList },
  { "boot_set",    LuaEfiBootSet },
  { "hii_list",    LuaEfiHiiList },
  { "hii_get",     LuaEfiHiiGet },
  { "hii_set",     LuaEfiHiiSet },
  { "reset",       LuaEfiReset },
  { NULL, NULL }
};

STATIC CONST luaL_Reg  mGopLib[] = {
  { "info",      LuaGopInfo },
  { "read_rect", LuaGopReadRect },
  { NULL, NULL }
};

STATIC
VOID
OpenSafeLuaLibs (
  IN lua_State  *L
  )
{
  luaL_requiref (L, LUA_GNAME, luaopen_base, 1);
  lua_pop (L, 1);
  luaL_requiref (L, LUA_STRLIBNAME, luaopen_string, 1);
  lua_pop (L, 1);
  luaL_requiref (L, LUA_TABLIBNAME, luaopen_table, 1);
  lua_pop (L, 1);
  luaL_requiref (L, LUA_MATHLIBNAME, luaopen_math, 1);
  lua_pop (L, 1);
  luaL_requiref (L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
  lua_pop (L, 1);
  luaL_requiref (L, LUA_COLIBNAME, luaopen_coroutine, 1);
  lua_pop (L, 1);

  /* Remove unsafe file/host loader globals and override print */
  lua_pushnil (L); lua_setglobal (L, "dofile");
  lua_pushnil (L); lua_setglobal (L, "loadfile");
  lua_pushcfunction (L, LuaPrint); lua_setglobal (L, "print");

  luaL_newlib (L, mUefiLib); lua_setglobal (L, "uefi");
  luaL_newlib (L, mMemLib);  lua_setglobal (L, "mem");
  luaL_newlib (L, mHwLib);   lua_setglobal (L, "hw");
  luaL_newlib (L, mFsLib);   lua_setglobal (L, "fs");
  luaL_newlib (L, mDiskLib); lua_setglobal (L, "disk");
  luaL_newlib (L, mEfiLib);  lua_setglobal (L, "efi");
  luaL_newlib (L, mGopLib);  lua_setglobal (L, "gop");
}

STATIC
UINT64
GetNowMs (
  VOID
  )
{
  EFI_TIME  T;
  ZeroMem (&T, sizeof (T));
  if (EFI_ERROR (gRT->GetTime (&T, NULL))) {
    return 0;
  }

  return ((UINT64)T.Day * 86400ULL + (UINT64)T.Hour * 3600ULL + (UINT64)T.Minute * 60ULL + (UINT64)T.Second) * 1000ULL +
         (UINT64)(T.Nanosecond / 1000000U);
}

EFI_STATUS
EFIAPI
ToolExecLuaExec (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8         *CodeUtf8   = JsonGetString (JsonGetObjectField (Args, "code"));
  CONST CHAR8         *ScriptPath = JsonGetString (JsonGetObjectField (Args, "script_path"));
  CONST JSON_VALUE    *ArgsArr    = JsonGetObjectField (Args, "args");
  BOOLEAN             ArgRo       = FALSE;
  UINT64              TimeoutArg  = LUA_DEFAULT_TIMEOUT_SEC;
  CHAR8               *CodeBuf    = NULL;
  UINTN               CodeLen     = 0;
  CONST CHAR8         *ChunkName  = "=lua_exec";
  LUA_EXEC_CTX        *Ctx        = NULL;
  lua_State           *L          = NULL;
  INT32               RunStatus   = LUA_OK;
  CHAR8               ErrMsg[256];
  AGENT_STRBUF        ResValJson;
  BOOLEAN             HasResult   = FALSE;
  UINT64              StartMs;
  UINT64              ElapsedMs;

  ErrMsg[0] = '\0';
  JsonGetBool (JsonGetObjectField (Args, "read_only"), &ArgRo);
  if (AgentToolGetUint64 (Args, "timeout_sec", &TimeoutArg)) {
    if (TimeoutArg < 1) TimeoutArg = 1;
    if (TimeoutArg > LUA_MAX_TIMEOUT_SEC) TimeoutArg = LUA_MAX_TIMEOUT_SEC;
  }

  if ((ScriptPath != NULL) && (*ScriptPath != '\0')) {
    EFI_FILE_PROTOCOL  *Root   = NULL;
    EFI_FILE_PROTOCOL  *File   = NULL;
    EFI_HANDLE         FsH     = NULL;
    BOOLEAN            IsEsp   = FALSE;
    CHAR16             *Path16 = NULL;
    EFI_FILE_INFO      *Fi     = NULL;
    UINTN              InfoSz  = 0;
    UINTN              ReadSz  = 0;
    EFI_STATUS         St;

    St = OpenVolumeAndNormPath (ScriptPath, &Root, &FsH, &IsEsp, &Path16);
    if (EFI_ERROR (St)) {
      return AgentStrBufAppendFmt (ResultJson, "{\"status\":\"error\",\"error\":\"Cannot open script volume: %r\"}", St);
    }

    St = Root->Open (Root, &File, Path16, EFI_FILE_MODE_READ, 0);
    FreePool (Path16);
    if (EFI_ERROR (St) || (File == NULL)) {
      Root->Close (Root);
      return AgentStrBufAppend (ResultJson, "{\"status\":\"error\",\"error\":\"Script file not found\"}");
    }

    if ((File->GetInfo (File, &gEfiFileInfoGuid, &InfoSz, NULL) == EFI_BUFFER_TOO_SMALL) && (InfoSz > 0)) {
      Fi = AllocateZeroPool (InfoSz);
      if ((Fi != NULL) && !EFI_ERROR (File->GetInfo (File, &gEfiFileInfoGuid, &InfoSz, Fi))) {
        ReadSz = (UINTN)Fi->FileSize;
      }

      if (Fi != NULL) FreePool (Fi);
    }

    if ((ReadSz == 0) || (ReadSz > LUA_SCRIPT_MAX_BYTES)) {
      File->Close (File);
      Root->Close (Root);
      return AgentStrBufAppendFmt (ResultJson, "{\"status\":\"error\",\"error\":\"Script size must be 1..%u bytes\"}", (unsigned)LUA_SCRIPT_MAX_BYTES);
    }

    CodeBuf = AllocateZeroPool (ReadSz + 1);
    if (CodeBuf == NULL) {
      File->Close (File);
      Root->Close (Root);
      return EFI_OUT_OF_RESOURCES;
    }

    St = File->Read (File, &ReadSz, CodeBuf);
    File->Close (File);
    Root->Close (Root);
    if (EFI_ERROR (St)) {
      FreePool (CodeBuf);
      return AgentStrBufAppendFmt (ResultJson, "{\"status\":\"error\",\"error\":\"Failed reading script: %r\"}", St);
    }

    CodeLen   = ReadSz;
    ChunkName = ScriptPath;
  } else if ((CodeUtf8 != NULL) && (*CodeUtf8 != '\0')) {
    CodeLen = AsciiStrLen (CodeUtf8);
    if (CodeLen > LUA_SCRIPT_MAX_BYTES) {
      return AgentStrBufAppendFmt (ResultJson, "{\"status\":\"error\",\"error\":\"Code exceeds %u bytes\"}", (unsigned)LUA_SCRIPT_MAX_BYTES);
    }

    CodeBuf = AgentAsciiStrDup (CodeUtf8);
    if (CodeBuf == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
  } else {
    return AgentStrBufAppend (ResultJson, "{\"status\":\"error\",\"error\":\"Missing required 'code' or 'script_path'\"}");
  }

  Ctx = AllocateZeroPool (sizeof (*Ctx));
  if (Ctx == NULL) {
    FreePool (CodeBuf);
    return EFI_OUT_OF_RESOURCES;
  }

  Ctx->ReadOnly        = ArgRo || AgentPolicyGetReadOnlyMode ();
  Ctx->MemLimit        = LUA_MEM_LIMIT_BYTES;
  Ctx->MaxInstructions = LUA_MAX_INSTRUCTIONS;
  Ctx->TimeoutSec      = (UINT32)TimeoutArg;
  if (EFI_ERROR (AgentStrBufInit (&Ctx->Output, 256))) {
    FreePool (Ctx);
    FreePool (CodeBuf);
    return EFI_OUT_OF_RESOURCES;
  }

  if (EFI_ERROR (AgentStrBufInit (&ResValJson, 64))) {
    AgentStrBufFree (&Ctx->Output);
    FreePool (Ctx);
    FreePool (CodeBuf);
    return EFI_OUT_OF_RESOURCES;
  }

  gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &Ctx->WatchdogTimer);
  if (Ctx->WatchdogTimer != NULL) {
    gBS->SetTimer (Ctx->WatchdogTimer, TimerRelative, (UINT64)TimeoutArg * 10000000ULL);
  }

  StartMs         = GetNowMs ();
  mActiveLuaCtx   = Ctx;
  Ctx->PanicArmed = TRUE;
  LuaUefiSetAbortHook (LuaAbortTrampoline);

  if (SetJump (&Ctx->PanicJmp) == 0) {
    L = lua_newstate (LuaPoolAlloc, Ctx);
    if (L == NULL) {
      RunStatus = LUA_ERRMEM;
      AsciiSPrint (ErrMsg, sizeof (ErrMsg), "Failed to allocate Lua VM");
    } else {
      lua_atpanic (L, LuaPanicHandler);
      OpenSafeLuaLibs (L);
      lua_sethook (L, LuaWatchdogHook, LUA_MASKCOUNT, LUA_HOOK_INTERVAL);

      /* Populate global arg table */
      if ((ArgsArr != NULL) && (ArgsArr->Type == JSON_ARRAY)) {
        JsonToLua (L, ArgsArr);
      } else {
        lua_newtable (L);
      }

      lua_setglobal (L, "arg");

      AgentRuntimeLog (
        "LUA_PRE",
        "src=%a ro=%u len=%u",
        (ScriptPath != NULL && *ScriptPath != '\0') ? ScriptPath : "<inline>",
        Ctx->ReadOnly ? 1U : 0U,
        (UINT32)CodeLen
        );
      AgentRuntimeLogBlock ("LUA_SRC", "lua_code", CodeBuf, 2048U);

      RunStatus = luaL_loadbufferx (L, CodeBuf, (size_t)CodeLen, ChunkName, "t");
      if (RunStatus == LUA_OK) {
        RunStatus = lua_pcall (L, 0, 1, 0);
      }

      if (RunStatus != LUA_OK) {
        CONST CHAR8  *Msg = lua_tostring (L, -1);
        AsciiSPrint (ErrMsg, sizeof (ErrMsg), "%a", (Msg != NULL) ? Msg : "Lua error");
      } else if (!lua_isnil (L, -1)) {
        LuaToJson (L, -1, &ResValJson, 0);
        HasResult = TRUE;
      }

      lua_close (L);
      L = NULL;
    }
  } else {
    RunStatus = LUA_ERRRUN;
    AsciiSPrint (ErrMsg, sizeof (ErrMsg), "%a", (Ctx->PanicMsg[0] != '\0') ? Ctx->PanicMsg : "Lua panic");
    L = NULL;
  }

  Ctx->PanicArmed = FALSE;
  LuaUefiSetAbortHook (NULL);
  mActiveLuaCtx = NULL;

  ElapsedMs = GetNowMs () - StartMs;
  if (ElapsedMs > 3600000ULL) {
    ElapsedMs = 0;
  }

  if (Ctx->WatchdogTimer != NULL) {
    gBS->SetTimer (Ctx->WatchdogTimer, TimerCancel, 0);
    gBS->CloseEvent (Ctx->WatchdogTimer);
    Ctx->WatchdogTimer = NULL;
  }

  AgentRuntimeLog (
    "LUA_POST",
    "rc=%d ms=%lu peak=%u mut=%u err=%a",
    RunStatus,
    ElapsedMs,
    (UINT32)Ctx->MemPeak,
    Ctx->Mutations,
    (RunStatus != LUA_OK) ? ErrMsg : ""
    );

  if ((Ctx->Mutations > 0) || (!Ctx->ReadOnly && (RunStatus == LUA_OK))) {
    CHAR8  Detail[128];
    AsciiSPrint (
      Detail,
      sizeof (Detail),
      "%a mut=%u %lums",
      (ScriptPath != NULL && *ScriptPath != '\0') ? ScriptPath : "inline",
      Ctx->Mutations,
      ElapsedMs
      );
    AgentAuditRecordGeneric ("lua_exec", Detail, (RunStatus == LUA_OK));
  }

  AgentStrBufAppend (ResultJson, "{\"status\":");
  AgentStrBufAppend (ResultJson, (RunStatus == LUA_OK) ? "\"ok\"" : "\"error\"");
  AgentStrBufAppendFmt (
    ResultJson,
    ",\"read_only\":%a,\"elapsed_ms\":%lu,\"mem_peak_kb\":%u,\"mutations\":%u,\"truncated\":%a",
    Ctx->ReadOnly ? "true" : "false",
    ElapsedMs,
    (UINT32)((Ctx->MemPeak + 1023U) / 1024U),
    Ctx->Mutations,
    Ctx->OutputTruncated ? "true" : "false"
    );
  AgentStrBufAppend (ResultJson, ",\"output\":");
  JsonEscapeAppendLen (ResultJson, (Ctx->Output.Data != NULL) ? Ctx->Output.Data : "", Ctx->Output.Length);
  if (HasResult && (ResValJson.Data != NULL) && (ResValJson.Length > 0)) {
    AgentStrBufAppend (ResultJson, ",\"result\":");
    AgentStrBufAppendLen (ResultJson, ResValJson.Data, ResValJson.Length);
  }

  if (RunStatus != LUA_OK) {
    AgentStrBufAppend (ResultJson, ",\"error\":");
    JsonEscapeAppend (ResultJson, ErrMsg);
  }

  AgentStrBufAppendChar (ResultJson, '}');

  AgentStrBufFree (&ResValJson);
  AgentStrBufFree (&Ctx->Output);
  FreePool (Ctx);
  FreePool (CodeBuf);
  return EFI_SUCCESS;
}
