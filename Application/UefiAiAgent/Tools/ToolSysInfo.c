/** @file
  System info, memory map, and ACPI inspection tools.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include <Protocol/Smbios.h>
#include <IndustryStandard/SmBios.h>
#include <IndustryStandard/Acpi.h>
#include <Guid/Acpi.h>
#include <Library/UefiLib.h>

STATIC
CONST CHAR8 *
GetSmbiosString (
  IN EFI_SMBIOS_TABLE_HEADER  *Record,
  IN UINT8                    StringIndex
  )
{
  CONST CHAR8  *Str;
  UINTN        Idx;

  if ((Record == NULL) || (StringIndex == 0)) {
    return "";
  }

  Str = (CONST CHAR8 *)((CONST UINT8 *)Record + Record->Length);
  for (Idx = 1; Idx < StringIndex; Idx++) {
    if (*Str == '\0') {
      return "";
    }

    Str += AsciiStrLen (Str) + 1;
  }

  return (*Str != '\0') ? Str : "";
}

EFI_STATUS
EFIAPI
ToolExecSysInfo (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  EFI_STATUS               Status;
  EFI_TIME                 Now;
  CHAR8                    *VendorUtf8;
  EFI_SMBIOS_PROTOCOL      *Smbios;
  EFI_SMBIOS_HANDLE        Handle;
  EFI_SMBIOS_TABLE_HEADER  *Record;
  CONST CHAR8              *BiosVendor;
  CONST CHAR8              *BiosVer;
  CONST CHAR8              *SysMfg;
  CONST CHAR8              *SysProd;
  CONST CHAR8              *CpuVer;
  UINT16                   CpuCores;

  (VOID)Args;
  VendorUtf8 = NULL;
  if (gST->FirmwareVendor != NULL) {
    AgentUcs2ToUtf8 (gST->FirmwareVendor, &VendorUtf8);
  }

  ZeroMem (&Now, sizeof (Now));
  gRT->GetTime (&Now, NULL);

  BiosVendor = "";
  BiosVer    = "";
  SysMfg     = "";
  SysProd    = "";
  CpuVer     = "";
  CpuCores   = 0;

  Status = gBS->LocateProtocol (&gEfiSmbiosProtocolGuid, NULL, (VOID **)&Smbios);
  if (!EFI_ERROR (Status) && (Smbios != NULL)) {
    Handle = SMBIOS_HANDLE_PI_RESERVED;
    while (!EFI_ERROR (Smbios->GetNext (Smbios, &Handle, NULL, &Record, NULL))) {
      if (Record->Type == EFI_SMBIOS_TYPE_BIOS_INFORMATION) {
        SMBIOS_TABLE_TYPE0  *T0 = (SMBIOS_TABLE_TYPE0 *)Record;
        BiosVendor = GetSmbiosString (Record, T0->Vendor);
        BiosVer    = GetSmbiosString (Record, T0->BiosVersion);
      } else if (Record->Type == EFI_SMBIOS_TYPE_SYSTEM_INFORMATION) {
        SMBIOS_TABLE_TYPE1  *T1 = (SMBIOS_TABLE_TYPE1 *)Record;
        SysMfg  = GetSmbiosString (Record, T1->Manufacturer);
        SysProd = GetSmbiosString (Record, T1->ProductName);
      } else if ((Record->Type == EFI_SMBIOS_TYPE_PROCESSOR_INFORMATION) && (CpuVer[0] == '\0')) {
        SMBIOS_TABLE_TYPE4  *T4 = (SMBIOS_TABLE_TYPE4 *)Record;
        CpuVer   = GetSmbiosString (Record, T4->ProcessorVersion);
        CpuCores = (T4->CoreCount == 0xFF) ? T4->CoreCount2 : T4->CoreCount;
      }
    }
  }

  AgentStrBufAppend (ResultJson, "{");
  AgentStrBufAppendFmt (
    ResultJson,
    "\"uefi_revision\":\"%u.%u\",",
    (UINT32)(gST->Hdr.Revision >> 16),
    (UINT32)(gST->Hdr.Revision & 0xFFFF)
    );
  AgentStrBufAppend (ResultJson, "\"firmware_vendor\":");
  JsonEscapeAppend (ResultJson, (VendorUtf8 != NULL) ? VendorUtf8 : "");
  AgentStrBufAppendFmt (ResultJson, ",\"firmware_revision\":\"0x%08x\",", gST->FirmwareRevision);
  AgentStrBufAppendFmt (
    ResultJson,
    "\"rtc_utc\":\"%04u-%02u-%02uT%02u:%02u:%02uZ\",",
    Now.Year, Now.Month, Now.Day, Now.Hour, Now.Minute, Now.Second
    );
  AgentStrBufAppend (ResultJson, "\"bios_vendor\":");
  JsonEscapeAppend (ResultJson, BiosVendor);
  AgentStrBufAppend (ResultJson, ",\"bios_version\":");
  JsonEscapeAppend (ResultJson, BiosVer);
  AgentStrBufAppend (ResultJson, ",\"system_manufacturer\":");
  JsonEscapeAppend (ResultJson, SysMfg);
  AgentStrBufAppend (ResultJson, ",\"system_product\":");
  JsonEscapeAppend (ResultJson, SysProd);
  AgentStrBufAppend (ResultJson, ",\"cpu_version\":");
  JsonEscapeAppend (ResultJson, CpuVer);
  AgentStrBufAppendFmt (ResultJson, ",\"cpu_cores\":%u}", (UINT32)CpuCores);

  if (VendorUtf8 != NULL) {
    FreePool (VendorUtf8);
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecMemMap (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  EFI_STATUS             Status;
  UINTN                  MapSize;
  EFI_MEMORY_DESCRIPTOR  *Map;
  UINTN                  MapKey;
  UINTN                  DescSize;
  UINT32                 DescVersion;
  UINTN                  Idx;
  UINTN                  Count;
  UINT64                 PagesByType[EfiMaxMemoryType];
  UINT64                 TotalPages;
  EFI_MEMORY_DESCRIPTOR  *Desc;

  (VOID)Args;
  MapSize = 0;
  Map     = NULL;
  Status  = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescSize, &DescVersion);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"GetMemoryMap size query failed\"}");
  }

  MapSize += 8 * DescSize;
  Map      = AllocateZeroPool (MapSize);
  if (Map == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVersion);
  if (EFI_ERROR (Status)) {
    FreePool (Map);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"GetMemoryMap failed: %r\"}", Status);
  }

  ZeroMem (PagesByType, sizeof (PagesByType));
  TotalPages = 0;
  Count      = MapSize / DescSize;
  for (Idx = 0; Idx < Count; Idx++) {
    Desc = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Idx * DescSize);
    if (Desc->Type < EfiMaxMemoryType) {
      PagesByType[Desc->Type] += Desc->NumberOfPages;
    }

    if ((Desc->Type != EfiReservedMemoryType) &&
        (Desc->Type != EfiMemoryMappedIO) &&
        (Desc->Type != EfiMemoryMappedIOPortSpace) &&
        (Desc->Type != EfiUnusableMemory))
    {
      TotalPages += Desc->NumberOfPages;
    }
  }

  FreePool (Map);

  AgentStrBufAppendFmt (
    ResultJson,
    "{\"descriptor_count\":%u,\"usable_ram_mb\":%lu,"
    "\"conventional_mb\":%lu,\"boot_services_mb\":%lu,"
    "\"runtime_services_mb\":%lu,\"acpi_reclaim_mb\":%lu,"
    "\"acpi_nvs_mb\":%lu,\"reserved_mb\":%lu,\"mmio_mb\":%lu}",
    (UINT32)Count,
    (TotalPages * 4ULL) / 1024ULL,
    (PagesByType[EfiConventionalMemory] * 4ULL) / 1024ULL,
    ((PagesByType[EfiBootServicesCode] + PagesByType[EfiBootServicesData]) * 4ULL) / 1024ULL,
    ((PagesByType[EfiRuntimeServicesCode] + PagesByType[EfiRuntimeServicesData]) * 4ULL) / 1024ULL,
    (PagesByType[EfiACPIReclaimMemory] * 4ULL) / 1024ULL,
    (PagesByType[EfiACPIMemoryNVS] * 4ULL) / 1024ULL,
    (PagesByType[EfiReservedMemoryType] * 4ULL) / 1024ULL,
    (PagesByType[EfiMemoryMappedIO] * 4ULL) / 1024ULL
    );
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecAcpiList (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER  *Rsdp;
  EFI_ACPI_DESCRIPTION_HEADER                   *Xsdt;
  EFI_ACPI_DESCRIPTION_HEADER                   *Rsdt;
  EFI_ACPI_DESCRIPTION_HEADER                   *Tbl;
  UINTN                                         Idx;
  UINTN                                         EntryCount;
  UINT64                                        *XsdtPtrs;
  UINT32                                        *RsdtPtrs;
  CHAR8                                         Sig[5];
  CHAR8                                         Oem[7];
  BOOLEAN                                       First;

  (VOID)Args;
  Rsdp = NULL;
  for (Idx = 0; Idx < gST->NumberOfTableEntries; Idx++) {
    if (CompareGuid (&gST->ConfigurationTable[Idx].VendorGuid, &gEfiAcpi20TableGuid)) {
      Rsdp = (EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER *)gST->ConfigurationTable[Idx].VendorTable;
      break;
    }
  }

  if (Rsdp == NULL) {
    for (Idx = 0; Idx < gST->NumberOfTableEntries; Idx++) {
      if (CompareGuid (&gST->ConfigurationTable[Idx].VendorGuid, &gEfiAcpiTableGuid)) {
        Rsdp = (EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER *)gST->ConfigurationTable[Idx].VendorTable;
        break;
      }
    }
  }

  if (Rsdp == NULL) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"ACPI RSDP not found\"}");
  }

  AgentStrBufAppendFmt (ResultJson, "{\"acpi_revision\":%u,\"tables\":[", Rsdp->Revision);
  First = TRUE;

  if ((Rsdp->Revision >= 2) && (Rsdp->XsdtAddress != 0)) {
    Xsdt       = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Rsdp->XsdtAddress;
    EntryCount = (Xsdt->Length - sizeof (EFI_ACPI_DESCRIPTION_HEADER)) / sizeof (UINT64);
    XsdtPtrs   = (UINT64 *)(Xsdt + 1);
    for (Idx = 0; (Idx < EntryCount) && (Idx < 48); Idx++) {
      Tbl = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)XsdtPtrs[Idx];
      if (Tbl == NULL) {
        continue;
      }

      CopyMem (Sig, &Tbl->Signature, 4);
      Sig[4] = '\0';
      CopyMem (Oem, Tbl->OemId, 6);
      Oem[6] = '\0';
      if (!First) {
        AgentStrBufAppendChar (ResultJson, ',');
      }

      First = FALSE;
      AgentStrBufAppend (ResultJson, "{\"sig\":");
      JsonEscapeAppend (ResultJson, Sig);
      AgentStrBufAppendFmt (ResultJson, ",\"len\":%u,\"rev\":%u,\"oem\":", Tbl->Length, Tbl->Revision);
      JsonEscapeAppend (ResultJson, Oem);
      AgentStrBufAppendChar (ResultJson, '}');
    }
  } else if (Rsdp->RsdtAddress != 0) {
    Rsdt       = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Rsdp->RsdtAddress;
    EntryCount = (Rsdt->Length - sizeof (EFI_ACPI_DESCRIPTION_HEADER)) / sizeof (UINT32);
    RsdtPtrs   = (UINT32 *)(Rsdt + 1);
    for (Idx = 0; (Idx < EntryCount) && (Idx < 48); Idx++) {
      Tbl = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)RsdtPtrs[Idx];
      if (Tbl == NULL) {
        continue;
      }

      CopyMem (Sig, &Tbl->Signature, 4);
      Sig[4] = '\0';
      CopyMem (Oem, Tbl->OemId, 6);
      Oem[6] = '\0';
      if (!First) {
        AgentStrBufAppendChar (ResultJson, ',');
      }

      First = FALSE;
      AgentStrBufAppend (ResultJson, "{\"sig\":");
      JsonEscapeAppend (ResultJson, Sig);
      AgentStrBufAppendFmt (ResultJson, ",\"len\":%u,\"rev\":%u,\"oem\":", Tbl->Length, Tbl->Revision);
      JsonEscapeAppend (ResultJson, Oem);
      AgentStrBufAppendChar (ResultJson, '}');
    }
  }

  AgentStrBufAppend (ResultJson, "]}");
  return EFI_SUCCESS;
}

STATIC
EFI_ACPI_DESCRIPTION_HEADER *
FindAcpiTableBySig (
  IN CONST CHAR8  *WantSig,
  IN UINTN        TargetIndex
  )
{
  EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER  *Rsdp = NULL;
  UINTN                                         Idx;
  UINTN                                         Found = 0;

  for (Idx = 0; Idx < gST->NumberOfTableEntries; Idx++) {
    if (CompareGuid (&gST->ConfigurationTable[Idx].VendorGuid, &gEfiAcpi20TableGuid)) {
      Rsdp = (EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER *)gST->ConfigurationTable[Idx].VendorTable;
      break;
    }
  }

  if (Rsdp == NULL) {
    for (Idx = 0; Idx < gST->NumberOfTableEntries; Idx++) {
      if (CompareGuid (&gST->ConfigurationTable[Idx].VendorGuid, &gEfiAcpiTableGuid)) {
        Rsdp = (EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER *)gST->ConfigurationTable[Idx].VendorTable;
        break;
      }
    }
  }

  if (Rsdp == NULL) {
    return NULL;
  }

  if ((AgentAsciiStriCmp (WantSig, "DSDT") == 0) || (AgentAsciiStriCmp (WantSig, "FACS") == 0)) {
    EFI_ACPI_DESCRIPTION_HEADER  *FadtHdr = FindAcpiTableBySig ("FACP", 0);
    if ((FadtHdr != NULL) && (FadtHdr->Length >= sizeof (EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE))) {
      EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE  *Fadt = (EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE *)FadtHdr;
      UINT64  TargetAddr = 0;
      if (AgentAsciiStriCmp (WantSig, "DSDT") == 0) {
        TargetAddr = (Fadt->XDsdt != 0) ? Fadt->XDsdt : (UINT64)Fadt->Dsdt;
      } else {
        TargetAddr = (Fadt->XFirmwareCtrl != 0) ? Fadt->XFirmwareCtrl : (UINT64)Fadt->FirmwareCtrl;
      }

      if (TargetAddr != 0) {
        return (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)TargetAddr;
      }
    } else if ((FadtHdr != NULL) && (FadtHdr->Length >= 44)) {
      UINT32  *Raw32 = (UINT32 *)(UINT8 *)FadtHdr;
      UINT64  TargetAddr = (AgentAsciiStriCmp (WantSig, "DSDT") == 0) ? (UINT64)Raw32[10] : (UINT64)Raw32[9];
      if (TargetAddr != 0) {
        return (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)TargetAddr;
      }
    }

    return NULL;
  }

  if ((Rsdp->Revision >= 2) && (Rsdp->XsdtAddress != 0)) {
    EFI_ACPI_DESCRIPTION_HEADER  *Xsdt = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Rsdp->XsdtAddress;
    UINTN                        Cnt   = (Xsdt->Length - sizeof (EFI_ACPI_DESCRIPTION_HEADER)) / sizeof (UINT64);
    UINT64                       *Ptrs = (UINT64 *)(Xsdt + 1);
    for (Idx = 0; (Idx < Cnt) && (Idx < 128); Idx++) {
      EFI_ACPI_DESCRIPTION_HEADER  *Tbl = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Ptrs[Idx];
      CHAR8                        Sig[5];
      if (Tbl == NULL) {
        continue;
      }

      CopyMem (Sig, &Tbl->Signature, 4);
      Sig[4] = '\0';
      if (AgentAsciiStriCmp (Sig, WantSig) == 0) {
        if (Found == TargetIndex) {
          return Tbl;
        }

        Found++;
      }
    }
  } else if (Rsdp->RsdtAddress != 0) {
    EFI_ACPI_DESCRIPTION_HEADER  *Rsdt = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Rsdp->RsdtAddress;
    UINTN                        Cnt   = (Rsdt->Length - sizeof (EFI_ACPI_DESCRIPTION_HEADER)) / sizeof (UINT32);
    UINT32                       *Ptrs = (UINT32 *)(Rsdt + 1);
    for (Idx = 0; (Idx < Cnt) && (Idx < 128); Idx++) {
      EFI_ACPI_DESCRIPTION_HEADER  *Tbl = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Ptrs[Idx];
      CHAR8                        Sig[5];
      if (Tbl == NULL) {
        continue;
      }

      CopyMem (Sig, &Tbl->Signature, 4);
      Sig[4] = '\0';
      if (AgentAsciiStriCmp (Sig, WantSig) == 0) {
        if (Found == TargetIndex) {
          return Tbl;
        }

        Found++;
      }
    }
  }

  return NULL;
}

EFI_STATUS
EFIAPI
ToolExecAcpiRead (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8                  *SigArg;
  UINT64                       Index  = 0;
  UINT64                       Offset = 0;
  UINT64                       ReqLen = 256;
  EFI_ACPI_DESCRIPTION_HEADER  *Tbl;
  CHAR8                        Sig[5];
  CHAR8                        Oem[7];
  UINTN                        ReadLen;
  UINTN                        Idx;
  UINT8                        *Bytes;
  CHAR8                        AsciiBuf[513];

  SigArg = JsonGetString (JsonGetObjectField (Args, "signature"));
  if ((SigArg == NULL) || (AsciiStrLen (SigArg) != 4)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing 4-char 'signature' e.g. FACP, MCFG, APIC, DSDT\"}");
  }

  AgentToolGetUint64 (Args, "index", &Index);
  AgentToolGetUint64 (Args, "offset", &Offset);
  AgentToolGetUint64 (Args, "length", &ReqLen);
  if ((ReqLen == 0) || (ReqLen > 512)) {
    ReqLen = 256;
  }

  Tbl = FindAcpiTableBySig (SigArg, (UINTN)Index);
  if (Tbl == NULL) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"ACPI table '%a' (index %u) not found\"}", SigArg, (UINT32)Index);
  }

  CopyMem (Sig, &Tbl->Signature, 4);
  Sig[4] = '\0';
  CopyMem (Oem, Tbl->OemId, 6);
  Oem[6] = '\0';

  if (Offset >= Tbl->Length) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"offset %lu >= table length %u\"}", Offset, Tbl->Length);
  }

  ReadLen = (UINTN)ReqLen;
  if (Offset + ReadLen > Tbl->Length) {
    ReadLen = Tbl->Length - (UINTN)Offset;
  }

  AgentStrBufAppend (ResultJson, "{\"sig\":");
  JsonEscapeAppend (ResultJson, Sig);
  AgentStrBufAppendFmt (
    ResultJson,
    ",\"address\":\"0x%lx\",\"len\":%u,\"rev\":%u,\"oem\":",
    (UINT64)(UINTN)Tbl,
    Tbl->Length,
    Tbl->Revision
    );
  JsonEscapeAppend (ResultJson, Oem);

  if ((AgentAsciiStriCmp (Sig, "FACP") == 0) && (Tbl->Length >= sizeof (EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE))) {
    EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE  *Fadt = (EFI_ACPI_2_0_FIXED_ACPI_DESCRIPTION_TABLE *)Tbl;
    AgentStrBufAppendFmt (
      ResultJson,
      ",\"dsdt\":\"0x%lx\",\"facs\":\"0x%lx\",\"sci_int\":%u,\"smi_cmd\":\"0x%x\",\"flags\":\"0x%x\"",
      (Fadt->XDsdt != 0) ? Fadt->XDsdt : (UINT64)Fadt->Dsdt,
      (Fadt->XFirmwareCtrl != 0) ? Fadt->XFirmwareCtrl : (UINT64)Fadt->FirmwareCtrl,
      (UINT32)Fadt->SciInt,
      Fadt->SmiCmd,
      Fadt->Flags
      );
  }

  Bytes = (UINT8 *)Tbl + (UINTN)Offset;
  AgentStrBufAppendFmt (ResultJson, ",\"offset\":%lu,\"bytes_read\":%u,\"hex\":\"", Offset, (UINT32)ReadLen);
  for (Idx = 0; Idx < ReadLen; Idx++) {
    AgentStrBufAppendFmt (ResultJson, "%02X", Bytes[Idx]);
    AsciiBuf[Idx] = ((Bytes[Idx] >= 0x20) && (Bytes[Idx] <= 0x7E)) ? (CHAR8)Bytes[Idx] : '.';
  }

  AsciiBuf[ReadLen] = '\0';
  AgentStrBufAppend (ResultJson, "\",\"ascii\":");
  JsonEscapeAppend (ResultJson, AsciiBuf);
  AgentStrBufAppendChar (ResultJson, '}');
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecSmbiosDump (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  EFI_STATUS               Status;
  EFI_SMBIOS_PROTOCOL      *Smbios = NULL;
  EFI_SMBIOS_HANDLE        Handle;
  EFI_SMBIOS_TABLE_HEADER  *Record;
  UINT64                   WantTypeU64 = 0;
  INT64                    WantType    = -1;
  UINT64                   MaxRec      = 24;
  UINTN                    Count       = 0;

  if (AgentToolGetUint64 (Args, "type", &WantTypeU64)) {
    WantType = (INT64)WantTypeU64;
  }

  AgentToolGetUint64 (Args, "max_records", &MaxRec);
  if ((MaxRec == 0) || (MaxRec > 64)) {
    MaxRec = 24;
  }

  Status = gBS->LocateProtocol (&gEfiSmbiosProtocolGuid, NULL, (VOID **)&Smbios);
  if (EFI_ERROR (Status) || (Smbios == NULL)) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"SMBIOS protocol unavailable: %r\"}", Status);
  }

  AgentStrBufAppendFmt (ResultJson, "{\"filter_type\":%ld,\"records\":[", WantType);
  Handle = SMBIOS_HANDLE_PI_RESERVED;
  while ((Count < (UINTN)MaxRec) && !EFI_ERROR (Smbios->GetNext (Smbios, &Handle, NULL, &Record, NULL))) {
    if ((WantType >= 0) && (Record->Type != (UINT8)WantType)) {
      continue;
    }

    if (Count > 0) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    Count++;
    AgentStrBufAppendFmt (
      ResultJson,
      "{\"type\":%u,\"handle\":\"0x%04x\",\"len\":%u",
      (UINT32)Record->Type,
      (UINT32)Record->Handle,
      (UINT32)Record->Length
      );

    if ((Record->Type == EFI_SMBIOS_TYPE_BIOS_INFORMATION) && (Record->Length >= sizeof (SMBIOS_TABLE_TYPE0))) {
      SMBIOS_TABLE_TYPE0  *T0 = (SMBIOS_TABLE_TYPE0 *)Record;
      AgentStrBufAppend (ResultJson, ",\"vendor\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T0->Vendor));
      AgentStrBufAppend (ResultJson, ",\"version\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T0->BiosVersion));
      AgentStrBufAppend (ResultJson, ",\"release_date\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T0->BiosReleaseDate));
    } else if ((Record->Type == EFI_SMBIOS_TYPE_SYSTEM_INFORMATION) && (Record->Length >= 8)) {
      SMBIOS_TABLE_TYPE1  *T1 = (SMBIOS_TABLE_TYPE1 *)Record;
      AgentStrBufAppend (ResultJson, ",\"manufacturer\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T1->Manufacturer));
      AgentStrBufAppend (ResultJson, ",\"product\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T1->ProductName));
      AgentStrBufAppend (ResultJson, ",\"version\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T1->Version));
      AgentStrBufAppend (ResultJson, ",\"serial\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T1->SerialNumber));
      if (Record->Length >= sizeof (SMBIOS_TABLE_TYPE1)) {
        AgentStrBufAppend (ResultJson, ",\"sku\":");
        JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T1->SKUNumber));
        AgentStrBufAppend (ResultJson, ",\"family\":");
        JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T1->Family));
      }
    } else if ((Record->Type == EFI_SMBIOS_TYPE_BASEBOARD_INFORMATION) && (Record->Length >= 8)) {
      SMBIOS_TABLE_TYPE2  *T2 = (SMBIOS_TABLE_TYPE2 *)Record;
      AgentStrBufAppend (ResultJson, ",\"manufacturer\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T2->Manufacturer));
      AgentStrBufAppend (ResultJson, ",\"product\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T2->ProductName));
      AgentStrBufAppend (ResultJson, ",\"version\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T2->Version));
      AgentStrBufAppend (ResultJson, ",\"serial\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T2->SerialNumber));
    } else if ((Record->Type == EFI_SMBIOS_TYPE_PROCESSOR_INFORMATION) && (Record->Length >= 26)) {
      SMBIOS_TABLE_TYPE4  *T4 = (SMBIOS_TABLE_TYPE4 *)Record;
      AgentStrBufAppend (ResultJson, ",\"socket\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T4->Socket));
      AgentStrBufAppend (ResultJson, ",\"version\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T4->ProcessorVersion));
      AgentStrBufAppendFmt (
        ResultJson,
        ",\"max_mhz\":%u,\"cur_mhz\":%u",
        (UINT32)T4->MaxSpeed,
        (UINT32)T4->CurrentSpeed
        );
      if (Record->Length >= 38) {
        UINT16  Cores   = (T4->CoreCount == 0xFF) ? T4->CoreCount2 : T4->CoreCount;
        UINT16  Threads = (T4->ThreadCount == 0xFF) ? T4->ThreadCount2 : T4->ThreadCount;
        AgentStrBufAppendFmt (ResultJson, ",\"cores\":%u,\"threads\":%u", (UINT32)Cores, (UINT32)Threads);
      }
    } else if ((Record->Type == EFI_SMBIOS_TYPE_MEMORY_DEVICE) && (Record->Length >= 21)) {
      SMBIOS_TABLE_TYPE17  *T17 = (SMBIOS_TABLE_TYPE17 *)Record;
      UINT32  SizeMb = 0;
      if (T17->Size == 0x7FFF) {
        SizeMb = (Record->Length >= 32) ? T17->ExtendedSize : 0;
      } else if (T17->Size != 0xFFFF) {
        SizeMb = ((T17->Size & 0x8000) != 0) ? ((UINT32)(T17->Size & 0x7FFF) / 1024U) : (UINT32)T17->Size;
      }

      AgentStrBufAppend (ResultJson, ",\"locator\":");
      JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T17->DeviceLocator));
      AgentStrBufAppendFmt (ResultJson, ",\"size_mb\":%u", SizeMb);
      if (Record->Length >= 27) {
        AgentStrBufAppendFmt (ResultJson, ",\"speed_mts\":%u", (UINT32)T17->Speed);
        AgentStrBufAppend (ResultJson, ",\"manufacturer\":");
        JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T17->Manufacturer));
        AgentStrBufAppend (ResultJson, ",\"part\":");
        JsonEscapeAppend (ResultJson, GetSmbiosString (Record, T17->PartNumber));
      }
    }

    if (WantType >= 0) {
      UINTN  HexLen = (Record->Length > 64) ? 64 : Record->Length;
      UINTN  K;
      AgentStrBufAppend (ResultJson, ",\"hex\":\"");
      for (K = 0; K < HexLen; K++) {
        AgentStrBufAppendFmt (ResultJson, "%02X", ((UINT8 *)Record)[K]);
      }

      AgentStrBufAppendChar (ResultJson, '"');
    }

    AgentStrBufAppendChar (ResultJson, '}');
  }

  AgentStrBufAppendFmt (ResultJson, "],\"count\":%u}", (UINT32)Count);
  return EFI_SUCCESS;
}
