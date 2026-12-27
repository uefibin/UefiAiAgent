/** @file
  Safe read-only USB host controller and device/interface enumeration tool.
  Uses only PCI config reads and cached EFI_USB_IO_PROTOCOL descriptors
  (zero USB bus transfers, zero MMIO access, never hangs).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include <IndustryStandard/Pci.h>
#include <Library/DevicePathLib.h>
#include <Protocol/DevicePathToText.h>
#include <Protocol/PciIo.h>
#include <Protocol/UsbIo.h>

#define USB_LIST_MAX_CONTROLLERS  16U
#define USB_LIST_MAX_INTERFACES   64U

STATIC
CONST CHAR8 *
UsbHcTypeName (
  IN UINT8  ProgIf
  )
{
  switch (ProgIf) {
    case 0x00: return "UHCI";
    case 0x10: return "OHCI";
    case 0x20: return "EHCI";
    case 0x30: return "xHCI";
    default:   return "USB";
  }
}

STATIC
CONST CHAR8 *
UsbClassLabel (
  IN UINT8  DevClass,
  IN UINT8  IfClass,
  IN UINT8  IfSub,
  IN UINT8  IfProto
  )
{
  UINT8  Cls = (IfClass != 0x00) ? IfClass : DevClass;

  switch (Cls) {
    case 0x01:
      return "Audio";
    case 0x02:
      return "CDC-Control";
    case 0x03:
      if ((IfSub == 0x01) && (IfProto == 0x01)) {
        return "HID(Keyboard)";
      }

      if ((IfSub == 0x01) && (IfProto == 0x02)) {
        return "HID(Mouse)";
      }

      return "HID";
    case 0x07:
      return "Printer";
    case 0x08:
      return "MassStorage";
    case 0x09:
      return "Hub";
    case 0x0A:
      return "CDC-Data";
    case 0x0B:
      return "SmartCard";
    case 0x0E:
      return "Video";
    case 0xE0:
      if ((IfSub == 0x01) && (IfProto == 0x01)) {
        return "Bluetooth";
      }

      return "RNDIS/Wireless";
    case 0xFF:
      return "VendorSpecific";
    default:
      return "Other";
  }
}

STATIC
VOID
ExtractUsbPathInfo (
  IN  EFI_HANDLE  Handle,
  OUT INTN        *OutRootPort0,
  OUT CHAR8       *OutChain,
  IN  UINTN       ChainSize,
  OUT CHAR8       *OutPciParent,
  IN  UINTN       PciParentSize,
  OUT CHAR8       *OutDpText,
  IN  UINTN       DpTextSize
  )
{
  EFI_DEVICE_PATH_PROTOCOL          *DevPath = NULL;
  EFI_DEVICE_PATH_PROTOCOL          *Node;
  EFI_DEVICE_PATH_TO_TEXT_PROTOCOL  *DpToText = NULL;
  UINTN                             Pos = 0;
  BOOLEAN                           GotPci = FALSE;
  BOOLEAN                           GotRoot = FALSE;

  if (OutRootPort0 != NULL) {
    *OutRootPort0 = -1;
  }

  if ((OutChain != NULL) && (ChainSize > 0)) {
    OutChain[0] = '-';
    OutChain[1] = '\0';
  }

  if ((OutPciParent != NULL) && (PciParentSize > 0)) {
    OutPciParent[0] = '\0';
  }

  if ((OutDpText != NULL) && (DpTextSize > 0)) {
    OutDpText[0] = '\0';
  }

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid, (VOID **)&DevPath)) ||
      (DevPath == NULL))
  {
    return;
  }

  for (Node = DevPath; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
    if (!GotPci &&
        (DevicePathType (Node) == HARDWARE_DEVICE_PATH) &&
        (DevicePathSubType (Node) == HW_PCI_DP))
    {
      PCI_DEVICE_PATH  *PciDp = (PCI_DEVICE_PATH *)Node;
      if ((OutPciParent != NULL) && (PciParentSize > 0)) {
        AsciiSPrint (OutPciParent, PciParentSize, "%02x.%x", (UINT32)PciDp->Device, (UINT32)PciDp->Function);
      }

      GotPci = TRUE;
    } else if ((DevicePathType (Node) == MESSAGING_DEVICE_PATH) &&
               (DevicePathSubType (Node) == MSG_USB_DP))
    {
      USB_DEVICE_PATH  *UsbDp = (USB_DEVICE_PATH *)Node;
      CHAR8            Seg[32];
      UINTN            SegLen;

      if (!GotRoot) {
        if (OutRootPort0 != NULL) {
          *OutRootPort0 = (INTN)UsbDp->ParentPortNumber;
        }

        GotRoot = TRUE;
      }

      if ((OutChain != NULL) && (ChainSize > 0)) {
        AsciiSPrint (
          Seg,
          sizeof (Seg),
          "%aUsb(%u,%u)",
          (Pos > 0) ? "/" : "",
          (UINT32)UsbDp->ParentPortNumber,
          (UINT32)UsbDp->InterfaceNumber
          );
        SegLen = AsciiStrLen (Seg);
        if (Pos + SegLen + 1 < ChainSize) {
          CopyMem (OutChain + Pos, Seg, SegLen + 1);
          Pos += SegLen;
        }
      }
    }
  }

  if ((OutDpText != NULL) && (DpTextSize > 0)) {
    if (!EFI_ERROR (gBS->LocateProtocol (&gEfiDevicePathToTextProtocolGuid, NULL, (VOID **)&DpToText)) &&
        (DpToText != NULL))
    {
      CHAR16  *Text16 = DpToText->ConvertDevicePathToText (DevPath, TRUE, TRUE);
      if (Text16 != NULL) {
        CHAR8  *Text8 = NULL;
        if (!EFI_ERROR (AgentUcs2ToUtf8 (Text16, &Text8)) && (Text8 != NULL)) {
          UINTN  Len = AsciiStrLen (Text8);
          if (Len >= DpTextSize) {
            Len = DpTextSize - 1U;
          }

          if (Len > 0) {
            CopyMem (OutDpText, Text8, Len);
          }

          OutDpText[Len] = '\0';
          FreePool (Text8);
        }

        FreePool (Text16);
      }
    }

    if ((OutDpText[0] == '\0') && (OutChain != NULL)) {
      UINTN  Len = AsciiStrLen (OutChain);
      if (Len >= DpTextSize) {
        Len = DpTextSize - 1U;
      }

      if (Len > 0) {
        CopyMem (OutDpText, OutChain, Len);
      }

      OutDpText[Len] = '\0';
    }
  }
}

EFI_STATUS
EFIAPI
ToolExecUsbList (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64      FilterPort = 0;
  BOOLEAN     HasPortFilter;
  EFI_HANDLE  *PciHandles = NULL;
  UINTN       PciCount = 0;
  UINTN       CtrlPrinted = 0;
  EFI_HANDLE  *UsbHandles = NULL;
  UINTN       UsbCount = 0;
  UINTN       Matched = 0;
  UINTN       Idx;
  EFI_STATUS  Status;

  HasPortFilter = AgentToolGetUint64 (Args, "port", &FilterPort);

  // Section A: USB host controllers via PCI config space only (no MMIO read)
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &PciCount, &PciHandles);
  AgentStrBufAppend (ResultJson, "{\"controllers\":[");
  if (!EFI_ERROR (Status) && (PciHandles != NULL)) {
    for (Idx = 0; (Idx < PciCount) && (CtrlPrinted < USB_LIST_MAX_CONTROLLERS); Idx++) {
      EFI_PCI_IO_PROTOCOL  *PciIo = NULL;
      UINTN                Seg = 0, Bus = 0, Dev = 0, Func = 0;
      PCI_TYPE00           Cfg;
      UINT64               Bar0;

      if (EFI_ERROR (gBS->HandleProtocol (PciHandles[Idx], &gEfiPciIoProtocolGuid, (VOID **)&PciIo)) ||
          (PciIo == NULL))
      {
        continue;
      }

      if (EFI_ERROR (PciIo->GetLocation (PciIo, &Seg, &Bus, &Dev, &Func))) {
        continue;
      }

      ZeroMem (&Cfg, sizeof (Cfg));
      if (EFI_ERROR (PciIo->Pci.Read (PciIo, EfiPciIoWidthUint32, 0, sizeof (PCI_TYPE00) / sizeof (UINT32), &Cfg))) {
        continue;
      }

      if ((Cfg.Hdr.ClassCode[2] != 0x0C) || (Cfg.Hdr.ClassCode[1] != 0x03)) {
        continue;
      }

      Bar0 = (UINT64)Cfg.Device.Bar[0];
      if ((Bar0 & 0x01ULL) == 0ULL) {
        if ((Bar0 & 0x06ULL) == 0x04ULL) {
          Bar0 |= LShiftU64 ((UINT64)Cfg.Device.Bar[1], 32);
        }

        Bar0 &= ~0xFULL;
      } else {
        Bar0 &= ~0x3ULL;
      }

      if (CtrlPrinted > 0) {
        AgentStrBufAppendChar (ResultJson, ',');
      }

      CtrlPrinted++;
      AgentStrBufAppendFmt (
        ResultJson,
        "{\"bdf\":\"%04x:%02x:%02x.%x\",\"vid\":\"0x%04x\",\"did\":\"0x%04x\",\"prog_if\":\"0x%02x\",\"type\":\"%a\",\"bar0\":\"0x%lx\"}",
        (UINT32)Seg,
        (UINT32)Bus,
        (UINT32)Dev,
        (UINT32)Func,
        (UINT32)Cfg.Hdr.VendorId,
        (UINT32)Cfg.Hdr.DeviceId,
        (UINT32)Cfg.Hdr.ClassCode[0],
        UsbHcTypeName (Cfg.Hdr.ClassCode[0]),
        Bar0
        );
    }

    FreePool (PciHandles);
  }

  AgentStrBufAppendFmt (ResultJson, "],\"controller_count\":%u", (UINT32)CtrlPrinted);
  if (HasPortFilter) {
    AgentStrBufAppendFmt (ResultJson, ",\"filter_port\":%lu", FilterPort);
  }

  // Section B: Enumerated USB interfaces via cached descriptors only (zero bus traffic)
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &UsbCount, &UsbHandles);
  if (EFI_ERROR (Status) || (UsbHandles == NULL)) {
    UsbCount = 0;
  }

  AgentStrBufAppend (ResultJson, ",\"devices\":[");
  for (Idx = 0; (Idx < UsbCount) && (Idx < USB_LIST_MAX_INTERFACES); Idx++) {
    EFI_USB_IO_PROTOCOL                  *UsbIo = NULL;
    EFI_USB_DEVICE_DESCRIPTOR            DevDesc;
    EFI_USB_CONFIG_DESCRIPTOR            CfgDesc;
    EFI_USB_INTERFACE_DESCRIPTOR         IfDesc;
    EFI_STATUS                           DevSt;
    EFI_STATUS                           CfgSt;
    EFI_STATUS                           IfSt;
    INTN                                 RootPort0 = -1;
    INTN                                 RootPort1 = 0;
    CHAR8                                Chain[96];
    CHAR8                                PciParent[16];
    CHAR8                                DpText[128];
    UINTN                                ByDrv = 0;
    EFI_OPEN_PROTOCOL_INFORMATION_ENTRY  *OpenInfo = NULL;
    UINTN                                OpenCnt = 0;
    UINTN                                K;
    UINT8                                DevCls, DevSub, DevPro;
    UINT8                                IfCls, IfSub, IfPro;

    if (EFI_ERROR (gBS->HandleProtocol (UsbHandles[Idx], &gEfiUsbIoProtocolGuid, (VOID **)&UsbIo)) ||
        (UsbIo == NULL))
    {
      continue;
    }

    ExtractUsbPathInfo (
      UsbHandles[Idx],
      &RootPort0,
      Chain,
      sizeof (Chain),
      PciParent,
      sizeof (PciParent),
      DpText,
      sizeof (DpText)
      );

    RootPort1 = (RootPort0 >= 0) ? (RootPort0 + 1) : 0;
    if (HasPortFilter) {
      if ((RootPort0 < 0) ||
          (((UINT64)RootPort1 != FilterPort) && ((UINT64)RootPort0 != FilterPort)))
      {
        continue;
      }
    }

    ZeroMem (&DevDesc, sizeof (DevDesc));
    ZeroMem (&CfgDesc, sizeof (CfgDesc));
    ZeroMem (&IfDesc, sizeof (IfDesc));

    DevSt = UsbIo->UsbGetDeviceDescriptor (UsbIo, &DevDesc);
    CfgSt = UsbIo->UsbGetConfigDescriptor (UsbIo, &CfgDesc);
    IfSt  = UsbIo->UsbGetInterfaceDescriptor (UsbIo, &IfDesc);
    (VOID)CfgSt;

    if (!EFI_ERROR (gBS->OpenProtocolInformation (UsbHandles[Idx], &gEfiUsbIoProtocolGuid, &OpenInfo, &OpenCnt)) &&
        (OpenInfo != NULL))
    {
      for (K = 0; K < OpenCnt; K++) {
        if ((OpenInfo[K].Attributes & EFI_OPEN_PROTOCOL_BY_DRIVER) != 0) {
          ByDrv++;
        }
      }

      FreePool (OpenInfo);
    }

    DevCls = !EFI_ERROR (DevSt) ? DevDesc.DeviceClass : 0U;
    DevSub = !EFI_ERROR (DevSt) ? DevDesc.DeviceSubClass : 0U;
    DevPro = !EFI_ERROR (DevSt) ? DevDesc.DeviceProtocol : 0U;
    IfCls  = !EFI_ERROR (IfSt) ? IfDesc.InterfaceClass : 0U;
    IfSub  = !EFI_ERROR (IfSt) ? IfDesc.InterfaceSubClass : 0U;
    IfPro  = !EFI_ERROR (IfSt) ? IfDesc.InterfaceProtocol : 0U;

    if (Matched > 0) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    Matched++;
    AgentStrBufAppendFmt (
      ResultJson,
      "{\"index\":%u,\"vid\":\"0x%04x\",\"pid\":\"0x%04x\",\"bcd_usb\":\"0x%04x\","
      "\"dev_class\":\"0x%02x/%02x/%02x\",\"if_num\":%u,\"if_class\":\"0x%02x/%02x/%02x\","
      "\"class_name\":\"%a\",\"endpoints\":%u,\"driver_bound\":%u,"
      "\"root_port_0based\":%d,\"root_port_1based\":%d,\"port_chain\":",
      (UINT32)Idx,
      !EFI_ERROR (DevSt) ? (UINT32)DevDesc.IdVendor : 0U,
      !EFI_ERROR (DevSt) ? (UINT32)DevDesc.IdProduct : 0U,
      !EFI_ERROR (DevSt) ? (UINT32)DevDesc.BcdUSB : 0U,
      (UINT32)DevCls,
      (UINT32)DevSub,
      (UINT32)DevPro,
      !EFI_ERROR (IfSt) ? (UINT32)IfDesc.InterfaceNumber : 0U,
      (UINT32)IfCls,
      (UINT32)IfSub,
      (UINT32)IfPro,
      UsbClassLabel (DevCls, IfCls, IfSub, IfPro),
      !EFI_ERROR (IfSt) ? (UINT32)IfDesc.NumEndpoints : 0U,
      (UINT32)ByDrv,
      (INT32)RootPort0,
      (INT32)RootPort1
      );
    JsonEscapeAppend (ResultJson, Chain);
    AgentStrBufAppend (ResultJson, ",\"pci_parent\":");
    JsonEscapeAppend (ResultJson, PciParent);
    AgentStrBufAppend (ResultJson, ",\"device_path\":");
    JsonEscapeAppend (ResultJson, DpText);
    AgentStrBufAppendChar (ResultJson, '}');
  }

  if (UsbHandles != NULL) {
    FreePool (UsbHandles);
  }

  AgentStrBufAppendFmt (
    ResultJson,
    "],\"total_interfaces\":%u,\"matched_interfaces\":%u,"
    "\"note\":\"UEFI DevicePath Usb(port,if) uses 0-based port numbers; xHCI PORTSC/hardware labels typically use 1-based (root_port_1based = root_port_0based + 1).\"}",
    (UINT32)UsbCount,
    (UINT32)Matched
    );

  return EFI_SUCCESS;
}
