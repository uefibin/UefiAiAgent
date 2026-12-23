/** @file
  Low-level physical memory (MMIO), x86 I/O port, and CMOS RTC tools.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include "AgentSafeHw.h"
#include "AgentPolicy.h"
#include <Library/IoLib.h>

STATIC
BOOLEAN
IsValidWidth (
  IN UINT64  Width,
  IN BOOLEAN Allow64
  )
{
  if ((Width == 8) || (Width == 16) || (Width == 32)) {
    return TRUE;
  }

  if (Allow64 && (Width == 64)) {
    return TRUE;
  }

  return FALSE;
}

EFI_STATUS
EFIAPI
ToolExecMemRead (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64  Addr;
  UINT64  Width;
  UINT64  Count;
  UINTN   ByteWidth;
  UINTN   Idx;
  UINT64  Val;
  UINT64  *Vals;
  UINT32  FaultVec = 0;
  UINT64  ErrCode  = 0;
  UINT8   AsciiBuf[257];
  UINTN   AsciiIdx;

  if (!AgentToolGetUint64 (Args, "address", &Addr) || (Addr == 0)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing or invalid non-zero 'address'\"}");
  }

  Width = 8;
  AgentToolGetUint64 (Args, "width", &Width);
  if (!IsValidWidth (Width, TRUE)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"width must be 8, 16, 32, or 64\"}");
  }

  ByteWidth = (UINTN)(Width / 8);
  if ((Addr & (UINT64)(ByteWidth - 1)) != 0) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"address must be aligned to width\"}");
  }

  Count = (ByteWidth == 1) ? 16 : 1;
  AgentToolGetUint64 (Args, "count", &Count);
  if ((Count == 0) || (Count * ByteWidth > 256)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"count*bytes must be 1..256\"}");
  }

  Vals = AllocateZeroPool ((UINTN)Count * sizeof (UINT64));
  if (Vals == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Idx = 0; Idx < (UINTN)Count; Idx++) {
    UINTN  Cur = (UINTN)(Addr + (UINT64)Idx * ByteWidth);
    if (!AgentSafeMemRead (Cur, (UINT32)Width, &Vals[Idx], &FaultVec, &ErrCode)) {
      FreePool (Vals);
      return AgentStrBufAppendFmt (
               ResultJson,
               "{\"address\":\"0x%lx\",\"error\":\"CPU exception #%a (vec=%u err=0x%lx) reading address 0x%lx\"}",
               Addr,
               AgentSafeFaultName (FaultVec),
               FaultVec,
               ErrCode,
               (UINT64)Cur
               );
    }
  }

  AgentStrBufAppendFmt (
    ResultJson,
    "{\"address\":\"0x%lx\",\"width\":%u,\"count\":%u,\"values\":[",
    Addr,
    (UINT32)Width,
    (UINT32)Count
    );

  AsciiIdx = 0;
  for (Idx = 0; Idx < (UINTN)Count; Idx++) {
    Val = Vals[Idx];
    if (Width == 8) {
      AsciiBuf[AsciiIdx++] = ((Val >= 0x20) && (Val <= 0x7E)) ? (UINT8)Val : '.';
    }

    if (Idx > 0) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    if (Width == 8) {
      AgentStrBufAppendFmt (ResultJson, "\"0x%02x\"", (UINT32)Val);
    } else if (Width == 16) {
      AgentStrBufAppendFmt (ResultJson, "\"0x%04x\"", (UINT32)Val);
    } else if (Width == 32) {
      AgentStrBufAppendFmt (ResultJson, "\"0x%08x\"", (UINT32)Val);
    } else {
      AgentStrBufAppendFmt (ResultJson, "\"0x%016lx\"", Val);
    }
  }

  FreePool (Vals);
  AgentStrBufAppendChar (ResultJson, ']');
  if (Width == 8) {
    AsciiBuf[AsciiIdx] = '\0';
    AgentStrBufAppend (ResultJson, ",\"ascii\":");
    JsonEscapeAppend (ResultJson, (CONST CHAR8 *)AsciiBuf);
  }

  AgentStrBufAppendChar (ResultJson, '}');
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecMemWrite (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64   Addr;
  UINT64   Width;
  UINT64   Val;
  UINT64   OldVal   = 0;
  BOOLEAN  OldValid;
  UINT64   ReadBack = 0;
  UINTN    ByteWidth;
  UINT32   FaultVec = 0;
  UINT64   ErrCode  = 0;

  if (!AgentToolGetUint64 (Args, "address", &Addr) || (Addr == 0)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing or invalid non-zero 'address'\"}");
  }

  if (!AgentToolGetUint64 (Args, "value", &Val)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing 'value'\"}");
  }

  Width = 32;
  AgentToolGetUint64 (Args, "width", &Width);
  if (!IsValidWidth (Width, TRUE)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"width must be 8, 16, 32, or 64\"}");
  }

  ByteWidth = (UINTN)(Width / 8);
  if ((Addr & (UINT64)(ByteWidth - 1)) != 0) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"address must be aligned to width\"}");
  }

  OldValid = AgentSafeMemRead ((UINTN)Addr, (UINT32)Width, &OldVal, &FaultVec, &ErrCode);
  if (!AgentSafeMemWrite ((UINTN)Addr, (UINT32)Width, Val, &FaultVec, &ErrCode)) {
    AgentAuditRecordMemWrite (Addr, (UINT32)Width, OldVal, Val, OldValid, FALSE);
    return AgentStrBufAppendFmt (
             ResultJson,
             "{\"address\":\"0x%lx\",\"error\":\"CPU exception #%a (vec=%u err=0x%lx) writing address 0x%lx\"}",
             Addr,
             AgentSafeFaultName (FaultVec),
             FaultVec,
             ErrCode,
             Addr
             );
  }

  AgentAuditRecordMemWrite (Addr, (UINT32)Width, OldVal, Val, OldValid, TRUE);

  if (!AgentSafeMemRead ((UINTN)Addr, (UINT32)Width, &ReadBack, &FaultVec, &ErrCode)) {
    return AgentStrBufAppendFmt (
             ResultJson,
             "{\"status\":\"ok\",\"address\":\"0x%lx\",\"width\":%u,\"written\":\"0x%lx\",\"readback\":\"unreadable (#%a)\"}",
             Addr,
             (UINT32)Width,
             Val,
             AgentSafeFaultName (FaultVec)
             );
  }

  return AgentStrBufAppendFmt (
           ResultJson,
           "{\"status\":\"ok\",\"address\":\"0x%lx\",\"width\":%u,\"written\":\"0x%lx\",\"readback\":\"0x%lx\"}",
           Addr,
           (UINT32)Width,
           Val,
           ReadBack
           );
}

EFI_STATUS
EFIAPI
ToolExecIoRead (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64  Port;
  UINT64  Width;
  UINT64  Count;
  UINTN   Idx;
  UINT32  Val;

  if (!AgentToolGetUint64 (Args, "port", &Port) || (Port > 0xFFFF)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"port must be 0x0000..0xFFFF\"}");
  }

  Width = 8;
  AgentToolGetUint64 (Args, "width", &Width);
  if (!IsValidWidth (Width, FALSE)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"width must be 8, 16, or 32\"}");
  }

  Count = 1;
  AgentToolGetUint64 (Args, "count", &Count);
  if ((Count == 0) || (Count > 16)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"count must be 1..16\"}");
  }

  AgentStrBufAppendFmt (
    ResultJson,
    "{\"port\":\"0x%04x\",\"width\":%u,\"values\":[",
    (UINT32)Port,
    (UINT32)Width
    );

  for (Idx = 0; Idx < (UINTN)Count; Idx++) {
    UINTN  P = (UINTN)Port;
    if (Width == 8) {
      Val = IoRead8 (P);
    } else if (Width == 16) {
      Val = IoRead16 (P);
    } else {
      Val = IoRead32 (P);
    }

    if (Idx > 0) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    if (Width == 8) {
      AgentStrBufAppendFmt (ResultJson, "\"0x%02x\"", Val);
    } else if (Width == 16) {
      AgentStrBufAppendFmt (ResultJson, "\"0x%04x\"", Val);
    } else {
      AgentStrBufAppendFmt (ResultJson, "\"0x%08x\"", Val);
    }
  }

  AgentStrBufAppend (ResultJson, "]}");
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecIoWrite (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64  Port;
  UINT64  Width;
  UINT64  Val;

  if (!AgentToolGetUint64 (Args, "port", &Port) || (Port > 0xFFFF)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"port must be 0x0000..0xFFFF\"}");
  }

  if (!AgentToolGetUint64 (Args, "value", &Val)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing 'value'\"}");
  }

  Width = 8;
  AgentToolGetUint64 (Args, "width", &Width);
  if (!IsValidWidth (Width, FALSE)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"width must be 8, 16, or 32\"}");
  }

  if (Width == 8) {
    IoWrite8 ((UINTN)Port, (UINT8)Val);
  } else if (Width == 16) {
    IoWrite16 ((UINTN)Port, (UINT16)Val);
  } else {
    IoWrite32 ((UINTN)Port, (UINT32)Val);
  }

  {
    CHAR8  Detail[96];
    AsciiSPrint (Detail, sizeof (Detail), "port=0x%04x w=%u val=0x%lx", (UINT32)Port, (UINT32)Width, Val);
    AgentAuditRecordGeneric ("io_write", Detail, TRUE);
  }

  return AgentStrBufAppendFmt (
           ResultJson,
           "{\"status\":\"ok\",\"port\":\"0x%04x\",\"width\":%u,\"written\":\"0x%lx\"}",
           (UINT32)Port,
           (UINT32)Width,
           Val
           );
}

STATIC
UINT8
BcdToDec (
  IN UINT8  Bcd
  )
{
  return (UINT8)(((Bcd >> 4) * 10) + (Bcd & 0x0F));
}

EFI_STATUS
EFIAPI
ToolExecCmosRead (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64  Offset;
  UINT64  Length;
  UINT8   Buf[128];
  UINTN   Idx;

  Offset = 0;
  Length = 64;
  AgentToolGetUint64 (Args, "offset", &Offset);
  AgentToolGetUint64 (Args, "length", &Length);

  if ((Offset >= 128) || (Length == 0) || (Offset + Length > 128)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"offset/length must fall within 0..127\"}");
  }

  for (Idx = 0; Idx < (UINTN)Length; Idx++) {
    IoWrite8 (0x70, (UINT8)((Offset + Idx) & 0x7F));
    Buf[Idx] = IoRead8 (0x71);
  }

  AgentStrBufAppendFmt (ResultJson, "{\"offset\":%u,\"length\":%u,\"bytes\":[", (UINT32)Offset, (UINT32)Length);
  for (Idx = 0; Idx < (UINTN)Length; Idx++) {
    if (Idx > 0) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    AgentStrBufAppendFmt (ResultJson, "\"%02X\"", Buf[Idx]);
  }

  AgentStrBufAppendChar (ResultJson, ']');
  if ((Offset == 0) && (Length >= 10)) {
    AgentStrBufAppendFmt (
      ResultJson,
      ",\"rtc_bcd\":\"20%02u-%02u-%02u %02u:%02u:%02u\",\"status_a\":\"0x%02x\",\"status_b\":\"0x%02x\"",
      BcdToDec (Buf[9]), BcdToDec (Buf[8]), BcdToDec (Buf[7]),
      BcdToDec (Buf[4]), BcdToDec (Buf[2]), BcdToDec (Buf[0]),
      Buf[10], Buf[11]
      );
  }

  AgentStrBufAppendChar (ResultJson, '}');
  return EFI_SUCCESS;
}
