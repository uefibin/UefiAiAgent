/** @file
  Tool registry, OpenAI schema builder, and unified tool dispatcher.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include "AgentPolicy.h"

EFI_STATUS EFIAPI ToolExecSysInfo (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecSmbiosDump (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecMemMap (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecAcpiList (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecAcpiRead (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecPciScan (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecPciCfgRead (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecPciCfgWrite (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecUsbList (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecMemRead (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecMemWrite (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecIoRead (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecIoWrite (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecCmosRead (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecCpuCpuid (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecMsrRead (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecMsrWrite (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecDiskList (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecDiskReadLba (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecStorageSmart (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecFsList (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecFsRead (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecFsWrite (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecFsFind (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecFsGrep (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecNvramList (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecNvramGet (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecNvramSet (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecBootList (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecBootSet (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecHiiList (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecHiiGet (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecHiiSet (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecSetBootNext (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecNetStatus (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecPowerControl (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecLuaExec (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecCCompile (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);
EFI_STATUS EFIAPI ToolExecEfiRun (IN CONST JSON_VALUE *Args, OUT AGENT_STRBUF *ResultJson);

STATIC
AGENT_PLAN_STATUS
ParsePlanStatusStr (
  IN CONST CHAR8  *Str
  )
{
  if (Str == NULL) {
    return AGENT_PLAN_PENDING;
  }

  if (AgentAsciiStriCmp (Str, "in_progress") == 0) {
    return AGENT_PLAN_IN_PROGRESS;
  }

  if (AgentAsciiStriCmp (Str, "done") == 0) {
    return AGENT_PLAN_DONE;
  }

  if (AgentAsciiStriCmp (Str, "failed") == 0) {
    return AGENT_PLAN_FAILED;
  }

  return AGENT_PLAN_PENDING;
}

STATIC
EFI_STATUS
EFIAPI
ToolExecPlanUpdate (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST JSON_VALUE  *Items = JsonGetObjectField (Args, "items");
  CONST CHAR8       *Action = JsonGetString (JsonGetObjectField (Args, "action"));

  if ((Items != NULL) && (JsonArrayLen (Items) > 0)) {
    UINTN  Cnt = JsonArrayLen (Items);
    UINTN  I;
    AgentPlanClear ();
    for (I = 0; (I < Cnt) && (I < AGENT_PLAN_MAX_ITEMS); I++) {
      CONST JSON_VALUE  *Obj = JsonArrayGet (Items, I);
      CONST CHAR8       *Title = JsonGetString (JsonGetObjectField (Obj, "title"));
      CONST CHAR8       *StStr = JsonGetString (JsonGetObjectField (Obj, "status"));
      if ((Title != NULL) && (*Title != '\0')) {
        AgentPlanAdd (Title, ParsePlanStatusStr (StStr));
      }
    }
  } else if (Action != NULL) {
    if (AgentAsciiStriCmp (Action, "clear") == 0) {
      AgentPlanClear ();
    } else if (AgentAsciiStriCmp (Action, "add") == 0) {
      CONST CHAR8  *Title = JsonGetString (JsonGetObjectField (Args, "title"));
      CONST CHAR8  *StStr = JsonGetString (JsonGetObjectField (Args, "status"));
      AgentPlanAdd (Title, ParsePlanStatusStr (StStr));
    } else if (AgentAsciiStriCmp (Action, "set_status") == 0) {
      UINT64       Idx   = 0;
      CONST CHAR8  *StStr = JsonGetString (JsonGetObjectField (Args, "status"));
      if (AgentToolGetUint64 (Args, "index", &Idx)) {
        AgentPlanSetStatus ((UINTN)Idx, ParsePlanStatusStr (StStr));
      }
    }
  }

  AgentPlanFormatJson (ResultJson);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
ToolExecMemorySave (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8   *Note = JsonGetString (JsonGetObjectField (Args, "note"));
  CONST CHAR8   *Mode = JsonGetString (JsonGetObjectField (Args, "mode"));
  BOOLEAN       Replace;
  VOID          *OldBuf = NULL;
  UINTN         OldSize = 0;
  AGENT_STRBUF  Buf;
  EFI_STATUS    Status;

  if ((Note == NULL) || (*Note == '\0')) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing required 'note' string\"}");
  }

  Replace = (Mode != NULL) && (AgentAsciiStriCmp (Mode, "replace") == 0);
  if (EFI_ERROR (AgentStrBufInit (&Buf, 256))) {
    return EFI_OUT_OF_RESOURCES;
  }

  if (!Replace && !EFI_ERROR (AgentReadFileFromEsp (AGENT_MEMORY_PATH, 4096U, &OldBuf, &OldSize)) && (OldBuf != NULL) && (OldSize > 0)) {
    AgentStrBufAppendLen (&Buf, (CONST CHAR8 *)OldBuf, OldSize);
    if ((Buf.Length > 0) && (Buf.Data[Buf.Length - 1] != '\n')) {
      AgentStrBufAppendChar (&Buf, '\n');
    }
  }

  if (Buf.Length + AsciiStrLen (Note) + 4U > 4096U) {
    if (OldBuf != NULL) FreePool (OldBuf);
    AgentStrBufFree (&Buf);
    return AgentStrBufAppend (ResultJson, "{\"error\":\"memory.md would exceed 4KB cap (use mode='replace' or /memory clear)\"}");
  }

  AgentStrBufAppendFmt (&Buf, "- %a\n", Note);
  Status = AgentWriteFileToEsp (AGENT_MEMORY_PATH, Buf.Data, Buf.Length);
  AgentAuditRecordFsWrite (AGENT_MEMORY_PATH, (OldBuf != NULL), (CONST UINT8 *)OldBuf, OldSize, Buf.Length, !EFI_ERROR (Status));
  if (OldBuf != NULL) FreePool (OldBuf);
  AgentStrBufFree (&Buf);

  if (EFI_ERROR (Status)) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Failed to save memory.md: %r\"}", Status);
  }

  return AgentStrBufAppend (ResultJson, "{\"status\":\"ok\",\"path\":\"\\\\EFI\\\\AiAgent\\\\memory.md\"}");
}

STATIC CONST AGENT_TOOL_DEF  mToolTable[] = {
  {
    "sys_info",
    "Get UEFI firmware version, RTC time, SMBIOS BIOS/System/CPU details.",
    "{\"type\":\"object\",\"properties\":{},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecSysInfo
  },
  {
    "smbios_dump",
    "Dump SMBIOS structures by type (0=BIOS,1=System,2=Board,4=CPU,17=RAM; omit type for summary).",
    "{\"type\":\"object\",\"properties\":{\"type\":{\"type\":\"integer\"},\"max_records\":{\"type\":\"integer\"}},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecSmbiosDump
  },
  {
    "mem_map",
    "Inspect UEFI physical memory map summary in MB by memory type.",
    "{\"type\":\"object\",\"properties\":{},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecMemMap
  },
  {
    "mem_read",
    "Read physical memory or MMIO safely (traps #GP/#PF; verify address via mem_map/pci_scan first and do not retry faulting addresses).",
    "{\"type\":\"object\",\"properties\":{\"address\":{\"type\":\"string\",\"description\":\"Physical/MMIO hex address e.g. 0xFEE00020\"},\"width\":{\"type\":\"integer\",\"enum\":[8,16,32,64]},\"count\":{\"type\":\"integer\"}},\"required\":[\"address\"]}",
    TOOL_SAFE_READONLY,
    ToolExecMemRead
  },
  {
    "mem_write",
    "Write physical memory or MMIO (width 8/16/32/64, requires confirmation).",
    "{\"type\":\"object\",\"properties\":{\"address\":{\"type\":\"string\",\"description\":\"Aligned hex address\"},\"width\":{\"type\":\"integer\",\"enum\":[8,16,32,64]},\"value\":{\"type\":\"string\",\"description\":\"Hex or decimal value\"}},\"required\":[\"address\",\"value\"]}",
    TOOL_HIGH_RISK,
    ToolExecMemWrite
  },
  {
    "io_read",
    "Read x86 I/O port 0x0000..0xFFFF (width 8/16/32, count 1..16).",
    "{\"type\":\"object\",\"properties\":{\"port\":{\"type\":\"string\",\"description\":\"Port hex/int e.g. 0x80 or 0xCF8\"},\"width\":{\"type\":\"integer\",\"enum\":[8,16,32]},\"count\":{\"type\":\"integer\"}},\"required\":[\"port\"]}",
    TOOL_SAFE_READONLY,
    ToolExecIoRead
  },
  {
    "io_write",
    "Write x86 I/O port 0x0000..0xFFFF (width 8/16/32, requires confirmation).",
    "{\"type\":\"object\",\"properties\":{\"port\":{\"type\":\"string\",\"description\":\"Port hex/int\"},\"width\":{\"type\":\"integer\",\"enum\":[8,16,32]},\"value\":{\"type\":\"string\",\"description\":\"Value hex/int\"}},\"required\":[\"port\",\"value\"]}",
    TOOL_HIGH_RISK,
    ToolExecIoWrite
  },
  {
    "cmos_read",
    "Read CMOS/RTC RAM (offset 0..127, length 1..128) via I/O ports 0x70/0x71.",
    "{\"type\":\"object\",\"properties\":{\"offset\":{\"type\":\"integer\"},\"length\":{\"type\":\"integer\"}},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecCmosRead
  },
  {
    "cpu_cpuid",
    "Execute x86 CPUID instruction for leaf and optional subleaf.",
    "{\"type\":\"object\",\"properties\":{\"leaf\":{\"type\":\"string\",\"description\":\"CPUID leaf hex/int e.g. 0x0 or 0x1\"},\"subleaf\":{\"type\":\"string\"}},\"required\":[\"leaf\"]}",
    TOOL_SAFE_READONLY,
    ToolExecCpuCpuid
  },
  {
    "msr_read",
    "Read 64-bit x86 MSR safely (traps #GP; verify CPU support via cpu_cpuid first and do not retry unsupported MSRs).",
    "{\"type\":\"object\",\"properties\":{\"msr\":{\"type\":\"string\",\"description\":\"MSR index hex/int\"}},\"required\":[\"msr\"]}",
    TOOL_SAFE_READONLY,
    ToolExecMsrRead
  },
  {
    "msr_write",
    "Write 64-bit x86 MSR (requires confirmation).",
    "{\"type\":\"object\",\"properties\":{\"msr\":{\"type\":\"string\"},\"value\":{\"type\":\"string\"}},\"required\":[\"msr\",\"value\"]}",
    TOOL_HIGH_RISK,
    ToolExecMsrWrite
  },
  {
    "acpi_list",
    "List firmware ACPI tables (RSDP/XSDT signatures, lengths, OEM IDs).",
    "{\"type\":\"object\",\"properties\":{},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecAcpiList
  },
  {
    "acpi_read",
    "Read an ACPI table content slice (FACP, MCFG, APIC, DMAR, DSDT, FACS, SSDT).",
    "{\"type\":\"object\",\"properties\":{\"signature\":{\"type\":\"string\",\"description\":\"4-char signature e.g. FACP\"},\"index\":{\"type\":\"integer\"},\"offset\":{\"type\":\"integer\"},\"length\":{\"type\":\"integer\"}},\"required\":[\"signature\"]}",
    TOOL_SAFE_READONLY,
    ToolExecAcpiRead
  },
  {
    "pci_scan",
    "Enumerate PCIe devices (BDF, VendorID, DeviceID, ClassCode, Type).",
    "{\"type\":\"object\",\"properties\":{},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecPciScan
  },
  {
    "pci_cfg_read",
    "Read PCIe configuration space via EFI_PCI_IO_PROTOCOL (bus/dev/func/offset/width/count).",
    "{\"type\":\"object\",\"properties\":{\"seg\":{\"type\":\"integer\"},\"bus\":{\"type\":\"integer\"},\"dev\":{\"type\":\"integer\"},\"func\":{\"type\":\"integer\"},\"offset\":{\"type\":\"string\"},\"width\":{\"type\":\"integer\",\"enum\":[8,16,32]},\"count\":{\"type\":\"integer\"}},\"required\":[\"bus\",\"dev\",\"func\"]}",
    TOOL_SAFE_READONLY,
    ToolExecPciCfgRead
  },
  {
    "pci_cfg_write",
    "Write PCIe configuration space via EFI_PCI_IO_PROTOCOL (requires confirmation).",
    "{\"type\":\"object\",\"properties\":{\"seg\":{\"type\":\"integer\"},\"bus\":{\"type\":\"integer\"},\"dev\":{\"type\":\"integer\"},\"func\":{\"type\":\"integer\"},\"offset\":{\"type\":\"string\"},\"width\":{\"type\":\"integer\",\"enum\":[8,16,32]},\"value\":{\"type\":\"string\"}},\"required\":[\"bus\",\"dev\",\"func\",\"offset\",\"value\"]}",
    TOOL_HIGH_RISK,
    ToolExecPciCfgWrite
  },
  {
    "usb_list",
    "Safely list USB host controllers (xHCI/EHCI/OHCI/UHCI) and all enumerated USB devices/interfaces with VID:PID, class, 0-based/1-based port numbers, and port chains using cached descriptors only (zero bus traffic, never hangs). Use this first for any USB port/device query.",
    "{\"type\":\"object\",\"properties\":{\"port\":{\"type\":\"integer\",\"description\":\"Optional root port number filter (matches both 1-based xHCI port and 0-based UEFI ParentPortNumber)\"}},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecUsbList
  },
  {
    "disk_list",
    "Enumerate Block I/O disks and partitions with size, block size, and device path.",
    "{\"type\":\"object\",\"properties\":{},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecDiskList
  },
  {
    "disk_read_lba",
    "Read a raw sector (LBA) from a Block I/O disk (hex + ASCII preview up to 256 bytes).",
    "{\"type\":\"object\",\"properties\":{\"disk_index\":{\"type\":\"integer\"},\"lba\":{\"type\":\"integer\"},\"preview_bytes\":{\"type\":\"integer\"}},\"required\":[\"disk_index\",\"lba\"]}",
    TOOL_SAFE_READONLY,
    ToolExecDiskReadLba
  },
  {
    "storage_smart",
    "Read NVMe/SATA Identify and SMART health telemetry (temp, wear, spare, power-on hours, media errors).",
    "{\"type\":\"object\",\"properties\":{},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecStorageSmart
  },
  {
    "net_status",
    "Check UEFI NIC MAC addresses, link status, IPv4 address, and DNS servers.",
    "{\"type\":\"object\",\"properties\":{},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecNetStatus
  },
  {
    "fs_list",
    "List files/dirs on ESP or specified volume (use path='volumes' to enumerate all fsN: volumes).",
    "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"Dir path, 'fs1:\\\\EFI', or 'volumes'\"},\"volume\":{\"type\":\"integer\"}},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecFsList
  },
  {
    "fs_read",
    "Read a text or binary hex slice from any SimpleFileSystem volume (supports offset, length, encoding).",
    "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"File path e.g. \\\\\\\\EFI\\\\\\\\AiAgent\\\\\\\\agent.ini or fs1:\\\\\\\\foo\"},\"volume\":{\"type\":\"integer\"},\"offset\":{\"type\":\"integer\"},\"length\":{\"type\":\"integer\"},\"encoding\":{\"type\":\"string\",\"enum\":[\"text\",\"hex\"]}},\"required\":[\"path\"]}",
    TOOL_SAFE_READONLY,
    ToolExecFsRead
  },
  {
    "fs_write",
    "Write a file to ESP: UTF-8 text (default), raw binary hex (encoding='hex'), or direct physical memory dump (from_addr + length, up to 4MB).",
    "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"Destination file path on ESP\"},\"content\":{\"type\":\"string\",\"description\":\"UTF-8 text or hex bytes (when encoding='hex')\"},\"encoding\":{\"type\":\"string\",\"enum\":[\"text\",\"hex\"]},\"from_addr\":{\"type\":\"string\",\"description\":\"Physical memory address (hex or integer) to dump directly to file\"},\"length\":{\"type\":\"integer\",\"description\":\"Byte count (1..4194304) for from_addr memory dump\"}},\"required\":[\"path\"]}",
    TOOL_MUTATING,
    ToolExecFsWrite
  },
  {
    "fs_find",
    "Recursively find files/dirs on ESP or fsN: volume by wildcard or substring pattern (bounded depth, result limit, timeout, ESC cancel, safe handle cleanup).",
    "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"Root dir e.g. \\\\EFI\\\\AiAgent or fs1:\\\\EFI\"},\"volume\":{\"type\":\"integer\"},\"pattern\":{\"type\":\"string\",\"description\":\"Optional case-insensitive wildcard (* ?) or substring match on filename\"},\"max_depth\":{\"type\":\"integer\",\"description\":\"1..16 (default 6)\"},\"max_results\":{\"type\":\"integer\",\"description\":\"1..500 (default 100)\"},\"timeout_sec\":{\"type\":\"integer\",\"description\":\"1..60 (default 15)\"}},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecFsFind
  },
  {
    "fs_grep",
    "Recursively search file contents on ESP or fsN: volume for a text query with line numbers and snippets (bounded hits/file size/depth, timeout, ESC cancel, safe handle cleanup).",
    "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"File or root dir e.g. \\\\EFI\\\\AiAgent or fs1:\\\\src\"},\"volume\":{\"type\":\"integer\"},\"query\":{\"type\":\"string\",\"description\":\"Text string to search for\"},\"ignore_case\":{\"type\":\"boolean\",\"description\":\"Case-insensitive search (default true)\"},\"ext\":{\"type\":\"string\",\"description\":\"Optional comma-separated extension filter e.g. .c,.h,.inf\"},\"include_binary\":{\"type\":\"boolean\",\"description\":\"Search binary files too (default false)\"},\"max_depth\":{\"type\":\"integer\",\"description\":\"1..16 (default 8)\"},\"max_hits\":{\"type\":\"integer\",\"description\":\"1..100 (default 30)\"},\"max_file_kb\":{\"type\":\"integer\",\"description\":\"1..8192 (default 1024)\"},\"context_chars\":{\"type\":\"integer\",\"description\":\"0..400 (default 120)\"},\"timeout_sec\":{\"type\":\"integer\",\"description\":\"1..60 (default 20)\"}},\"required\":[\"query\"]}",
    TOOL_SAFE_READONLY,
    ToolExecFsGrep
  },
  {
    "nvram_list",
    "List UEFI NVRAM variables (optionally filtered by prefix such as 'Boot').",
    "{\"type\":\"object\",\"properties\":{\"prefix\":{\"type\":\"string\",\"description\":\"Optional name prefix filter\"}},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecNvramList
  },
  {
    "nvram_get",
    "Read a UEFI NVRAM variable by name (auto-resolves vendor GUID; supports offset & length slice).",
    "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"namespace\":{\"type\":\"string\",\"enum\":[\"global\",\"agent\"]},\"guid\":{\"type\":\"string\"},\"offset\":{\"type\":\"integer\"},\"length\":{\"type\":\"integer\"}},\"required\":[\"name\"]}",
    TOOL_SAFE_READONLY,
    ToolExecNvramGet
  },
  {
    "nvram_set",
    "Write, offset-patch, or delete a UEFI NVRAM variable (supports vendor guid, auto-backup; blocks PK/KEK/db/dbx).",
    "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"},\"hex_data\":{\"type\":\"string\",\"description\":\"Hex bytes e.g. 0102 or empty to delete\"},\"volatile\":{\"type\":\"boolean\"},\"namespace\":{\"type\":\"string\",\"enum\":[\"agent\",\"global\"]},\"guid\":{\"type\":\"string\"},\"offset\":{\"type\":\"integer\"},\"backup\":{\"type\":\"boolean\"}},\"required\":[\"name\",\"hex_data\"]}",
    TOOL_HIGH_RISK,
    ToolExecNvramSet
  },
  {
    "boot_list",
    "List UEFI BootCurrent, BootNext, BootOrder, and all BootXXXX entries with device paths.",
    "{\"type\":\"object\",\"properties\":{},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecBootList
  },
  {
    "boot_set",
    "Update UEFI BootOrder, toggle BootXXXX active flag, or set BootNext (requires confirmation).",
    "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"set_order\",\"set_active\",\"set_next\"]},\"order\":{\"type\":\"string\",\"description\":\"Comma-separated 4-hex list e.g. 0001,0002\"},\"boot_num\":{\"type\":\"string\"},\"active\":{\"type\":\"boolean\"}},\"required\":[\"action\"]}",
    TOOL_HIGH_RISK,
    ToolExecBootSet
  },
  {
    "hii_list",
    "Parse UEFI HII/IFR BIOS Setup formsets, varstore GUIDs, offsets, widths, and options.",
    "{\"type\":\"object\",\"properties\":{\"filter\":{\"type\":\"string\"},\"detail\":{\"type\":\"boolean\"},\"package_index\":{\"type\":\"integer\"},\"max_items\":{\"type\":\"integer\"}},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecHiiList
  },
  {
    "hii_get",
    "Read a BIOS Setup / HII variable slice via EFI_HII_CONFIG_ROUTING_PROTOCOL (with NVRAM fallback).",
    "{\"type\":\"object\",\"properties\":{\"guid\":{\"type\":\"string\"},\"name\":{\"type\":\"string\"},\"offset\":{\"type\":\"integer\"},\"width\":{\"type\":\"integer\"}},\"required\":[\"guid\",\"name\"]}",
    TOOL_SAFE_READONLY,
    ToolExecHiiGet
  },
  {
    "hii_set",
    "Safely modify a BIOS Setup option via EFI_HII_CONFIG_ROUTING_PROTOCOL RouteConfig (requires confirmation).",
    "{\"type\":\"object\",\"properties\":{\"guid\":{\"type\":\"string\"},\"name\":{\"type\":\"string\"},\"offset\":{\"type\":\"integer\"},\"width\":{\"type\":\"integer\",\"enum\":[1,2,4,8]},\"value\":{\"type\":\"string\"}},\"required\":[\"guid\",\"name\",\"offset\",\"width\",\"value\"]}",
    TOOL_HIGH_RISK,
    ToolExecHiiSet
  },
  {
    "set_boot_next",
    "Set UEFI BootNext variable to a 4-hex-digit BootXXXX entry (requires confirmation).",
    "{\"type\":\"object\",\"properties\":{\"boot_num\":{\"type\":\"string\",\"description\":\"4 hex digits e.g. 0001\"}},\"required\":[\"boot_num\"]}",
    TOOL_HIGH_RISK,
    ToolExecSetBootNext
  },
  {
    "power_control",
    "Reboot or shut down the machine via UEFI ResetSystem (requires confirmation).",
    "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"reboot_warm\",\"reboot_cold\",\"shutdown\"]}},\"required\":[\"action\"]}",
    TOOL_HIGH_RISK,
    ToolExecPowerControl
  },
  {
    "lua_exec",
    "Execute an embedded Lua 5.4.7 script directly inside UEFI (no Shell dependency). Preloaded modules: uefi (call/tools/hex/unhex/json_encode/json_decode), mem (read/read_u8..u64/write/write_u8..u64/map, IDT fault-safe), hw (io_read/io_write/msr_read/msr_write/cpuid/cmos_read/pci_scan/pci_read/pci_write), fs (volumes/list/stat/read/write/mkdir/delete/copy, binary-safe), disk (list/read/write), efi (info/time/stall/handles/protocols/start_image/connect/disconnect/nvram_list/nvram_get/nvram_set/acpi_list/acpi_table/smbios/boot_list/boot_set/hii_list/hii_get/hii_set/reset), gop (info/read_rect). Set read_only=true for safe inspections & binary parsing (auto-allowed under ReadOnlyMode or policy lua_ro). Standard libs: base/string(with pack/unpack)/table/math/utf8/coroutine.",
    "{\"type\":\"object\",\"properties\":{\"code\":{\"type\":\"string\",\"description\":\"Inline Lua 5.4 source code\"},\"script_path\":{\"type\":\"string\",\"description\":\"Optional ESP/fsN: path to a .lua script file\"},\"args\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"Optional arguments exposed as global arg table\"},\"read_only\":{\"type\":\"boolean\",\"description\":\"Run in read-only sandbox blocking all write/exec primitives (default false)\"},\"timeout_sec\":{\"type\":\"integer\",\"description\":\"Timeout in seconds (1..120, default 15)\"}},\"required\":[]}",
    TOOL_MUTATING,
    ToolExecLuaExec
  },
  {
    "c_compile",
    "Compile C source directly inside UEFI into a PE32+ X64 .efi image using embedded TinyCC (zero external toolchain). Built-in headers: <uefi.h>, <stdint.h>, <stddef.h>, <stdbool.h>, <stdarg.h>, <limits.h>, <stdio.h>, <stdlib.h>, <string.h>. Auto CRT wraps EfiMain, efi_main, or main(argc, argv) with printf/sprintf/malloc/memcpy/UEFI globals (gImageHandle/gST/gBS/gRT) and inline asm helpers (io_in8..32/io_out8..32/rdmsr/wrmsr/rdtsc/cpuid_ex). Omit output_path and set run=false for syntax-check only; set run=true to execute in memory and capture ConOut output (protected by CPU exception + timer timeout/ESC kill). Prefer built-in fs_find/fs_grep for searching files instead of writing custom C directory walkers.",
    "{\"type\":\"object\",\"properties\":{\"code\":{\"type\":\"string\",\"description\":\"Inline C source code\"},\"source_path\":{\"type\":\"string\",\"description\":\"Optional ESP/fsN: path to a .c file\"},\"output_path\":{\"type\":\"string\",\"description\":\"Optional ESP/fsN: path to save compiled .efi\"},\"subsystem\":{\"type\":\"string\",\"enum\":[\"efiapp\",\"efiboot\",\"efiruntime\"]},\"entry\":{\"type\":\"string\",\"description\":\"auto (default), EfiMain, efi_main, main, or custom symbol\"},\"include_dir\":{\"type\":\"string\",\"description\":\"Optional extra include directory\"},\"no_crt\":{\"type\":\"boolean\",\"description\":\"Omit built-in UEFI CRT wrapper\"},\"run\":{\"type\":\"boolean\",\"description\":\"Load and start compiled image in memory and capture ConOut\"},\"args\":{\"type\":\"string\",\"description\":\"Optional command line arguments when run=true\"},\"timeout_sec\":{\"type\":\"integer\",\"description\":\"Execution timeout in seconds (1..300, default 30)\"}},\"required\":[]}",
    TOOL_MUTATING,
    ToolExecCCompile
  },
  {
    "efi_run",
    "Load and execute an existing .efi image from ESP/fsN: via LoadImage/StartImage and capture ConOut/StdErr output (protected by CPU exception + timer timeout/ESC kill; zero Shell dependency; requires confirmation).",
    "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"ESP or fsN: path to .efi image\"},\"args\":{\"type\":\"string\",\"description\":\"Optional command line arguments passed in LoadOptions\"},\"timeout_sec\":{\"type\":\"integer\",\"description\":\"Execution timeout in seconds (1..300, default 30)\"}},\"required\":[\"path\"]}",
    TOOL_HIGH_RISK,
    ToolExecEfiRun
  },
  {
    "plan_update",
    "Update the agent's structured task checklist for multi-step hardware investigations.",
    "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"clear\",\"add\",\"set_status\"]},\"title\":{\"type\":\"string\"},\"index\":{\"type\":\"integer\"},\"status\":{\"type\":\"string\",\"enum\":[\"pending\",\"in_progress\",\"done\",\"failed\"]},\"items\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"title\":{\"type\":\"string\"},\"status\":{\"type\":\"string\"}}}}},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecPlanUpdate
  },
  {
    "memory_save",
    "Persist verified hardware facts across reboots into \\\\EFI\\\\AiAgent\\\\memory.md (requires confirmation).",
    "{\"type\":\"object\",\"properties\":{\"note\":{\"type\":\"string\"},\"mode\":{\"type\":\"string\",\"enum\":[\"append\",\"replace\"]}},\"required\":[\"note\"]}",
    TOOL_MUTATING,
    ToolExecMemorySave
  }
};

BOOLEAN
AgentToolGetUint64 (
  IN  CONST JSON_VALUE  *Obj,
  IN  CONST CHAR8       *Key,
  OUT UINT64            *OutVal
  )
{
  CONST JSON_VALUE  *Field;
  INT64             IntVal;
  CONST CHAR8       *StrVal;

  if ((Obj == NULL) || (Key == NULL) || (OutVal == NULL)) {
    return FALSE;
  }

  Field = JsonGetObjectField (Obj, Key);
  if (Field == NULL) {
    return FALSE;
  }

  if (JsonGetInt (Field, &IntVal)) {
    if (IntVal < 0) {
      return FALSE;
    }

    *OutVal = (UINT64)IntVal;
    return TRUE;
  }

  StrVal = JsonGetString (Field);
  if (StrVal != NULL) {
    return AgentParseUint64 (StrVal, OutVal);
  }

  return FALSE;
}

UINTN
AgentToolsCount (
  VOID
  )
{
  return sizeof (mToolTable) / sizeof (mToolTable[0]);
}

CONST AGENT_TOOL_DEF *
AgentToolsGet (
  IN UINTN  Index
  )
{
  if (Index >= AgentToolsCount ()) {
    return NULL;
  }

  return &mToolTable[Index];
}

CONST AGENT_TOOL_DEF *
AgentToolsFind (
  IN CONST CHAR8  *Name
  )
{
  UINTN  Idx;

  if (Name == NULL) {
    return NULL;
  }

  for (Idx = 0; Idx < AgentToolsCount (); Idx++) {
    if (AgentAsciiStriCmp (mToolTable[Idx].Name, Name) == 0) {
      return &mToolTable[Idx];
    }
  }

  return NULL;
}

EFI_STATUS
AgentToolsBuildOpenAiSchema (
  IN OUT AGENT_STRBUF  *Buf
  )
{
  UINTN       Idx;
  EFI_STATUS  Status;

  if (Buf == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = AgentStrBufAppendChar (Buf, '[');
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Idx = 0; Idx < AgentToolsCount (); Idx++) {
    if (Idx > 0) {
      AgentStrBufAppendChar (Buf, ',');
    }

    AgentStrBufAppend (Buf, "{\"type\":\"function\",\"function\":{\"name\":");
    JsonEscapeAppend (Buf, mToolTable[Idx].Name);
    AgentStrBufAppend (Buf, ",\"description\":");
    JsonEscapeAppend (Buf, mToolTable[Idx].Description);
    AgentStrBufAppend (Buf, ",\"parameters\":");
    AgentStrBufAppend (Buf, mToolTable[Idx].ParametersSchemaJson);
    AgentStrBufAppend (Buf, "}}");
  }

  return AgentStrBufAppendChar (Buf, ']');
}

EFI_STATUS
AgentToolsExecute (
  IN  CONST CHAR8   *Name,
  IN  CONST CHAR8   *ArgsJson,
  OUT AGENT_STRBUF  *ResultJson
  )
{
  CONST AGENT_TOOL_DEF  *Def;
  JSON_VALUE            *ArgsObj;
  EFI_STATUS            Status;
  CONST CHAR8           *Input;

  if ((Name == NULL) || (ResultJson == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Def = AgentToolsFind (Name);
  if (Def == NULL) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"Unknown tool: %a\"}", Name);
  }

  Input   = ((ArgsJson == NULL) || (*ArgsJson == '\0')) ? "{}" : ArgsJson;
  ArgsObj = NULL;
  Status  = JsonParse (Input, AsciiStrLen (Input), &ArgsObj);
  if (EFI_ERROR (Status) || (ArgsObj == NULL) || (ArgsObj->Type != JSON_OBJECT)) {
    if (ArgsObj != NULL) {
      JsonFree (ArgsObj);
    }

    return AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid JSON arguments\"}");
  }

  Status = Def->Execute (ArgsObj, ResultJson);
  JsonFree (ArgsObj);
  return Status;
}
