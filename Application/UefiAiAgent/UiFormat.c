/** @file
  Structured, human-friendly formatter for UEFI tool arguments and JSON results.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentUi.h"
#include "AgentJson.h"

STATIC BOOLEAN  mUiRawMode = FALSE;

VOID
AgentUiSetRawMode (
  IN BOOLEAN  RawMode
  )
{
  mUiRawMode = RawMode;
}

BOOLEAN
AgentUiGetRawMode (
  VOID
  )
{
  return mUiRawMode;
}

STATIC
VOID
AppendSanitizedCell (
  IN OUT AGENT_STRBUF  *Out,
  IN     CONST CHAR8   *Text,
  IN     UINTN         MaxLen
  )
{
  UINTN  Len;
  UINTN  Idx;
  UINTN  KeepPrefix;
  UINTN  KeepSuffix;

  if ((Text == NULL) || (*Text == '\0')) {
    AgentStrBufAppend (Out, "-");
    return;
  }

  Len = AsciiStrLen (Text);
  if ((MaxLen >= 8) && (Len > MaxLen)) {
    UINTN  SuffixStart;

    KeepPrefix  = AgentUtf8SafeTruncLen (Text, (MaxLen - 2) / 2);
    KeepSuffix  = MaxLen - 2 - KeepPrefix;
    SuffixStart = Len - KeepSuffix;
    while ((SuffixStart < Len) && ((((UINT8)Text[SuffixStart]) & 0xC0U) == 0x80U)) {
      SuffixStart++;
    }

    for (Idx = 0; Idx < KeepPrefix; Idx++) {
      CHAR8  Ch = Text[Idx];
      if ((Ch == '|') || (Ch == '\r') || (Ch == '\n')) {
        Ch = ' ';
      }

      AgentStrBufAppendChar (Out, Ch);
    }

    AgentStrBufAppend (Out, "..");
    for (Idx = SuffixStart; Idx < Len; Idx++) {
      CHAR8  Ch = Text[Idx];
      if ((Ch == '|') || (Ch == '\r') || (Ch == '\n')) {
        Ch = ' ';
      }

      AgentStrBufAppendChar (Out, Ch);
    }

    return;
  }

  for (Idx = 0; Idx < Len; Idx++) {
    CHAR8  Ch = Text[Idx];
    if ((Ch == '|') || (Ch == '\r') || (Ch == '\n')) {
      Ch = ' ';
    }

    AgentStrBufAppendChar (Out, Ch);
  }
}

STATIC
VOID
AppendCompactScalar (
  IN OUT AGENT_STRBUF      *Out,
  IN     CONST JSON_VALUE  *Val,
  IN     UINTN             MaxStrLen
  )
{
  AGENT_STRBUF  Tmp;
  UINTN         Len;

  if (Val == NULL) {
    AgentStrBufAppend (Out, "null");
    return;
  }

  switch (Val->Type) {
    case JSON_NULL:
      AgentStrBufAppend (Out, "null");
      break;

    case JSON_BOOL:
      AgentStrBufAppend (Out, Val->U.BoolVal ? "true" : "false");
      break;

    case JSON_NUMBER:
      if (Val->U.NumVal.Raw != NULL) {
        AgentStrBufAppend (Out, Val->U.NumVal.Raw);
      } else {
        AgentStrBufAppendFmt (Out, "%ld", Val->U.NumVal.IntVal);
      }

      break;

    case JSON_STRING:
      if (Val->U.StrVal == NULL) {
        AgentStrBufAppend (Out, "");
        break;
      }

      Len = AsciiStrLen (Val->U.StrVal);
      if ((MaxStrLen > 16) && (Len > MaxStrLen)) {
        AgentStrBufAppendLen (Out, Val->U.StrVal, MaxStrLen);
        AgentStrBufAppendFmt (Out, "... (+%u chars)", (UINT32)(Len - MaxStrLen));
      } else {
        AgentStrBufAppend (Out, Val->U.StrVal);
      }

      break;

    case JSON_ARRAY:
    {
      UINTN  Cnt = JsonArrayLen (Val);
      UINTN  Idx;
      UINTN  Limit = (Cnt > 10) ? 10 : Cnt;

      AgentStrBufAppendChar (Out, '[');
      for (Idx = 0; Idx < Limit; Idx++) {
        if (Idx > 0) {
          AgentStrBufAppend (Out, ", ");
        }

        AppendCompactScalar (Out, JsonArrayGet (Val, Idx), 48);
      }

      if (Cnt > Limit) {
        AgentStrBufAppendFmt (Out, ", +%u more", (UINT32)(Cnt - Limit));
      }

      AgentStrBufAppendChar (Out, ']');
      break;
    }

    case JSON_OBJECT:
      if (!EFI_ERROR (AgentStrBufInit (&Tmp, 128))) {
        JsonSerialize (Val, &Tmp);
        if ((Tmp.Data != NULL) && (Tmp.Length > 120)) {
          AgentStrBufAppendLen (Out, Tmp.Data, 120);
          AgentStrBufAppend (Out, "...");
        } else if (Tmp.Data != NULL) {
          AgentStrBufAppend (Out, Tmp.Data);
        }

        AgentStrBufFree (&Tmp);
      }

      break;
  }
}

VOID
AgentFormatToolArgsPretty (
  IN  CONST CHAR8   *ArgsJson,
  OUT AGENT_STRBUF  *Out
  )
{
  JSON_VALUE  *Root;
  UINTN       Idx;

  if (Out == NULL) {
    return;
  }

  if ((ArgsJson == NULL) || (*ArgsJson == '\0')) {
    AgentStrBufAppend (Out, "(no args)");
    return;
  }

  Root = NULL;
  if (EFI_ERROR (JsonParse (ArgsJson, AsciiStrLen (ArgsJson), &Root)) || (Root == NULL)) {
    AgentStrBufAppend (Out, ArgsJson);
    return;
  }

  if (Root->Type != JSON_OBJECT) {
    AppendCompactScalar (Out, Root, 120);
    JsonFree (Root);
    return;
  }

  if (Root->U.ObjectVal.Count == 0) {
    AgentStrBufAppend (Out, "(no args)");
    JsonFree (Root);
    return;
  }

  for (Idx = 0; Idx < Root->U.ObjectVal.Count; Idx++) {
    JSON_KV  *Kv = &Root->U.ObjectVal.Entries[Idx];
    if (Idx > 0) {
      AgentStrBufAppend (Out, "  |  ");
    }

    AgentStrBufAppendFmt (Out, "%a=", (Kv->Key != NULL) ? Kv->Key : "?");
    AppendCompactScalar (Out, Kv->Value, 64);
  }

  JsonFree (Root);
}

STATIC
VOID
FormatHumanSize (
  IN  UINT64        Bytes,
  OUT AGENT_STRBUF  *Out
  )
{
  if (Bytes >= 1024ULL * 1024ULL) {
    AgentStrBufAppendFmt (Out, "%luMB", Bytes / (1024ULL * 1024ULL));
  } else if (Bytes >= 1024ULL) {
    AgentStrBufAppendFmt (Out, "%luKB", Bytes / 1024ULL);
  } else {
    AgentStrBufAppendFmt (Out, "%luB", Bytes);
  }
}

STATIC
VOID
FormatDiskList (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  INT64             Total;
  CONST JSON_VALUE  *Disks;
  UINTN             Cnt;
  UINTN             Idx;

  Total = 0;
  JsonGetInt (JsonGetObjectField (Root, "total"), &Total);
  Disks = JsonGetObjectField (Root, "disks");
  Cnt   = JsonArrayLen (Disks);

  AgentStrBufAppendFmt (Out, "Total Block Devices : %ld\n", Total);
  if (Cnt == 0) {
    AgentStrBufAppend (Out, "No block devices found.");
    return;
  }

  AgentStrBufAppend (Out, "| # | Type | Size | Blk | RO | Device Path |\n");
  AgentStrBufAppend (Out, "|---|---|---|---|---|---|");

  for (Idx = 0; Idx < Cnt; Idx++) {
    CONST JSON_VALUE  *D = JsonArrayGet (Disks, Idx);
    INT64             DiskIdx = 0;
    BOOLEAN           MediaPresent = FALSE;
    BOOLEAN           LogicalPart = FALSE;
    BOOLEAN           Removable = FALSE;
    BOOLEAN           ReadOnly = FALSE;
    INT64             BlkSize = 0;
    INT64             SizeMb = 0;
    CONST CHAR8       *Dp;
    CONST CHAR8       *TypeStr;
    CHAR8             SizeBuf[24];

    JsonGetInt (JsonGetObjectField (D, "index"), &DiskIdx);
    JsonGetBool (JsonGetObjectField (D, "media_present"), &MediaPresent);
    JsonGetBool (JsonGetObjectField (D, "logical_part"), &LogicalPart);
    JsonGetBool (JsonGetObjectField (D, "removable"), &Removable);
    JsonGetBool (JsonGetObjectField (D, "read_only"), &ReadOnly);
    JsonGetInt (JsonGetObjectField (D, "block_size"), &BlkSize);
    JsonGetInt (JsonGetObjectField (D, "size_mb"), &SizeMb);
    Dp = JsonGetString (JsonGetObjectField (D, "device_path"));

    if (!MediaPresent) {
      TypeStr = "NoMedia";
    } else if (LogicalPart) {
      TypeStr = "Part";
    } else if (Removable) {
      TypeStr = "Remov";
    } else {
      TypeStr = "Disk";
    }

    if (!MediaPresent && (SizeMb == 0)) {
      AsciiSPrint (SizeBuf, sizeof (SizeBuf), "-");
    } else {
      AsciiSPrint (SizeBuf, sizeof (SizeBuf), "%ldMB", SizeMb);
    }

    AgentStrBufAppendFmt (
      Out,
      "\n| %ld | %a | %a | %ld | %a | ",
      DiskIdx,
      TypeStr,
      SizeBuf,
      BlkSize,
      ReadOnly ? "Y" : "N"
      );
    AppendSanitizedCell (Out, Dp, 42);
    AgentStrBufAppend (Out, " |");
  }
}

STATIC
VOID
FormatDiskReadLba (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  INT64        DiskIdx = 0;
  INT64        Lba = 0;
  INT64        BlkSize = 512;
  INT64        PreviewBytes = 0;
  CONST CHAR8  *Hex;
  CONST CHAR8  *Ascii;
  CONST CHAR8  *Sig;
  UINTN        HexLen;
  UINTN        AsciiLen;
  UINTN        TotalBytes;
  UINTN        ShowBytes;
  UINTN        RowOff;
  UINTN        BIdx;

  JsonGetInt (JsonGetObjectField (Root, "disk_index"), &DiskIdx);
  JsonGetInt (JsonGetObjectField (Root, "lba"), &Lba);
  JsonGetInt (JsonGetObjectField (Root, "block_size"), &BlkSize);
  JsonGetInt (JsonGetObjectField (Root, "preview_bytes"), &PreviewBytes);
  Hex   = JsonGetString (JsonGetObjectField (Root, "hex"));
  Ascii = JsonGetString (JsonGetObjectField (Root, "ascii"));
  Sig   = JsonGetString (JsonGetObjectField (Root, "sig_510"));

  AgentStrBufAppendFmt (
    Out,
    "Sector Info : Disk #%ld | LBA %ld | Block %ldB | Preview %ldB",
    DiskIdx,
    Lba,
    BlkSize,
    PreviewBytes
    );
  if ((Sig != NULL) && (*Sig != '\0')) {
    AgentStrBufAppendFmt (Out, "\nBoot Sig    : 0x%a", Sig);
  }

  if ((Hex == NULL) || (*Hex == '\0')) {
    return;
  }

  HexLen     = AsciiStrLen (Hex);
  AsciiLen   = (Ascii != NULL) ? AsciiStrLen (Ascii) : 0;
  TotalBytes = HexLen / 2;
  ShowBytes  = (TotalBytes > 64) ? 64 : TotalBytes;

  AgentStrBufAppend (Out, "\n```");
  for (RowOff = 0; RowOff < ShowBytes; RowOff += 16) {
    UINTN  RowEnd = RowOff + 16;
    if (RowEnd > ShowBytes) {
      RowEnd = ShowBytes;
    }

    AgentStrBufAppendFmt (Out, "\n%04x:", (UINT32)RowOff);
    for (BIdx = RowOff; BIdx < RowOff + 16; BIdx++) {
      if (BIdx < RowEnd) {
        AgentStrBufAppendFmt (Out, " %c%c", Hex[BIdx * 2], Hex[BIdx * 2 + 1]);
      } else {
        AgentStrBufAppend (Out, "   ");
      }
    }

    AgentStrBufAppend (Out, " |");
    for (BIdx = RowOff; BIdx < RowEnd; BIdx++) {
      CHAR8  Ch = (BIdx < AsciiLen) ? Ascii[BIdx] : '.';
      if ((Ch < 0x20) || (Ch > 0x7E)) {
        Ch = '.';
      }

      AgentStrBufAppendChar (Out, Ch);
    }

    AgentStrBufAppendChar (Out, '|');
  }

  AgentStrBufAppend (Out, "\n```");
  if (TotalBytes > ShowBytes) {
    BOOLEAN  AllZero = TRUE;
    for (BIdx = ShowBytes * 2; BIdx < HexLen; BIdx++) {
      if (Hex[BIdx] != '0') {
        AllZero = FALSE;
        break;
      }
    }

    AgentStrBufAppendFmt (
      Out,
      "\n... (+%u bytes %a; use /raw for full hex)",
      (UINT32)(TotalBytes - ShowBytes),
      AllZero ? "all-zero" : "omitted"
      );
  }
}

STATIC
VOID
FormatFsList (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  CONST CHAR8       *Path;
  CONST JSON_VALUE  *Entries;
  UINTN             Cnt;
  UINTN             Idx;

  Path    = JsonGetString (JsonGetObjectField (Root, "path"));
  Entries = JsonGetObjectField (Root, "entries");
  Cnt     = JsonArrayLen (Entries);

  AgentStrBufAppendFmt (Out, "Path : %a (%u entries)\n", (Path != NULL) ? Path : "\\", (UINT32)Cnt);
  if (Cnt == 0) {
    AgentStrBufAppend (Out, "(empty directory)");
    return;
  }

  AgentStrBufAppend (Out, "| Name | Type | Size |\n");
  AgentStrBufAppend (Out, "|---|---|---|");

  for (Idx = 0; Idx < Cnt; Idx++) {
    CONST JSON_VALUE  *E = JsonArrayGet (Entries, Idx);
    CONST CHAR8       *Name = JsonGetString (JsonGetObjectField (E, "name"));
    INT64             Size = 0;
    BOOLEAN           IsDir = FALSE;

    JsonGetInt (JsonGetObjectField (E, "size"), &Size);
    JsonGetBool (JsonGetObjectField (E, "dir"), &IsDir);

    AgentStrBufAppend (Out, "\n| ");
    AppendSanitizedCell (Out, Name, 36);
    AgentStrBufAppendFmt (Out, " | %a | ", IsDir ? "<DIR>" : "FILE");
    if (IsDir) {
      AgentStrBufAppend (Out, "-");
    } else {
      FormatHumanSize ((Size > 0) ? (UINT64)Size : 0, Out);
    }

    AgentStrBufAppend (Out, " |");
  }
}

STATIC
VOID
FormatPciScan (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  INT64             Total = 0;
  CONST JSON_VALUE  *Devices;
  UINTN             Cnt;
  UINTN             Limit;
  UINTN             Idx;

  JsonGetInt (JsonGetObjectField (Root, "total"), &Total);
  Devices = JsonGetObjectField (Root, "devices");
  Cnt     = JsonArrayLen (Devices);
  Limit   = (Cnt > 20) ? 20 : Cnt;

  AgentStrBufAppendFmt (Out, "PCI Devices : %ld\n", Total);
  if (Cnt == 0) {
    AgentStrBufAppend (Out, "No PCI devices found.");
    return;
  }

  AgentStrBufAppend (Out, "| BDF | VID:DID | Class | Type |\n");
  AgentStrBufAppend (Out, "|---|---|---|---|");

  for (Idx = 0; Idx < Limit; Idx++) {
    CONST JSON_VALUE  *D = JsonArrayGet (Devices, Idx);
    CONST CHAR8       *Bdf = JsonGetString (JsonGetObjectField (D, "bdf"));
    CONST CHAR8       *Vid = JsonGetString (JsonGetObjectField (D, "vid"));
    CONST CHAR8       *Did = JsonGetString (JsonGetObjectField (D, "did"));
    CONST CHAR8       *Cls = JsonGetString (JsonGetObjectField (D, "class"));
    CONST CHAR8       *Typ = JsonGetString (JsonGetObjectField (D, "type"));

    AgentStrBufAppend (Out, "\n| ");
    AppendSanitizedCell (Out, Bdf, 16);
    AgentStrBufAppend (Out, " | ");
    AppendSanitizedCell (Out, Vid, 10);
    AgentStrBufAppendChar (Out, ':');
    AppendSanitizedCell (Out, Did, 10);
    AgentStrBufAppend (Out, " | ");
    AppendSanitizedCell (Out, Cls, 10);
    AgentStrBufAppend (Out, " | ");
    AppendSanitizedCell (Out, Typ, 20);
    AgentStrBufAppend (Out, " |");
  }

  if (Cnt > Limit) {
    AgentStrBufAppendFmt (Out, "\n... (+%u more devices; use /raw for full list)", (UINT32)(Cnt - Limit));
  }
}

STATIC
VOID
FormatUsbList (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  INT64             CtrlCnt = 0;
  INT64             TotalIf = 0;
  INT64             Matched = 0;
  CONST JSON_VALUE  *Ctrls;
  CONST JSON_VALUE  *Devices;
  UINTN             Idx;
  UINTN             Cnt;
  UINTN             Limit;

  JsonGetInt (JsonGetObjectField (Root, "controller_count"), &CtrlCnt);
  JsonGetInt (JsonGetObjectField (Root, "total_interfaces"), &TotalIf);
  JsonGetInt (JsonGetObjectField (Root, "matched_interfaces"), &Matched);
  Ctrls   = JsonGetObjectField (Root, "controllers");
  Devices = JsonGetObjectField (Root, "devices");

  AgentStrBufAppendFmt (Out, "USB Controllers : %ld\n", CtrlCnt);
  for (Idx = 0; Idx < JsonArrayLen (Ctrls); Idx++) {
    CONST JSON_VALUE  *C = JsonArrayGet (Ctrls, Idx);
    AgentStrBufAppendFmt (
      Out,
      "- %a %a (%a:%a) BAR0=%a\n",
      JsonGetString (JsonGetObjectField (C, "type")) != NULL ? JsonGetString (JsonGetObjectField (C, "type")) : "USB",
      JsonGetString (JsonGetObjectField (C, "bdf")) != NULL ? JsonGetString (JsonGetObjectField (C, "bdf")) : "?",
      JsonGetString (JsonGetObjectField (C, "vid")) != NULL ? JsonGetString (JsonGetObjectField (C, "vid")) : "?",
      JsonGetString (JsonGetObjectField (C, "did")) != NULL ? JsonGetString (JsonGetObjectField (C, "did")) : "?",
      JsonGetString (JsonGetObjectField (C, "bar0")) != NULL ? JsonGetString (JsonGetObjectField (C, "bar0")) : "0x0"
      );
  }

  Cnt = JsonArrayLen (Devices);
  AgentStrBufAppendFmt (Out, "USB Interfaces  : %ld/%ld\n", Matched, TotalIf);
  if (Cnt == 0) {
    AgentStrBufAppend (Out, "No matching USB interfaces found.");
    return;
  }

  Limit = (Cnt > 24) ? 24 : Cnt;
  AgentStrBufAppend (Out, "| Port(1/0) | Chain | VID:PID | Class | If | Ep | Drv |\n");
  AgentStrBufAppend (Out, "|---|---|---|---|---|---|---|");

  for (Idx = 0; Idx < Limit; Idx++) {
    CONST JSON_VALUE  *D = JsonArrayGet (Devices, Idx);
    INT64             P1 = 0, P0 = -1, IfNum = 0, Ep = 0, Drv = 0;
    JsonGetInt (JsonGetObjectField (D, "root_port_1based"), &P1);
    JsonGetInt (JsonGetObjectField (D, "root_port_0based"), &P0);
    JsonGetInt (JsonGetObjectField (D, "if_num"), &IfNum);
    JsonGetInt (JsonGetObjectField (D, "endpoints"), &Ep);
    JsonGetInt (JsonGetObjectField (D, "driver_bound"), &Drv);

    AgentStrBufAppendFmt (Out, "\n| %ld/%ld | ", P1, P0);
    AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (D, "port_chain")), 24);
    AgentStrBufAppend (Out, " | ");
    AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (D, "vid")), 8);
    AgentStrBufAppendChar (Out, ':');
    AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (D, "pid")), 8);
    AgentStrBufAppend (Out, " | ");
    AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (D, "class_name")), 16);
    AgentStrBufAppendFmt (Out, " | %ld | %ld | %ld |", IfNum, Ep, Drv);
  }

  if (Cnt > Limit) {
    AgentStrBufAppendFmt (Out, "\n... (+%u more interfaces; use /raw for full list)", (UINT32)(Cnt - Limit));
  }
}

STATIC
VOID
FormatNvramList (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  CONST JSON_VALUE  *Vars;
  UINTN             Cnt;
  UINTN             Limit;
  UINTN             Idx;

  Vars  = JsonGetObjectField (Root, "variables");
  Cnt   = JsonArrayLen (Vars);
  Limit = (Cnt > 24) ? 24 : Cnt;

  AgentStrBufAppendFmt (Out, "NVRAM Variables : %u\n", (UINT32)Cnt);
  if (Cnt == 0) {
    AgentStrBufAppend (Out, "No variables matched.");
    return;
  }

  AgentStrBufAppend (Out, "| Variable | Size | Attr |\n");
  AgentStrBufAppend (Out, "|---|---|---|");

  for (Idx = 0; Idx < Limit; Idx++) {
    CONST JSON_VALUE  *V = JsonArrayGet (Vars, Idx);
    CONST CHAR8       *Name = JsonGetString (JsonGetObjectField (V, "name"));
    INT64             Size = 0;
    CONST CHAR8       *Attr = JsonGetString (JsonGetObjectField (V, "attr"));

    JsonGetInt (JsonGetObjectField (V, "size"), &Size);
    AgentStrBufAppend (Out, "\n| ");
    AppendSanitizedCell (Out, Name, 32);
    AgentStrBufAppendFmt (Out, " | %ldB | ", Size);
    AppendSanitizedCell (Out, Attr, 12);
    AgentStrBufAppend (Out, " |");
  }

  if (Cnt > Limit) {
    AgentStrBufAppendFmt (Out, "\n... (+%u more variables; use /raw for full list)", (UINT32)(Cnt - Limit));
  }
}

STATIC
VOID
FormatAcpiList (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  INT64             Rev = 0;
  CONST JSON_VALUE  *Tables;
  UINTN             Cnt;
  UINTN             Idx;

  JsonGetInt (JsonGetObjectField (Root, "acpi_revision"), &Rev);
  Tables = JsonGetObjectField (Root, "tables");
  Cnt    = JsonArrayLen (Tables);

  AgentStrBufAppendFmt (Out, "ACPI Rev : %ld (%u tables)\nTables   : ", Rev, (UINT32)Cnt);
  for (Idx = 0; Idx < Cnt; Idx++) {
    CONST JSON_VALUE  *T = JsonArrayGet (Tables, Idx);
    CONST CHAR8       *Sig = JsonGetString (JsonGetObjectField (T, "sig"));
    INT64             Len = 0;

    JsonGetInt (JsonGetObjectField (T, "len"), &Len);
    if (Idx > 0) {
      AgentStrBufAppend (Out, ", ");
    }

    AgentStrBufAppendFmt (Out, "%a(%ld)", (Sig != NULL) ? Sig : "?", Len);
  }
}

STATIC
VOID
FormatNetStatus (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  CONST JSON_VALUE  *Ifs;
  UINTN             Cnt;
  UINTN             Idx;

  Ifs = JsonGetObjectField (Root, "interfaces");
  Cnt = JsonArrayLen (Ifs);
  if (Cnt == 0) {
    AgentStrBufAppend (Out, "Interfaces : none detected");
    return;
  }

  for (Idx = 0; Idx < Cnt; Idx++) {
    CONST JSON_VALUE  *N = JsonArrayGet (Ifs, Idx);
    INT64             NicIdx = (INT64)Idx;
    CONST CHAR8       *Mac = JsonGetString (JsonGetObjectField (N, "mac"));
    BOOLEAN           MediaPresent = FALSE;
    CONST CHAR8       *Policy = JsonGetString (JsonGetObjectField (N, "policy"));
    CONST CHAR8       *Ipv4 = JsonGetString (JsonGetObjectField (N, "ipv4"));
    CONST CHAR8       *Dns = JsonGetString (JsonGetObjectField (N, "dns"));

    JsonGetInt (JsonGetObjectField (N, "index"), &NicIdx);
    JsonGetBool (JsonGetObjectField (N, "media_present"), &MediaPresent);

    if (Idx > 0) {
      AgentStrBufAppendChar (Out, '\n');
    }

    AgentStrBufAppendFmt (
      Out,
      "NIC #%ld : %a | %a | %a | IP %a | DNS %a",
      NicIdx,
      (Mac != NULL) ? Mac : "-",
      MediaPresent ? "LINK UP" : "NO LINK",
      (Policy != NULL) ? Policy : "-",
      (Ipv4 != NULL) ? Ipv4 : "0.0.0.0",
      (Dns != NULL) ? Dns : "-"
      );
  }
}

STATIC
VOID
FormatLuaExec (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  CONST CHAR8  *Status    = JsonGetString (JsonGetObjectField (Root, "status"));
  CONST CHAR8  *Output    = JsonGetString (JsonGetObjectField (Root, "output"));
  CONST CHAR8  *ErrMsg    = JsonGetString (JsonGetObjectField (Root, "error"));
  CONST JSON_VALUE *Res   = JsonGetObjectField (Root, "result");
  BOOLEAN      Ro         = FALSE;
  BOOLEAN      Trunc      = FALSE;
  INT64        ElapsedMs  = 0;
  INT64        MemPeakKb  = 0;
  INT64        Mutations  = 0;

  JsonGetBool (JsonGetObjectField (Root, "read_only"), &Ro);
  JsonGetBool (JsonGetObjectField (Root, "truncated"), &Trunc);
  JsonGetInt (JsonGetObjectField (Root, "elapsed_ms"), &ElapsedMs);
  JsonGetInt (JsonGetObjectField (Root, "mem_peak_kb"), &MemPeakKb);
  JsonGetInt (JsonGetObjectField (Root, "mutations"), &Mutations);

  AgentStrBufAppendFmt (
    Out,
    "Lua 5.4 [%a]  : %a \xC2\xB7 %ld ms \xC2\xB7 %ld KB \xC2\xB7 %ld mut",
    Ro ? "RO" : "RW",
    (Status != NULL) ? Status : "?",
    ElapsedMs,
    MemPeakKb,
    Mutations
    );
  if ((Output != NULL) && (*Output != '\0')) {
    AgentStrBufAppendFmt (Out, "\n```\n%a\n```", Output);
  }

  if ((Res != NULL) && (Res->Type != JSON_NULL)) {
    AgentStrBufAppend (Out, "\nResult         : ");
    JsonSerialize (Res, Out);
  }

  if ((ErrMsg != NULL) && (*ErrMsg != '\0')) {
    AgentStrBufAppendFmt (Out, "\nError          : %a", ErrMsg);
  }

  if (Trunc) {
    AgentStrBufAppend (Out, "\nNote           : Output truncated at 64KB limit");
  }
}

STATIC
VOID
FormatGenericObject (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  UINTN  Idx;

  for (Idx = 0; Idx < Root->U.ObjectVal.Count; Idx++) {
    JSON_KV      *Kv = &Root->U.ObjectVal.Entries[Idx];
    CONST CHAR8  *Key = (Kv->Key != NULL) ? Kv->Key : "?";
    UINTN        KeyLen = AsciiStrLen (Key);
    UINTN        Pad;

    if (Idx > 0) {
      AgentStrBufAppendChar (Out, '\n');
    }

    if ((AgentAsciiStriCmp (Key, "content") == 0) &&
        (Kv->Value != NULL) &&
        (Kv->Value->Type == JSON_STRING) &&
        (Kv->Value->U.StrVal != NULL))
    {
      UINTN  CLen = AsciiStrLen (Kv->Value->U.StrVal);
      UINTN  Show = (CLen > 400) ? 400 : CLen;
      AgentStrBufAppend (Out, "Content :\n```\n");
      AgentStrBufAppendLen (Out, Kv->Value->U.StrVal, Show);
      if (CLen > Show) {
        AgentStrBufAppendFmt (Out, "\n... (+%u chars)", (UINT32)(CLen - Show));
      }

      AgentStrBufAppend (Out, "\n```");
      continue;
    }

    AgentStrBufAppend (Out, Key);
    if (KeyLen < 14) {
      for (Pad = KeyLen; Pad < 14; Pad++) {
        AgentStrBufAppendChar (Out, ' ');
      }
    }

    AgentStrBufAppend (Out, " : ");
    AppendCompactScalar (Out, Kv->Value, 140);
  }
}

STATIC
VOID
FormatHiiList (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  CONST JSON_VALUE  *Formsets  = JsonGetObjectField (Root, "formsets");
  CONST JSON_VALUE  *Questions = JsonGetObjectField (Root, "questions");
  INT64             PkgCnt     = 0;
  UINTN             Idx;

  JsonGetInt (JsonGetObjectField (Root, "package_count"), &PkgCnt);
  AgentStrBufAppendFmt (Out, "HII Form Packages: %ld (formsets=%u, questions=%u)\n", PkgCnt, (UINT32)JsonArrayLen (Formsets), (UINT32)JsonArrayLen (Questions));
  if (JsonArrayLen (Formsets) > 0) {
    AgentStrBufAppend (Out, "| Pkg | FormSet | GUID |\n|---|---|---|\n");
    for (Idx = 0; Idx < JsonArrayLen (Formsets); Idx++) {
      CONST JSON_VALUE  *F = JsonArrayGet (Formsets, Idx);
      INT64  P = 0;
      JsonGetInt (JsonGetObjectField (F, "pkg"), &P);
      AgentStrBufAppendFmt (Out, "| %ld | ", P);
      AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (F, "title")), 28);
      AgentStrBufAppend (Out, " | ");
      AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (F, "guid")), 38);
      AgentStrBufAppend (Out, " |\n");
    }
  }

  if (JsonArrayLen (Questions) > 0) {
    AgentStrBufAppend (Out, "| Kind | Prompt | VarStore | Off | W |\n|---|---|---|---|---|\n");
    for (Idx = 0; Idx < JsonArrayLen (Questions); Idx++) {
      CONST JSON_VALUE  *Q = JsonArrayGet (Questions, Idx);
      INT64  W = 0;
      JsonGetInt (JsonGetObjectField (Q, "width"), &W);
      AgentStrBufAppend (Out, "| ");
      AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (Q, "kind")), 8);
      AgentStrBufAppend (Out, " | ");
      AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (Q, "prompt")), 28);
      AgentStrBufAppend (Out, " | ");
      AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (Q, "varstore")), 18);
      AgentStrBufAppend (Out, " | ");
      AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (Q, "offset")), 8);
      AgentStrBufAppendFmt (Out, " | %ld |\n", W);
    }
  }
}

STATIC
VOID
FormatBootList (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  CONST JSON_VALUE  *Entries = JsonGetObjectField (Root, "entries");
  CONST CHAR8       *Cur     = JsonGetString (JsonGetObjectField (Root, "boot_current"));
  CONST CHAR8       *Next    = JsonGetString (JsonGetObjectField (Root, "boot_next"));
  UINTN             Idx;

  AgentStrBufAppendFmt (Out, "BootCurrent: %a | BootNext: %a\n", (Cur != NULL) ? Cur : "-", (Next != NULL) ? Next : "-");
  if (JsonArrayLen (Entries) > 0) {
    AgentStrBufAppend (Out, "| ID | Active | Order | Description | Path |\n|---|---|---|---|---|\n");
    for (Idx = 0; Idx < JsonArrayLen (Entries); Idx++) {
      CONST JSON_VALUE  *E = JsonArrayGet (Entries, Idx);
      BOOLEAN  Act = FALSE;
      BOOLEAN  InO = FALSE;
      JsonGetBool (JsonGetObjectField (E, "active"), &Act);
      JsonGetBool (JsonGetObjectField (E, "in_order"), &InO);
      AgentStrBufAppend (Out, "| ");
      AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (E, "id")), 6);
      AgentStrBufAppendFmt (Out, " | %a | %a | ", Act ? "Y" : "N", InO ? "Y" : "N");
      AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (E, "description")), 24);
      AgentStrBufAppend (Out, " | ");
      AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (E, "device_path")), 36);
      AgentStrBufAppend (Out, " |\n");
    }
  }
}

STATIC
VOID
FormatStorageSmart (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  CONST JSON_VALUE  *Nvme = JsonGetObjectField (Root, "nvme");
  CONST JSON_VALUE  *Ata  = JsonGetObjectField (Root, "ata");
  UINTN             Idx;

  AgentStrBufAppendFmt (Out, "Storage SMART: NVMe=%u, ATA=%u\n", (UINT32)JsonArrayLen (Nvme), (UINT32)JsonArrayLen (Ata));
  for (Idx = 0; Idx < JsonArrayLen (Nvme); Idx++) {
    CONST JSON_VALUE  *D = JsonArrayGet (Nvme, Idx);
    INT64  Temp = 0, Spare = 0, Used = 0, Poh = 0, Errs = 0;
    JsonGetInt (JsonGetObjectField (D, "temp_c"), &Temp);
    JsonGetInt (JsonGetObjectField (D, "avail_spare_pct"), &Spare);
    JsonGetInt (JsonGetObjectField (D, "used_pct"), &Used);
    JsonGetInt (JsonGetObjectField (D, "power_on_hours"), &Poh);
    JsonGetInt (JsonGetObjectField (D, "media_errors"), &Errs);
    AgentStrBufAppendFmt (
      Out,
      "- NVMe: %a (FW %a) | Temp=%ldC | Spare=%ld%% | Used=%ld%% | POH=%ld | Err=%ld\n",
      JsonGetString (JsonGetObjectField (D, "model")) ? JsonGetString (JsonGetObjectField (D, "model")) : "?",
      JsonGetString (JsonGetObjectField (D, "fw")) ? JsonGetString (JsonGetObjectField (D, "fw")) : "-",
      Temp, Spare, Used, Poh, Errs
      );
  }

  for (Idx = 0; Idx < JsonArrayLen (Ata); Idx++) {
    CONST JSON_VALUE  *D = JsonArrayGet (Ata, Idx);
    AgentStrBufAppendFmt (
      Out,
      "- ATA: %a (FW %a, SN %a)\n",
      JsonGetString (JsonGetObjectField (D, "model")) ? JsonGetString (JsonGetObjectField (D, "model")) : "?",
      JsonGetString (JsonGetObjectField (D, "fw")) ? JsonGetString (JsonGetObjectField (D, "fw")) : "-",
      JsonGetString (JsonGetObjectField (D, "serial")) ? JsonGetString (JsonGetObjectField (D, "serial")) : "-"
      );
  }
}

STATIC
VOID
FormatPlanUpdate (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  CONST JSON_VALUE  *Items = JsonGetObjectField (Root, "items");
  UINTN             Idx;

  AgentStrBufAppendFmt (Out, "Plan (%u items):\n", (UINT32)JsonArrayLen (Items));
  for (Idx = 0; Idx < JsonArrayLen (Items); Idx++) {
    CONST JSON_VALUE  *It = JsonArrayGet (Items, Idx);
    CONST CHAR8       *St = JsonGetString (JsonGetObjectField (It, "status"));
    CONST CHAR8       *Mark = "[ ]";
    if ((St != NULL) && (AgentAsciiStriCmp (St, "done") == 0)) {
      Mark = "[x]";
    } else if ((St != NULL) && (AgentAsciiStriCmp (St, "in_progress") == 0)) {
      Mark = "[~]";
    } else if ((St != NULL) && (AgentAsciiStriCmp (St, "failed") == 0)) {
      Mark = "[!]";
    }

    AgentStrBufAppendFmt (
      Out,
      "%u. %a %a\n",
      (UINT32)(Idx + 1U),
      Mark,
      JsonGetString (JsonGetObjectField (It, "title")) ? JsonGetString (JsonGetObjectField (It, "title")) : ""
      );
  }
}

STATIC
VOID
FormatFsVolumes (
  IN  CONST JSON_VALUE  *Root,
  OUT AGENT_STRBUF      *Out
  )
{
  CONST JSON_VALUE  *Vols = JsonGetObjectField (Root, "volumes");
  UINTN             Idx;

  AgentStrBufAppendFmt (Out, "Filesystem Volumes (%u):\n| Vol | Label | TotalMB | FreeMB | Device Path |\n|---|---|---|---|---|\n", (UINT32)JsonArrayLen (Vols));
  for (Idx = 0; Idx < JsonArrayLen (Vols); Idx++) {
    CONST JSON_VALUE  *V = JsonArrayGet (Vols, Idx);
    INT64  Tot = 0, Free = 0;
    JsonGetInt (JsonGetObjectField (V, "total_mb"), &Tot);
    JsonGetInt (JsonGetObjectField (V, "free_mb"), &Free);
    AgentStrBufAppend (Out, "| ");
    AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (V, "name")), 6);
    AgentStrBufAppend (Out, " | ");
    AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (V, "label")), 16);
    AgentStrBufAppendFmt (Out, " | %ld | %ld | ", Tot, Free);
    AppendSanitizedCell (Out, JsonGetString (JsonGetObjectField (V, "device_path")), 36);
    AgentStrBufAppend (Out, " |\n");
  }
}

VOID
AgentFormatToolResultPretty (
  IN  CONST CHAR8   *ToolName,
  IN  CONST CHAR8   *RawJson,
  OUT AGENT_STRBUF  *Out
  )
{
  JSON_VALUE        *Root;
  CONST JSON_VALUE  *ErrField;

  if (Out == NULL) {
    return;
  }

  if ((RawJson == NULL) || (*RawJson == '\0')) {
    AgentStrBufAppend (Out, "(empty result)");
    return;
  }

  Root = NULL;
  if (EFI_ERROR (JsonParse (RawJson, AsciiStrLen (RawJson), &Root)) || (Root == NULL)) {
    AgentStrBufAppend (Out, RawJson);
    return;
  }

  if (Root->Type != JSON_OBJECT) {
    AppendCompactScalar (Out, Root, 200);
    JsonFree (Root);
    return;
  }

  ErrField = JsonGetObjectField (Root, "error");
  if (ErrField != NULL) {
    AgentStrBufAppend (Out, "Error          : ");
    AppendCompactScalar (Out, ErrField, 200);
    JsonFree (Root);
    return;
  }

  if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "disk_list") == 0)) {
    FormatDiskList (Root, Out);
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "disk_read_lba") == 0)) {
    FormatDiskReadLba (Root, Out);
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "fs_list") == 0)) {
    if (JsonGetObjectField (Root, "volumes") != NULL) {
      FormatFsVolumes (Root, Out);
    } else {
      FormatFsList (Root, Out);
    }
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "pci_scan") == 0)) {
    FormatPciScan (Root, Out);
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "usb_list") == 0)) {
    FormatUsbList (Root, Out);
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "nvram_list") == 0)) {
    FormatNvramList (Root, Out);
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "acpi_list") == 0)) {
    FormatAcpiList (Root, Out);
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "net_status") == 0)) {
    FormatNetStatus (Root, Out);
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "lua_exec") == 0)) {
    FormatLuaExec (Root, Out);
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "hii_list") == 0)) {
    FormatHiiList (Root, Out);
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "boot_list") == 0)) {
    FormatBootList (Root, Out);
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "storage_smart") == 0)) {
    FormatStorageSmart (Root, Out);
  } else if ((ToolName != NULL) && (AgentAsciiStriCmp (ToolName, "plan_update") == 0)) {
    FormatPlanUpdate (Root, Out);
  } else {
    FormatGenericObject (Root, Out);
  }

  JsonFree (Root);
}
