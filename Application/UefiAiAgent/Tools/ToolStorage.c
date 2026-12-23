/** @file
  Block I/O disk enumeration and raw LBA sector read tools.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePathToText.h>
#include <Protocol/NvmExpressPassthru.h>
#include <Protocol/AtaPassThru.h>
#include <IndustryStandard/Nvme.h>
#include <IndustryStandard/Atapi.h>
#include <Library/DevicePathLib.h>

EFI_STATUS
EFIAPI
ToolExecDiskList (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  EFI_STATUS                       Status;
  EFI_HANDLE                       *Handles;
  UINTN                            Count;
  UINTN                            Idx;
  EFI_BLOCK_IO_PROTOCOL            *BlockIo;
  EFI_DEVICE_PATH_PROTOCOL         *DevPath;
  EFI_DEVICE_PATH_TO_TEXT_PROTOCOL *DpToText;
  UINTN                            Printed;

  (VOID)Args;
  DpToText = NULL;
  gBS->LocateProtocol (&gEfiDevicePathToTextProtocolGuid, NULL, (VOID **)&DpToText);

  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Count == 0)) {
    return AgentStrBufAppend (ResultJson, "{\"total\":0,\"disks\":[]}");
  }

  AgentStrBufAppendFmt (ResultJson, "{\"total\":%u,\"disks\":[", (UINT32)Count);
  Printed = 0;

  for (Idx = 0; (Idx < Count) && (Printed < 32); Idx++) {
    UINT64  SizeMb;
    CHAR8   *DpUtf8;

    Status = gBS->HandleProtocol (Handles[Idx], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
    if (EFI_ERROR (Status) || (BlockIo == NULL) || (BlockIo->Media == NULL)) {
      continue;
    }

    if (Printed > 0) {
      AgentStrBufAppendChar (ResultJson, ',');
    }

    Printed++;
    SizeMb = 0;
    if (BlockIo->Media->MediaPresent && (BlockIo->Media->BlockSize > 0)) {
      SizeMb = ((BlockIo->Media->LastBlock + 1) * (UINT64)BlockIo->Media->BlockSize) / (1024ULL * 1024ULL);
    }

    AgentStrBufAppendFmt (
      ResultJson,
      "{\"index\":%u,\"media_present\":%a,\"logical_part\":%a,\"removable\":%a,"
      "\"read_only\":%a,\"block_size\":%u,\"last_block\":%lu,\"size_mb\":%lu",
      (UINT32)Idx,
      BlockIo->Media->MediaPresent ? "true" : "false",
      BlockIo->Media->LogicalPartition ? "true" : "false",
      BlockIo->Media->RemovableMedia ? "true" : "false",
      BlockIo->Media->ReadOnly ? "true" : "false",
      BlockIo->Media->BlockSize,
      BlockIo->Media->LastBlock,
      SizeMb
      );

    DpUtf8 = NULL;
    if ((DpToText != NULL) &&
        !EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiDevicePathProtocolGuid, (VOID **)&DevPath)) &&
        (DevPath != NULL))
    {
      CHAR16  *DpUcs2 = DpToText->ConvertDevicePathToText (DevPath, TRUE, TRUE);
      if (DpUcs2 != NULL) {
        AgentUcs2ToUtf8 (DpUcs2, &DpUtf8);
        FreePool (DpUcs2);
      }
    }

    AgentStrBufAppend (ResultJson, ",\"device_path\":");
    JsonEscapeAppend (ResultJson, (DpUtf8 != NULL) ? DpUtf8 : "");
    AgentStrBufAppendChar (ResultJson, '}');
    if (DpUtf8 != NULL) {
      FreePool (DpUtf8);
    }
  }

  FreePool (Handles);
  AgentStrBufAppend (ResultJson, "]}");
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecDiskReadLba (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  UINT64                 DiskIndex;
  UINT64                 Lba;
  UINT64                 PreviewBytes;
  EFI_STATUS             Status;
  EFI_HANDLE             *Handles;
  UINTN                  Count;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  UINTN                  BlockSize;
  UINT8                  *SectorBuf;
  UINTN                  ShowLen;
  UINTN                  Idx;
  UINT8                  AsciiBuf[257];

  if (!AgentToolGetUint64 (Args, "disk_index", &DiskIndex)) {
    DiskIndex = 0;
  }

  if (!AgentToolGetUint64 (Args, "lba", &Lba)) {
    Lba = 0;
  }

  PreviewBytes = 128;
  AgentToolGetUint64 (Args, "preview_bytes", &PreviewBytes);
  if ((PreviewBytes == 0) || (PreviewBytes > 256)) {
    PreviewBytes = 256;
  }

  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL) || (DiskIndex >= Count)) {
    if (Handles != NULL) {
      FreePool (Handles);
    }

    return AgentStrBufAppend (ResultJson, "{\"error\":\"Invalid disk_index\"}");
  }

  Status = gBS->HandleProtocol (Handles[(UINTN)DiskIndex], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
  FreePool (Handles);
  if (EFI_ERROR (Status) || (BlockIo == NULL) || (BlockIo->Media == NULL) || !BlockIo->Media->MediaPresent) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Media not present on disk\"}");
  }

  BlockSize = BlockIo->Media->BlockSize;
  if ((BlockSize == 0) || (BlockSize > 65536) || (Lba > BlockIo->Media->LastBlock)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"LBA out of range or unsupported block size\"}");
  }

  SectorBuf = AllocateZeroPool (BlockSize);
  if (SectorBuf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, (EFI_LBA)Lba, BlockSize, SectorBuf);
  if (EFI_ERROR (Status)) {
    FreePool (SectorBuf);
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"ReadBlocks failed: %r\"}", Status);
  }

  ShowLen = ((UINTN)PreviewBytes > BlockSize) ? BlockSize : (UINTN)PreviewBytes;
  AgentStrBufAppendFmt (
    ResultJson,
    "{\"disk_index\":%u,\"lba\":%lu,\"block_size\":%u,\"preview_bytes\":%u,\"hex\":\"",
    (UINT32)DiskIndex,
    Lba,
    (UINT32)BlockSize,
    (UINT32)ShowLen
    );

  for (Idx = 0; Idx < ShowLen; Idx++) {
    AgentStrBufAppendFmt (ResultJson, "%02X", SectorBuf[Idx]);
    AsciiBuf[Idx] = ((SectorBuf[Idx] >= 0x20) && (SectorBuf[Idx] <= 0x7E)) ? SectorBuf[Idx] : '.';
  }

  AsciiBuf[ShowLen] = '\0';
  AgentStrBufAppend (ResultJson, "\",\"ascii\":");
  JsonEscapeAppend (ResultJson, (CONST CHAR8 *)AsciiBuf);

  if (BlockSize >= 512) {
    AgentStrBufAppendFmt (ResultJson, ",\"sig_510\":\"%02X%02X\"", SectorBuf[510], SectorBuf[511]);
  }

  AgentStrBufAppendChar (ResultJson, '}');
  FreePool (SectorBuf);
  return EFI_SUCCESS;
}

STATIC
VOID
CopyTrimmedAsciiField (
  OUT CHAR8        *Dst,
  IN  UINTN        DstSize,
  IN  CONST UINT8  *Src,
  IN  UINTN        SrcLen
  )
{
  UINTN  Start = 0;
  UINTN  End   = SrcLen;
  UINTN  CopyLen;

  if ((Dst == NULL) || (DstSize == 0)) {
    return;
  }

  while ((Start < End) && ((Src[Start] == ' ') || (Src[Start] == 0))) {
    Start++;
  }

  while ((End > Start) && ((Src[End - 1] == ' ') || (Src[End - 1] == 0))) {
    End--;
  }

  CopyLen = End - Start;
  if (CopyLen >= DstSize) {
    CopyLen = DstSize - 1;
  }

  if (CopyLen > 0) {
    UINTN  I;
    for (I = 0; I < CopyLen; I++) {
      UINT8  C = Src[Start + I];
      Dst[I] = ((C >= 0x20) && (C <= 0x7E)) ? (CHAR8)C : ' ';
    }
  }

  Dst[CopyLen] = '\0';
}

STATIC
VOID
SwapAtaString (
  OUT CHAR8        *Dst,
  IN  UINTN        DstSize,
  IN  CONST UINT8  *Src,
  IN  UINTN        SrcBytes
  )
{
  UINT8  Swapped[48];
  UINTN  Idx;

  if (SrcBytes > sizeof (Swapped)) {
    SrcBytes = sizeof (Swapped);
  }

  for (Idx = 0; Idx + 1 < SrcBytes; Idx += 2) {
    Swapped[Idx]     = Src[Idx + 1];
    Swapped[Idx + 1] = Src[Idx];
  }

  CopyTrimmedAsciiField (Dst, DstSize, Swapped, SrcBytes);
}

STATIC
UINT64
ReadLeUint64From16 (
  IN CONST UINT8  Bytes[16]
  )
{
  UINT64  Val = 0;
  CopyMem (&Val, Bytes, sizeof (Val));
  return Val;
}

STATIC
VOID *
AllocAlignedBuf (
  IN  UINTN  Size,
  IN  UINTN  IoAlign,
  OUT VOID   **OutRaw
  )
{
  UINTN  Align = (IoAlign > 1) ? IoAlign : 1;
  UINT8  *Raw;
  UINTN  Addr;

  *OutRaw = NULL;
  Raw     = AllocateZeroPool (Size + Align);
  if (Raw == NULL) {
    return NULL;
  }

  *OutRaw = Raw;
  Addr    = ((UINTN)Raw + (Align - 1U)) & ~(Align - 1U);
  return (VOID *)Addr;
}

EFI_STATUS
EFIAPI
ToolExecStorageSmart (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       Idx;
  UINTN       NvmeOut  = 0;
  UINTN       AtaOut   = 0;

  (VOID)Args;
  AgentStrBufAppend (ResultJson, "{\"nvme\":[");

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiNvmExpressPassThruProtocolGuid, NULL, &Count, &Handles)) &&
      (Handles != NULL))
  {
    for (Idx = 0; Idx < Count; Idx++) {
      EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL       *NvmePt = NULL;
      EFI_NVM_EXPRESS_PASS_THRU_COMMAND_PACKET Pkt;
      EFI_NVM_EXPRESS_COMMAND                  Cmd;
      EFI_NVM_EXPRESS_COMPLETION               Cpl;
      VOID                                     *RawBuf = NULL;
      UINT8                                    *AlignedBuf;
      EFI_STATUS                               St;
      CHAR8                                    Model[44];
      CHAR8                                    Serial[24];
      CHAR8                                    Fw[12];

      if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiNvmExpressPassThruProtocolGuid, (VOID **)&NvmePt)) ||
          (NvmePt == NULL) || (NvmePt->Mode == NULL))
      {
        continue;
      }

      AlignedBuf = AllocAlignedBuf (4096, NvmePt->Mode->IoAlign, &RawBuf);
      if (AlignedBuf == NULL) {
        continue;
      }

      ZeroMem (&Pkt, sizeof (Pkt));
      ZeroMem (&Cmd, sizeof (Cmd));
      ZeroMem (&Cpl, sizeof (Cpl));
      Cmd.Cdw0.Opcode    = NVME_ADMIN_IDENTIFY_CMD;
      Cmd.Nsid           = 0;
      Cmd.Cdw10          = 1; // Identify Controller
      Pkt.CommandTimeout = 50000000ULL;
      Pkt.TransferBuffer = AlignedBuf;
      Pkt.TransferLength = 4096;
      Pkt.QueueType      = NVME_ADMIN_QUEUE;
      Pkt.NvmeCmd        = &Cmd;
      Pkt.NvmeCompletion = &Cpl;

      St = NvmePt->PassThru (NvmePt, 0, &Pkt, NULL);
      if (!EFI_ERROR (St)) {
        NVME_ADMIN_CONTROLLER_DATA  *Ctrl = (NVME_ADMIN_CONTROLLER_DATA *)AlignedBuf;
        CopyTrimmedAsciiField (Model, sizeof (Model), Ctrl->Mn, sizeof (Ctrl->Mn));
        CopyTrimmedAsciiField (Serial, sizeof (Serial), Ctrl->Sn, sizeof (Ctrl->Sn));
        CopyTrimmedAsciiField (Fw, sizeof (Fw), Ctrl->Fr, sizeof (Ctrl->Fr));

        if (NvmeOut > 0) {
          AgentStrBufAppendChar (ResultJson, ',');
        }

        NvmeOut++;
        AgentStrBufAppend (ResultJson, "{\"model\":");
        JsonEscapeAppend (ResultJson, Model);
        AgentStrBufAppend (ResultJson, ",\"serial\":");
        JsonEscapeAppend (ResultJson, Serial);
        AgentStrBufAppend (ResultJson, ",\"fw\":");
        JsonEscapeAppend (ResultJson, Fw);

        ZeroMem (AlignedBuf, 512);
        ZeroMem (&Pkt, sizeof (Pkt));
        ZeroMem (&Cmd, sizeof (Cmd));
        ZeroMem (&Cpl, sizeof (Cpl));
        Cmd.Cdw0.Opcode    = NVME_ADMIN_GET_LOG_PAGE_CMD;
        Cmd.Nsid           = 0xFFFFFFFFU;
        Cmd.Cdw10          = (127U << 16) | 0x02U; // SMART / Health Info, 512 bytes
        Pkt.CommandTimeout = 50000000ULL;
        Pkt.TransferBuffer = AlignedBuf;
        Pkt.TransferLength = 512;
        Pkt.QueueType      = NVME_ADMIN_QUEUE;
        Pkt.NvmeCmd        = &Cmd;
        Pkt.NvmeCompletion = &Cpl;

        St = NvmePt->PassThru (NvmePt, 0xFFFFFFFFU, &Pkt, NULL);
        if (!EFI_ERROR (St)) {
          NVME_SMART_HEALTH_INFO_LOG  *Log = (NVME_SMART_HEALTH_INFO_LOG *)AlignedBuf;
          INT32                       TempC = (INT32)Log->CompositeTemp - 273;
          AgentStrBufAppendFmt (
            ResultJson,
            ",\"critical_warning\":\"0x%02x\",\"temp_c\":%d,\"avail_spare_pct\":%u,\"used_pct\":%u,"
            "\"power_cycles\":%lu,\"power_on_hours\":%lu,\"unsafe_shutdowns\":%lu,\"media_errors\":%lu",
            (UINT32)AlignedBuf[0],
            TempC,
            (UINT32)Log->AvailableSpare,
            (UINT32)Log->PercentageUsed,
            ReadLeUint64From16 (Log->PowerCycles),
            ReadLeUint64From16 (Log->PowerOnHours),
            ReadLeUint64From16 (Log->UnsafeShutdowns),
            ReadLeUint64From16 (Log->MediaAndDataIntegrityErrors)
            );
        } else {
          AgentStrBufAppendFmt (ResultJson, ",\"smart_error\":\"%r\"", St);
        }

        AgentStrBufAppendChar (ResultJson, '}');
      }

      FreePool (RawBuf);
    }

    FreePool (Handles);
  }

  AgentStrBufAppend (ResultJson, "],\"ata\":[");
  Handles = NULL;
  Count   = 0;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiAtaPassThruProtocolGuid, NULL, &Count, &Handles)) &&
      (Handles != NULL))
  {
    for (Idx = 0; Idx < Count; Idx++) {
      EFI_ATA_PASS_THRU_PROTOCOL  *AtaPt = NULL;
      UINT16                      Port   = 0xFFFF;
      if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiAtaPassThruProtocolGuid, (VOID **)&AtaPt)) ||
          (AtaPt == NULL) || (AtaPt->Mode == NULL))
      {
        continue;
      }

      while (!EFI_ERROR (AtaPt->GetNextPort (AtaPt, &Port))) {
        UINT16  Pmp = 0xFFFF;
        while (!EFI_ERROR (AtaPt->GetNextDevice (AtaPt, Port, &Pmp))) {
          VOID                              *RawBuf = NULL;
          UINT8                             *Buf    = AllocAlignedBuf (512, AtaPt->Mode->IoAlign, &RawBuf);
          EFI_ATA_PASS_THRU_COMMAND_PACKET  Pkt;
          EFI_ATA_COMMAND_BLOCK             Acb;
          EFI_ATA_STATUS_BLOCK              Asb;
          EFI_STATUS                        St;
          CHAR8                             Model[44];
          CHAR8                             Serial[24];
          CHAR8                             Fw[12];

          if (Buf == NULL) {
            continue;
          }

          ZeroMem (&Pkt, sizeof (Pkt));
          ZeroMem (&Acb, sizeof (Acb));
          ZeroMem (&Asb, sizeof (Asb));
          Acb.AtaCommand        = ATA_CMD_IDENTIFY_DRIVE;
          Pkt.Asb               = &Asb;
          Pkt.Acb               = &Acb;
          Pkt.Timeout           = 30000000ULL;
          Pkt.InDataBuffer      = Buf;
          Pkt.InTransferLength  = 512;
          Pkt.Protocol          = EFI_ATA_PASS_THRU_PROTOCOL_PIO_DATA_IN;
          Pkt.Length            = EFI_ATA_PASS_THRU_LENGTH_BYTES | EFI_ATA_PASS_THRU_LENGTH_SECTOR_COUNT;

          St = AtaPt->PassThru (AtaPt, Port, Pmp, &Pkt, NULL);
          if (!EFI_ERROR (St)) {
            SwapAtaString (Serial, sizeof (Serial), Buf + 20, 20);
            SwapAtaString (Fw, sizeof (Fw), Buf + 46, 8);
            SwapAtaString (Model, sizeof (Model), Buf + 54, 40);

            if (AtaOut > 0) {
              AgentStrBufAppendChar (ResultJson, ',');
            }

            AtaOut++;
            AgentStrBufAppendFmt (ResultJson, "{\"port\":%u,\"pmp\":%u,\"model\":", (UINT32)Port, (UINT32)Pmp);
            JsonEscapeAppend (ResultJson, Model);
            AgentStrBufAppend (ResultJson, ",\"serial\":");
            JsonEscapeAppend (ResultJson, Serial);
            AgentStrBufAppend (ResultJson, ",\"fw\":");
            JsonEscapeAppend (ResultJson, Fw);

            ZeroMem (Buf, 512);
            ZeroMem (&Pkt, sizeof (Pkt));
            ZeroMem (&Acb, sizeof (Acb));
            ZeroMem (&Asb, sizeof (Asb));
            Acb.AtaCommand        = 0xB0; // SMART
            Acb.AtaFeatures       = 0xD0; // SMART READ DATA
            Acb.AtaCylinderLow    = 0x4F;
            Acb.AtaCylinderHigh   = 0xC2;
            Acb.AtaSectorCount    = 1;
            Pkt.Asb               = &Asb;
            Pkt.Acb               = &Acb;
            Pkt.Timeout           = 30000000ULL;
            Pkt.InDataBuffer      = Buf;
            Pkt.InTransferLength  = 512;
            Pkt.Protocol          = EFI_ATA_PASS_THRU_PROTOCOL_PIO_DATA_IN;
            Pkt.Length            = EFI_ATA_PASS_THRU_LENGTH_BYTES | EFI_ATA_PASS_THRU_LENGTH_SECTOR_COUNT;

            St = AtaPt->PassThru (AtaPt, Port, Pmp, &Pkt, NULL);
            if (!EFI_ERROR (St)) {
              UINTN    A;
              BOOLEAN  FirstAttr = TRUE;
              AgentStrBufAppend (ResultJson, ",\"attrs\":[");
              for (A = 0; A < 30; A++) {
                UINT8   *Ent = Buf + 2 + A * 12;
                UINT8   AttrId = Ent[0];
                UINT64  RawVal = 0;
                if ((AttrId == 5) || (AttrId == 9) || (AttrId == 12) ||
                    (AttrId == 190) || (AttrId == 194) || (AttrId == 231) || (AttrId == 233))
                {
                  CopyMem (&RawVal, Ent + 5, 6);
                  if (!FirstAttr) {
                    AgentStrBufAppendChar (ResultJson, ',');
                  }

                  FirstAttr = FALSE;
                  AgentStrBufAppendFmt (
                    ResultJson,
                    "{\"id\":%u,\"cur\":%u,\"worst\":%u,\"raw\":%lu}",
                    (UINT32)AttrId,
                    (UINT32)Ent[3],
                    (UINT32)Ent[4],
                    RawVal
                    );
                }
              }

              AgentStrBufAppendChar (ResultJson, ']');
            } else {
              AgentStrBufAppendFmt (ResultJson, ",\"smart_error\":\"%r\"", St);
            }

            AgentStrBufAppendChar (ResultJson, '}');
          }

          FreePool (RawBuf);
        }
      }
    }

    FreePool (Handles);
  }

  AgentStrBufAppend (ResultJson, "]}");
  return EFI_SUCCESS;
}
