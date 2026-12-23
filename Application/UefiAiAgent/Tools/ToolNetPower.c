/** @file
  Network status inspection and UEFI power reset/shutdown tools.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentTools.h"
#include "AgentPolicy.h"
#include <Protocol/SimpleNetwork.h>
#include <Protocol/Ip4Config2.h>
#include <Protocol/UsbIo.h>
#include <Protocol/UsbEthernetProtocol.h>
#include <Protocol/Http.h>
#include <Protocol/Tls.h>

STATIC
UINTN
CountHandlesByProtocol (
  IN CONST EFI_GUID  *Guid
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, (EFI_GUID *)Guid, NULL, &Count, &Handles)) &&
      (Handles != NULL))
  {
    FreePool (Handles);
    return Count;
  }

  return 0;
}

EFI_STATUS
EFIAPI
ToolExecNetStatus (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  EFI_STATUS                      Status;
  EFI_HANDLE                      *Handles;
  UINTN                           Count;
  UINTN                           Idx;
  EFI_SIMPLE_NETWORK_PROTOCOL     *Snp;
  EFI_IP4_CONFIG2_PROTOCOL        *Ip4Cfg;
  EFI_IP4_CONFIG2_INTERFACE_INFO  *IfInfo;
  EFI_IP4_CONFIG2_POLICY          Policy;
  UINTN                           DataSize;
  EFI_IPv4_ADDRESS                *DnsList;
  UINTN                           DnsCount;
  BOOLEAN                         HttpReady;
  BOOLEAN                         TlsReady;
  VOID                            *TmpProto = NULL;

  (VOID)Args;
  HttpReady = !EFI_ERROR (gBS->LocateProtocol (&gEfiHttpServiceBindingProtocolGuid, NULL, &TmpProto));
  TlsReady  = !EFI_ERROR (gBS->LocateProtocol (&gEfiTlsServiceBindingProtocolGuid, NULL, &TmpProto));

  AgentStrBufAppendFmt (
    ResultJson,
    "{\"http_ready\":%a,\"tls_ready\":%a,\"usb_io_count\":%u,\"usb_eth_count\":%u,\"snp_count\":",
    HttpReady ? "true" : "false",
    TlsReady ? "true" : "false",
    (UINT32)CountHandlesByProtocol (&gEfiUsbIoProtocolGuid),
    (UINT32)CountHandlesByProtocol (&gEdkIIUsbEthProtocolGuid)
    );

  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleNetworkProtocolGuid, NULL, &Count, &Handles);
  AgentStrBufAppendFmt (ResultJson, "%u,\"interfaces\":[", (!EFI_ERROR (Status) && (Handles != NULL)) ? (UINT32)Count : 0U);
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    for (Idx = 0; (Idx < Count) && (Idx < 8); Idx++) {
      Status = gBS->HandleProtocol (Handles[Idx], &gEfiSimpleNetworkProtocolGuid, (VOID **)&Snp);
      if (EFI_ERROR (Status) || (Snp == NULL) || (Snp->Mode == NULL)) {
        continue;
      }

      if (Idx > 0) {
        AgentStrBufAppendChar (ResultJson, ',');
      }

      AgentStrBufAppendFmt (
        ResultJson,
        "{\"index\":%u,\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"media_present\":%a",
        (UINT32)Idx,
        Snp->Mode->CurrentAddress.Addr[0],
        Snp->Mode->CurrentAddress.Addr[1],
        Snp->Mode->CurrentAddress.Addr[2],
        Snp->Mode->CurrentAddress.Addr[3],
        Snp->Mode->CurrentAddress.Addr[4],
        Snp->Mode->CurrentAddress.Addr[5],
        Snp->Mode->MediaPresent ? "true" : "false"
        );

      Ip4Cfg = NULL;
      Status = gBS->HandleProtocol (Handles[Idx], &gEfiIp4Config2ProtocolGuid, (VOID **)&Ip4Cfg);
      if (!EFI_ERROR (Status) && (Ip4Cfg != NULL)) {
        DataSize = sizeof (Policy);
        Policy   = Ip4Config2PolicyMax;
        Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypePolicy, &DataSize, &Policy);
        AgentStrBufAppendFmt (
          ResultJson,
          ",\"policy\":\"%a\"",
          (Policy == Ip4Config2PolicyDhcp) ? "DHCP" : ((Policy == Ip4Config2PolicyStatic) ? "Static" : "Unknown")
          );

        DataSize = 0;
        IfInfo   = NULL;
        Status   = Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeInterfaceInfo, &DataSize, NULL);
        if ((Status == EFI_BUFFER_TOO_SMALL) && (DataSize > 0)) {
          IfInfo = AllocateZeroPool (DataSize);
          if (IfInfo != NULL) {
            if (!EFI_ERROR (Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeInterfaceInfo, &DataSize, IfInfo))) {
              AgentStrBufAppendFmt (
                ResultJson,
                ",\"ipv4\":\"%d.%d.%d.%d\",\"mask\":\"%d.%d.%d.%d\"",
                IfInfo->StationAddress.Addr[0], IfInfo->StationAddress.Addr[1],
                IfInfo->StationAddress.Addr[2], IfInfo->StationAddress.Addr[3],
                IfInfo->SubnetMask.Addr[0], IfInfo->SubnetMask.Addr[1],
                IfInfo->SubnetMask.Addr[2], IfInfo->SubnetMask.Addr[3]
                );
            }

            FreePool (IfInfo);
          }
        }

        DataSize = 0;
        Status   = Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeDnsServer, &DataSize, NULL);
        if ((Status == EFI_BUFFER_TOO_SMALL) && (DataSize >= sizeof (EFI_IPv4_ADDRESS))) {
          DnsList = AllocateZeroPool (DataSize);
          if (DnsList != NULL) {
            if (!EFI_ERROR (Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeDnsServer, &DataSize, DnsList))) {
              DnsCount = DataSize / sizeof (EFI_IPv4_ADDRESS);
              if (DnsCount > 0) {
                AgentStrBufAppendFmt (
                  ResultJson,
                  ",\"dns\":\"%d.%d.%d.%d\"",
                  DnsList[0].Addr[0], DnsList[0].Addr[1], DnsList[0].Addr[2], DnsList[0].Addr[3]
                  );
              }
            }

            FreePool (DnsList);
          }
        }
      }

      AgentStrBufAppendChar (ResultJson, '}');
    }

    FreePool (Handles);
  }

  AgentStrBufAppend (ResultJson, "]}");
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
ToolExecPowerControl (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8  *Action;

  Action = JsonGetString (JsonGetObjectField (Args, "action"));
  if (Action == NULL) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"Missing action\"}");
  }

  if (AgentAsciiStriCmp (Action, "reboot_warm") == 0) {
    AgentAuditRecordGeneric ("power_control", "reboot_warm", TRUE);
    gRT->ResetSystem (EfiResetWarm, EFI_SUCCESS, 0, NULL);
    return AgentStrBufAppend (ResultJson, "{\"status\":\"rebooting_warm\"}");
  } else if (AgentAsciiStriCmp (Action, "reboot_cold") == 0) {
    AgentAuditRecordGeneric ("power_control", "reboot_cold", TRUE);
    gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
    return AgentStrBufAppend (ResultJson, "{\"status\":\"rebooting_cold\"}");
  } else if (AgentAsciiStriCmp (Action, "shutdown") == 0) {
    AgentAuditRecordGeneric ("power_control", "shutdown", TRUE);
    gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
    return AgentStrBufAppend (ResultJson, "{\"status\":\"shutting_down\"}");
  }

  return AgentStrBufAppend (ResultJson, "{\"error\":\"action must be reboot_warm, reboot_cold, or shutdown\"}");
}
