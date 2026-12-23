/** @file
  PCIe device enumeration tool via EFI_PCI_IO_PROTOCOL.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include "AgentPolicy.h"
#include <Protocol/PciIo.h>
#include <IndustryStandard/Pci.h>

STATIC
CONST CHAR8 *
PciBaseClassName (
  IN UINT8  BaseClass
  )
{
  switch (BaseClass) {
    case 0x01: return "MassStorage";
    case 0x02: return "Network";
    case 0x03: return "Display";
    case 0x04: return "Multimedia";
    case 0x05: return "Memory";
    case 0x06: return "Bridge";
    case 0x07: return "SimpleComm";
    case 0x08: return "BaseSystem";
    case 0x0C: return "SerialBus(USB/SMBus)";
    case 0x0D: return "Wireless";
    default:   return "Other";
  }
}

EFI_STATUS
EFIAPI
ToolExecPciScan (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  EFI_STATUS           Status;
  EFI_HANDLE           *Handles;
  UINTN                Count;
  UINTN                Idx;
  EFI_PCI_IO_PROTOCOL  *PciIo;
  UINTN                Seg;
  UINTN                Bus;
  UINTN                Dev;
  UINTN                Func;
  PCI_TYPE00           Cfg;
  UINTN                Printed;

  (VOID)Args;
  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Count == 0)) {
    return AgentStrBufAppend (ResultJson, "{\"total\":0,\"devices\":[]}");
  }

  AgentStrBufAppendFmt (ResultJson, "{\"total\":%u,\"devices\":[", (UINT32)Count);
  Printed = 0;

  for (Idx = 0; (Idx < Count) && (Printed < 48); Idx++) {
    Status = gBS->HandleProtocol (Handles[Idx], &gEfiPciIoProtocolGuid, (VOID **)&PciIo);
    if (EFI_ERROR (Status) || (PciIo == NULL)) {
      continue;
    }

    Status = PciIo->GetLocation (PciIo, &Seg, &Bus, &Dev, &Func);
    if (EFI_ERROR (Status)) {
      continue;
    }

    ZeroMem (&Cfg, sizeof (Cfg));
    Status = PciIo->Pci.Read (PciIo, EfiPciIoWidthUint32, 0, sizeof (PCI_DEVICE_INDEPENDENT_REGION) / sizeof (UINT32), &Cfg);
    if (EFI_ERROR (Status)) {
      continue;
    }

    if (Printed > 0) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    Printed++;
    AgentStrBufAppendFmt (
      ResultJson,
      "{\"bdf\":\"%04x:%02x:%02x.%x\",\"vid\":\"0x%04x\",\"did\":\"0x%04x\",\"class\":\"0x%02x%02x%02x\",\"type\":\"%a\"}",
      (UINT32)Seg,
      (UINT32)Bus,
      (UINT32)Dev,
      (UINT32)Func,
      Cfg.Hdr.VendorId,
      Cfg.Hdr.DeviceId,
      Cfg.Hdr.ClassCode[2],
      Cfg.Hdr.ClassCode[1],
      Cfg.Hdr.ClassCode[0],
      PciBaseClassName (Cfg.Hdr.ClassCode[2])
      );
  }

  FreePool (Handles);
  AgentStrBufAppend (ResultJson, "]}");
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
LocatePciIoByBdf (
  IN  UINTN                TargetSeg,
  IN  UINTN                TargetBus,
  IN  UINTN                TargetDev,
  IN  UINTN                TargetFunc,
  OUT EFI_PCI_IO_PROTOCOL  **OutPciIo
  )
{
  EFI_STATUS           Status;
  EFI_HANDLE           *Handles;
  UINTN                Count;
  UINTN                Idx;
  EFI_PCI_IO_PROTOCOL  *PciIo;
  UINTN                Seg;
  UINTN                Bus;
  UINTN                Dev;
  UINTN                Func;

  *OutPciIo = NULL;
  Handles   = NULL;
  Count     = 0;
  Status    = gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return EFI_NOT_FOUND;
  }

  for (Idx = 0; Idx < Count; Idx++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiPciIoProtocolGuid, (VOID **)&PciIo)) || (PciIo == NULL)) {
      continue;
    }

    if (!EFI_ERROR (PciIo->GetLocation (PciIo, &Seg, &Bus, &Dev, &Func)) &&
        (Seg == TargetSeg) && (Bus == TargetBus) && (Dev == TargetDev) && (Func == TargetFunc))
    {
      *OutPciIo = PciIo;
      FreePool (Handles);
      return EFI_SUCCESS;
    }
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

STATIC
BOOLEAN
MapPciWidth (
  IN  UINT64                   WidthBits,
  OUT EFI_PCI_IO_PROTOCOL_WIDTH *OutWidth,
  OUT UINTN                    *OutBytes
  )
{
  if (WidthBits == 8) {
    *OutWidth = EfiPciIoWidthUint8;
    *OutBytes = 1;
    return TRUE;
  }

  if (WidthBits == 16) {
    *OutWidth = EfiPciIoWidthUint16;
    *OutBytes = 2;
    return TRUE;
  }

  if (WidthBits == 32) {
    *OutWidth = EfiPciIoWidthUint32;
    *OutBytes = 4;
    return TRUE;
  }

  return FALSE;
}

EFI_STATUS
EFIAPI
ToolExecPciCfgRead (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64                     Seg;
  UINT64                     Bus;
  UINT64                     Dev;
  UINT64                     Func;
  UINT64                     Offset;
  UINT64                     WidthBits;
  UINT64                     Count;
  EFI_PCI_IO_PROTOCOL_WIDTH  PciWidth;
  UINTN                      ByteWidth;
  EFI_PCI_IO_PROTOCOL        *PciIo;
  EFI_STATUS                 Status;
  UINT32                     Buf[64];
  UINTN                      Idx;

  Seg = 0;
  AgentToolGetUint64 (Args, "seg", &Seg);
  if (!AgentToolGetUint64 (Args, "bus", &Bus) ||
      !AgentToolGetUint64 (Args, "dev", &Dev) ||
      !AgentToolGetUint64 (Args, "func", &Func))
  {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing bus, dev, or func\"}");
  }

  Offset = 0;
  AgentToolGetUint64 (Args, "offset", &Offset);
  WidthBits = 32;
  AgentToolGetUint64 (Args, "width", &WidthBits);
  if (!MapPciWidth (WidthBits, &PciWidth, &ByteWidth)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"width must be 8, 16, or 32\"}");
  }

  Count = 1;
  AgentToolGetUint64 (Args, "count", &Count);
  if ((Count == 0) || (Count * ByteWidth > 256) || (Offset + Count * ByteWidth > 4096) ||
      ((Offset & (UINT64)(ByteWidth - 1)) != 0))
  {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid aligned offset/count (max 256B within 4KB)\"}");
  }

  Status = LocatePciIoByBdf ((UINTN)Seg, (UINTN)Bus, (UINTN)Dev, (UINTN)Func, &PciIo);
  if (EFI_ERROR (Status)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"PCI device not found at BDF\"}");
  }

  ZeroMem (Buf, sizeof (Buf));
  Status = PciIo->Pci.Read (PciIo, PciWidth, (UINT32)Offset, (UINTN)Count, Buf);
  if (EFI_ERROR (Status)) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Pci.Read failed: %r\"}", Status);
  }

  AgentStrBufAppendFmt (
    ResultJson,
    "{\"bdf\":\"%04x:%02x:%02x.%x\",\"offset\":\"0x%03x\",\"width\":%u,\"values\":[",
    (UINT32)Seg, (UINT32)Bus, (UINT32)Dev, (UINT32)Func, (UINT32)Offset, (UINT32)WidthBits
    );

  for (Idx = 0; Idx < (UINTN)Count; Idx++) {
    if (Idx > 0) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    if (ByteWidth == 1) {
      AgentStrBufAppendFmt (ResultJson, "\"0x%02x\"", ((UINT8 *)Buf)[Idx]);
    } else if (ByteWidth == 2) {
      AgentStrBufAppendFmt (ResultJson, "\"0x%04x\"", ((UINT16 *)Buf)[Idx]);
    } else {
      AgentStrBufAppendFmt (ResultJson, "\"0x%08x\"", Buf[Idx]);
    }
  }

  AgentStrBufAppend (ResultJson, "]}");
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecPciCfgWrite (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64                     Seg;
  UINT64                     Bus;
  UINT64                     Dev;
  UINT64                     Func;
  UINT64                     Offset;
  UINT64                     WidthBits;
  UINT64                     Val;
  EFI_PCI_IO_PROTOCOL_WIDTH  PciWidth;
  UINTN                      ByteWidth;
  EFI_PCI_IO_PROTOCOL        *PciIo;
  EFI_STATUS                 Status;
  UINT32                     Tmp;
  UINT32                     ReadBack;

  Seg = 0;
  AgentToolGetUint64 (Args, "seg", &Seg);
  if (!AgentToolGetUint64 (Args, "bus", &Bus) ||
      !AgentToolGetUint64 (Args, "dev", &Dev) ||
      !AgentToolGetUint64 (Args, "func", &Func) ||
      !AgentToolGetUint64 (Args, "offset", &Offset) ||
      !AgentToolGetUint64 (Args, "value", &Val))
  {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing bus, dev, func, offset, or value\"}");
  }

  WidthBits = 32;
  AgentToolGetUint64 (Args, "width", &WidthBits);
  if (!MapPciWidth (WidthBits, &PciWidth, &ByteWidth)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"width must be 8, 16, or 32\"}");
  }

  if ((Offset + ByteWidth > 4096) || ((Offset & (UINT64)(ByteWidth - 1)) != 0)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Unaligned or out-of-range PCI config offset\"}");
  }

  Status = LocatePciIoByBdf ((UINTN)Seg, (UINTN)Bus, (UINTN)Dev, (UINTN)Func, &PciIo);
  if (EFI_ERROR (Status)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"PCI device not found at BDF\"}");
  }

  UINT32                     OldVal   = 0;
  BOOLEAN                    OldValid;
  Tmp    = (UINT32)Val;
  OldValid = !EFI_ERROR (PciIo->Pci.Read (PciIo, PciWidth, (UINT32)Offset, 1, &OldVal));
  Status = PciIo->Pci.Write (PciIo, PciWidth, (UINT32)Offset, 1, &Tmp);
  AgentAuditRecordPciWrite (
    (UINT16)Seg, (UINT8)Bus, (UINT8)Dev, (UINT8)Func,
    (UINT32)Offset, (UINT32)WidthBits, OldVal, Tmp, OldValid, !EFI_ERROR (Status)
    );
  if (EFI_ERROR (Status)) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Pci.Write failed: %r\"}", Status);
  }

  ReadBack = 0;
  PciIo->Pci.Read (PciIo, PciWidth, (UINT32)Offset, 1, &ReadBack);

  return AgentStrBufAppendFmt (
           ResultJson,
           "{\"status\":\"ok\",\"bdf\":\"%04x:%02x:%02x.%x\",\"offset\":\"0x%03x\",\"width\":%u,\"written\":\"0x%x\",\"readback\":\"0x%x\"}",
           (UINT32)Seg, (UINT32)Bus, (UINT32)Dev, (UINT32)Func,
           (UINT32)Offset, (UINT32)WidthBits, Tmp, ReadBack
           );
}
