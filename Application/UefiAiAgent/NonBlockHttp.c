/** @file
  Native non-blocking HTTP/1.1 and HTTPS client built directly on asynchronous
  EFI_DNS4_PROTOCOL, EFI_TCP4_PROTOCOL, and EFI_TLS_PROTOCOL.

  Bypasses EDK II HttpDxe's synchronous TlsCommonReceive() loop so the UI stays
  fully interactive at ~60Hz during DNS, TCP connect, TLS handshake, waiting for
  LLM response headers, and SSE streaming.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentHttp.h"
#include <Protocol/Dns4.h>
#include <Protocol/Ip4Config2.h>
#include <Protocol/ServiceBinding.h>
#include <Protocol/SimpleNetwork.h>
#include <Protocol/Tcp4.h>
#include <Protocol/Tls.h>
#include <IndustryStandard/Tls1.h>

#define NBHTTP_MAX_HDR_BYTES       (32U * 1024U)
#define NBHTTP_IO_CHUNK_BYTES      16384U
#define NBHTTP_CONNECT_TIMEOUT_S   20U
#define NBHTTP_DNS_TIMEOUT_S       20U
#define NBHTTP_DHCP_WAIT_MS        10000U
#define NBHTTP_MAX_ATTEMPTS        2U
#define NBHTTP_POLL_UI_MASK        15U /* Every ~16ms (~60Hz) */

extern
EFI_STATUS
AgentTlsInjectMemoryBundle (
  IN EFI_HANDLE  HttpChildHandle,
  IN BOOLEAN     TlsVerify
  );

extern
VOID
AgentNetDbgLog (
  IN CONST CHAR8  *Line
  );

typedef struct {
  BOOLEAN  UseTls;
  CHAR8    Host[256];
  CHAR8    HostHdr[272];
  UINT16   Port;
  CHAR8    Path[512];
} NB_PARSED_URL;

typedef struct {
  EFI_SERVICE_BINDING_PROTOCOL  *TlsSb;
  EFI_HANDLE                    TlsChild;
  EFI_TLS_PROTOCOL              *Tls;
  BOOLEAN                       Active;
} NB_TLS_CTX;

typedef enum {
  NB_CHUNK_SIZE_LINE = 0,
  NB_CHUNK_DATA,
  NB_CHUNK_DATA_CR,
  NB_CHUNK_DATA_LF,
  NB_CHUNK_DONE
} NB_CHUNK_STATE;

typedef struct {
  BOOLEAN               Chunked;
  BOOLEAN               HasContentLen;
  UINTN                 ContentLen;
  UINTN                 Received;
  NB_CHUNK_STATE        State;
  UINTN                 ChunkRemaining;
  CHAR8                 SizeLine[64];
  UINTN                 SizeLineLen;
  AGENT_STRBUF          *BodyBuf;
  AGENT_HTTP_STREAM_CB  StreamCb;
  VOID                  *StreamCtx;
  UINTN                 StreamedBytes;
  BOOLEAN               BodyLimitHit;
} NB_BODY_DECODER;

STATIC
VOID
NbLog (
  IN CONST CHAR8  *Fmt,
  ...
  )
{
  VA_LIST  Marker;
  CHAR8    Buf[256];

  VA_START (Marker, Fmt);
  AsciiVSPrint (Buf, sizeof (Buf), Fmt, Marker);
  VA_END (Marker);
  AgentNetDbgLog (Buf);
}

STATIC
VOID
EFIAPI
NbTokenNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  if (Context != NULL) {
    *((BOOLEAN *)Context) = TRUE;
  }
}

STATIC
BOOLEAN
NbIsDeadlineExpired (
  IN EFI_EVENT  DeadlineTimer
  )
{
  if (DeadlineTimer == NULL) {
    return FALSE;
  }

  return !EFI_ERROR (gBS->CheckEvent (DeadlineTimer));
}

STATIC
EFI_STATUS
NbCreateDeadlineTimer (
  IN  UINT32     TimeoutSec,
  OUT EFI_EVENT  *OutTimer
  )
{
  EFI_STATUS  Status;
  EFI_EVENT   Timer;

  *OutTimer = NULL;
  Status    = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &Timer);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->SetTimer (Timer, TimerRelative, (UINT64)TimeoutSec * 10000000ULL);
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (Timer);
    return Status;
  }

  *OutTimer = Timer;
  return EFI_SUCCESS;
}

STATIC
VOID
NbCloseTimer (
  IN OUT EFI_EVENT  *Timer
  )
{
  if ((Timer != NULL) && (*Timer != NULL)) {
    gBS->SetTimer (*Timer, TimerCancel, 0);
    gBS->CloseEvent (*Timer);
    *Timer = NULL;
  }
}

STATIC
VOID
NbPumpWaitMs (
  IN  UINT32                Ms,
  IN  AGENT_HTTP_CANCEL_CB  CancelCb OPTIONAL,
  IN  VOID                  *CbContext OPTIONAL,
  OUT BOOLEAN               *UserCancelled
  )
{
  UINT32  Elapsed;

  for (Elapsed = 0; Elapsed < Ms; Elapsed++) {
    if (((Elapsed & NBHTTP_POLL_UI_MASK) == 0U) && (CancelCb != NULL) && CancelCb (CbContext)) {
      if (UserCancelled != NULL) {
        *UserCancelled = TRUE;
      }

      return;
    }

    gBS->Stall (1000);
  }
}

STATIC
EFI_STATUS
NbParseHttpUrl (
  IN  CONST CHAR8    *Url,
  OUT NB_PARSED_URL  *Out
  )
{
  CONST CHAR8  *P;
  CONST CHAR8  *HostEnd;
  CONST CHAR8  *Colon;
  UINTN        HostLen;
  UINTN        PathLen;

  if ((Url == NULL) || (Out == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Out, sizeof (*Out));
  if (AgentAsciiStrniCmp (Url, "https://", 8) == 0) {
    Out->UseTls = TRUE;
    Out->Port   = 443;
    P           = Url + 8;
  } else if (AgentAsciiStrniCmp (Url, "http://", 7) == 0) {
    Out->UseTls = FALSE;
    Out->Port   = 80;
    P           = Url + 7;
  } else {
    return EFI_UNSUPPORTED;
  }

  // Reject IPv6 literals -> fallback to HttpDxe.
  if (*P == '[') {
    return EFI_UNSUPPORTED;
  }

  HostEnd = P;
  Colon   = NULL;
  while ((*HostEnd != '\0') && (*HostEnd != '/') && (*HostEnd != '?') && (*HostEnd != '#')) {
    if (*HostEnd == ':') {
      Colon = HostEnd;
    }

    HostEnd++;
  }

  if (Colon != NULL) {
    CONST CHAR8  *PortP = Colon + 1;
    UINT32       Port   = 0;

    if (PortP == HostEnd) {
      return EFI_INVALID_PARAMETER;
    }

    while (PortP < HostEnd) {
      if ((*PortP < '0') || (*PortP > '9')) {
        return EFI_INVALID_PARAMETER;
      }

      Port = Port * 10U + (UINT32)(*PortP - '0');
      if (Port > 65535U) {
        return EFI_INVALID_PARAMETER;
      }

      PortP++;
    }

    Out->Port = (UINT16)Port;
    HostLen   = (UINTN)(Colon - P);
  } else {
    HostLen = (UINTN)(HostEnd - P);
  }

  if ((HostLen == 0) || (HostLen >= sizeof (Out->Host))) {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (Out->Host, P, HostLen);
  Out->Host[HostLen] = '\0';

  if ((Out->UseTls && (Out->Port == 443)) || (!Out->UseTls && (Out->Port == 80))) {
    AsciiSPrint (Out->HostHdr, sizeof (Out->HostHdr), "%a", Out->Host);
  } else {
    AsciiSPrint (Out->HostHdr, sizeof (Out->HostHdr), "%a:%u", Out->Host, (UINT32)Out->Port);
  }

  if ((*HostEnd == '\0') || (*HostEnd == '#')) {
    AsciiSPrint (Out->Path, sizeof (Out->Path), "/");
  } else if (*HostEnd == '?') {
    AsciiSPrint (Out->Path, sizeof (Out->Path), "/%a", HostEnd);
  } else {
    CONST CHAR8  *PathEnd = HostEnd;
    while ((*PathEnd != '\0') && (*PathEnd != '#')) {
      PathEnd++;
    }

    PathLen = (UINTN)(PathEnd - HostEnd);
    if (PathLen >= sizeof (Out->Path)) {
      return EFI_INVALID_PARAMETER;
    }

    CopyMem (Out->Path, HostEnd, PathLen);
    Out->Path[PathLen] = '\0';
  }

  return EFI_SUCCESS;
}

STATIC
BOOLEAN
NbParseIpv4Literal (
  IN  CONST CHAR8       *Str,
  OUT EFI_IPv4_ADDRESS  *OutIp
  )
{
  UINTN        Idx;
  CONST CHAR8  *P = Str;

  if ((Str == NULL) || (OutIp == NULL)) {
    return FALSE;
  }

  for (Idx = 0; Idx < 4; Idx++) {
    UINT32   Val    = 0;
    BOOLEAN  HasDig = FALSE;

    while ((*P >= '0') && (*P <= '9')) {
      HasDig = TRUE;
      Val    = Val * 10U + (UINT32)(*P - '0');
      if (Val > 255U) {
        return FALSE;
      }

      P++;
    }

    if (!HasDig) {
      return FALSE;
    }

    OutIp->Addr[Idx] = (UINT8)Val;
    if (Idx < 3) {
      if (*P != '.') {
        return FALSE;
      }

      P++;
    }
  }

  return (*P == '\0');
}

STATIC
EFI_STATUS
NbSelectTcp4Controller (
  OUT EFI_SERVICE_BINDING_PROTOCOL  **OutSb,
  OUT EFI_HANDLE                    *OutCtrlHandle
  )
{
  EFI_STATUS                    Status;
  EFI_HANDLE                    *Handles = NULL;
  UINTN                         Count    = 0;
  UINTN                         Idx;
  INTN                          BestScore = -1;
  EFI_SERVICE_BINDING_PROTOCOL  *BestSb   = NULL;
  EFI_HANDLE                    BestCtrl  = NULL;

  *OutSb         = NULL;
  *OutCtrlHandle = NULL;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiTcp4ServiceBindingProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL) || (Count == 0)) {
    return EFI_UNSUPPORTED;
  }

  for (Idx = 0; Idx < Count; Idx++) {
    EFI_SERVICE_BINDING_PROTOCOL    *Sb     = NULL;
    EFI_IP4_CONFIG2_PROTOCOL        *Ip4Cfg = NULL;
    EFI_SIMPLE_NETWORK_PROTOCOL     *Snp    = NULL;
    VOID                            *Dummy  = NULL;
    INTN                            Score   = 1;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiTcp4ServiceBindingProtocolGuid, (VOID **)&Sb)) ||
        (Sb == NULL))
    {
      continue;
    }

    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiIp4Config2ProtocolGuid, (VOID **)&Ip4Cfg)) &&
        (Ip4Cfg != NULL))
    {
      EFI_IP4_CONFIG2_INTERFACE_INFO  *IfInfo  = NULL;
      UINTN                           InfoSize = 0;
      if (Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeInterfaceInfo, &InfoSize, NULL) == EFI_BUFFER_TOO_SMALL) {
        IfInfo = AllocateZeroPool (InfoSize);
        if (IfInfo != NULL) {
          if (!EFI_ERROR (Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeInterfaceInfo, &InfoSize, IfInfo))) {
            if ((IfInfo->StationAddress.Addr[0] | IfInfo->StationAddress.Addr[1] |
                 IfInfo->StationAddress.Addr[2] | IfInfo->StationAddress.Addr[3]) != 0)
            {
              Score += 100;
            }
          }

          FreePool (IfInfo);
        }
      }
    }

    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimpleNetworkProtocolGuid, (VOID **)&Snp)) &&
        (Snp != NULL) && (Snp->Mode != NULL) && Snp->Mode->MediaPresent)
    {
      Score += 20;
    }

    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiDns4ServiceBindingProtocolGuid, &Dummy))) {
      Score += 10;
    }

    if (Score > BestScore) {
      BestScore = Score;
      BestSb    = Sb;
      BestCtrl  = Handles[Idx];
    }
  }

  FreePool (Handles);
  if ((BestSb == NULL) || (BestCtrl == NULL)) {
    return EFI_UNSUPPORTED;
  }

  *OutSb         = BestSb;
  *OutCtrlHandle = BestCtrl;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
NbWaitTcp4Token (
  IN  EFI_TCP4_PROTOCOL          *Tcp4,
  IN  EFI_TCP4_COMPLETION_TOKEN  *Token,
  IN  BOOLEAN                    *DoneFlag,
  IN  EFI_EVENT                  DeadlineTimer,
  IN  AGENT_HTTP_CANCEL_CB       CancelCb OPTIONAL,
  IN  VOID                       *CbContext OPTIONAL,
  OUT BOOLEAN                    *UserCancelled
  )
{
  UINTN  LoopCount = 0;

  while (!(*DoneFlag) && !NbIsDeadlineExpired (DeadlineTimer)) {
    Tcp4->Poll (Tcp4);
    if (*DoneFlag) {
      break;
    }

    if (((LoopCount & NBHTTP_POLL_UI_MASK) == 0U) && (CancelCb != NULL) && CancelCb (CbContext)) {
      if (UserCancelled != NULL) {
        *UserCancelled = TRUE;
      }

      Tcp4->Cancel (Tcp4, Token);
      Tcp4->Poll (Tcp4);
      return EFI_ABORTED;
    }

    gBS->Stall (1000);
    LoopCount++;
  }

  if (!(*DoneFlag)) {
    Tcp4->Cancel (Tcp4, Token);
    Tcp4->Poll (Tcp4);
    return EFI_TIMEOUT;
  }

  return Token->Status;
}

STATIC
EFI_STATUS
NbWaitDns4Token (
  IN  EFI_DNS4_PROTOCOL          *Dns4,
  IN  EFI_DNS4_COMPLETION_TOKEN  *Token,
  IN  BOOLEAN                    *DoneFlag,
  IN  EFI_EVENT                  DeadlineTimer,
  IN  AGENT_HTTP_CANCEL_CB       CancelCb OPTIONAL,
  IN  VOID                       *CbContext OPTIONAL,
  OUT BOOLEAN                    *UserCancelled
  )
{
  UINTN  LoopCount = 0;

  while (!(*DoneFlag) && !NbIsDeadlineExpired (DeadlineTimer)) {
    Dns4->Poll (Dns4);
    if (*DoneFlag) {
      break;
    }

    if (((LoopCount & NBHTTP_POLL_UI_MASK) == 0U) && (CancelCb != NULL) && CancelCb (CbContext)) {
      if (UserCancelled != NULL) {
        *UserCancelled = TRUE;
      }

      Dns4->Cancel (Dns4, Token);
      Dns4->Poll (Dns4);
      return EFI_ABORTED;
    }

    gBS->Stall (1000);
    LoopCount++;
  }

  if (!(*DoneFlag)) {
    Dns4->Cancel (Dns4, Token);
    Dns4->Poll (Dns4);
    return EFI_TIMEOUT;
  }

  return Token->Status;
}

STATIC
EFI_STATUS
NbResolveHostIpv4 (
  IN  CONST AGENT_CONFIG    *Config,
  IN  EFI_HANDLE            CtrlHandle,
  IN  CONST CHAR8           *Host,
  IN  AGENT_HTTP_STAGE_CB   StageCb OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB  CancelCb OPTIONAL,
  IN  VOID                  *CbContext OPTIONAL,
  OUT EFI_IPv4_ADDRESS      *OutIp,
  OUT BOOLEAN               *UserCancelled
  )
{
  EFI_SERVICE_BINDING_PROTOCOL  *DnsSb   = NULL;
  EFI_HANDLE                    DnsChild = NULL;
  EFI_DNS4_PROTOCOL             *Dns4    = NULL;
  EFI_DNS4_CONFIG_DATA          DnsCfg;
  EFI_DNS4_COMPLETION_TOKEN     DnsTok;
  BOOLEAN                       Done     = FALSE;
  EFI_EVENT                     DnsTimer = NULL;
  CHAR16                        *Host16  = NULL;
  EFI_STATUS                    Status;

  if (NbParseIpv4Literal (Host, OutIp)) {
    return EFI_SUCCESS;
  }

  if (StageCb != NULL) {
    StageCb ("Resolving DNS...", CbContext);
  }

  Status = gBS->HandleProtocol (CtrlHandle, &gEfiDns4ServiceBindingProtocolGuid, (VOID **)&DnsSb);
  if (EFI_ERROR (Status) || (DnsSb == NULL)) {
    Status = gBS->LocateProtocol (&gEfiDns4ServiceBindingProtocolGuid, NULL, (VOID **)&DnsSb);
    if (EFI_ERROR (Status) || (DnsSb == NULL)) {
      return EFI_UNSUPPORTED;
    }
  }

  Status = DnsSb->CreateChild (DnsSb, &DnsChild);
  if (EFI_ERROR (Status) || (DnsChild == NULL)) {
    return EFI_UNSUPPORTED;
  }

  Status = gBS->HandleProtocol (DnsChild, &gEfiDns4ProtocolGuid, (VOID **)&Dns4);
  if (EFI_ERROR (Status) || (Dns4 == NULL)) {
    DnsSb->DestroyChild (DnsSb, DnsChild);
    return EFI_UNSUPPORTED;
  }

  ZeroMem (&DnsCfg, sizeof (DnsCfg));
  DnsCfg.DnsServerListCount = 0;
  DnsCfg.DnsServerList      = NULL;
  DnsCfg.EnableDnsCache     = TRUE;
  DnsCfg.Protocol           = 17; // UDP
  DnsCfg.LocalPort          = 0;
  DnsCfg.RetryCount         = 3;
  DnsCfg.RetryInterval      = 2;
  if (Config->UseStaticIp) {
    DnsCfg.UseDefaultSetting = FALSE;
    CopyMem (DnsCfg.StationIp.Addr, Config->LocalIp, 4);
    CopyMem (DnsCfg.SubnetMask.Addr, Config->SubnetMask, 4);
  } else {
    DnsCfg.UseDefaultSetting = TRUE;
  }

  Status = Dns4->Configure (Dns4, &DnsCfg);
  if (Status == EFI_NO_MAPPING) {
    UINT32  Waited = 0;
    while ((Status == EFI_NO_MAPPING) && (Waited < NBHTTP_DHCP_WAIT_MS)) {
      NbPumpWaitMs (200, CancelCb, CbContext, UserCancelled);
      if ((UserCancelled != NULL) && *UserCancelled) {
        Status = EFI_ABORTED;
        goto Cleanup;
      }

      Waited += 200;
      Status  = Dns4->Configure (Dns4, &DnsCfg);
    }
  }

  if (EFI_ERROR (Status)) {
    NbLog ("[NBHTTP] DNS4 Configure -> %r", Status);
    goto Cleanup;
  }

  Status = AgentUtf8ToUcs2 (Host, &Host16);
  if (EFI_ERROR (Status) || (Host16 == NULL)) {
    goto Cleanup;
  }

  Status = NbCreateDeadlineTimer (NBHTTP_DNS_TIMEOUT_S, &DnsTimer);
  if (EFI_ERROR (Status)) {
    goto Cleanup;
  }

  ZeroMem (&DnsTok, sizeof (DnsTok));
  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, NbTokenNotify, &Done, &DnsTok.Event);
  if (EFI_ERROR (Status)) {
    goto Cleanup;
  }

  DnsTok.Status        = EFI_NOT_READY;
  DnsTok.RetryCount    = 3;
  DnsTok.RetryInterval = 2;

  Status = Dns4->HostNameToIp (Dns4, Host16, &DnsTok);
  if (!EFI_ERROR (Status)) {
    Status = NbWaitDns4Token (Dns4, &DnsTok, &Done, DnsTimer, CancelCb, CbContext, UserCancelled);
  }

  if (!EFI_ERROR (Status) && (DnsTok.RspData.H2AData != NULL) &&
      (DnsTok.RspData.H2AData->IpCount > 0) && (DnsTok.RspData.H2AData->IpList != NULL))
  {
    CopyMem (OutIp, &DnsTok.RspData.H2AData->IpList[0], sizeof (EFI_IPv4_ADDRESS));
    Status = EFI_SUCCESS;
  } else if (!EFI_ERROR (Status)) {
    Status = EFI_NOT_FOUND;
  }

  if (DnsTok.RspData.H2AData != NULL) {
    if (DnsTok.RspData.H2AData->IpList != NULL) {
      FreePool (DnsTok.RspData.H2AData->IpList);
    }

    FreePool (DnsTok.RspData.H2AData);
  }

  gBS->CloseEvent (DnsTok.Event);

Cleanup:
  NbCloseTimer (&DnsTimer);
  if (Host16 != NULL) {
    FreePool (Host16);
  }

  Dns4->Configure (Dns4, NULL);
  DnsSb->DestroyChild (DnsSb, DnsChild);
  return Status;
}

STATIC
EFI_STATUS
NbTcp4Connect (
  IN  CONST AGENT_CONFIG    *Config,
  IN  EFI_TCP4_PROTOCOL     *Tcp4,
  IN  EFI_IPv4_ADDRESS      RemoteIp,
  IN  UINT16                RemotePort,
  IN  AGENT_HTTP_STAGE_CB   StageCb OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB  CancelCb OPTIONAL,
  IN  VOID                  *CbContext OPTIONAL,
  OUT BOOLEAN               *UserCancelled
  )
{
  EFI_TCP4_CONFIG_DATA       TcpCfg;
  EFI_TCP4_OPTION            TcpOpt;
  EFI_TCP4_CONNECTION_TOKEN  ConnTok;
  BOOLEAN                    Done      = FALSE;
  EFI_EVENT                  ConnTimer = NULL;
  EFI_STATUS                 Status;

  if (StageCb != NULL) {
    StageCb ("Connecting TCP...", CbContext);
  }

  ZeroMem (&TcpOpt, sizeof (TcpOpt));
  TcpOpt.ReceiveBufferSize      = 65536;
  TcpOpt.SendBufferSize         = 65536;
  TcpOpt.MaxSynBackLog          = 0;
  TcpOpt.ConnectionTimeout      = 15;
  TcpOpt.DataRetries            = 8;
  TcpOpt.FinTimeout             = 2;
  TcpOpt.TimeWaitTimeout        = 2;
  TcpOpt.KeepAliveProbes        = 0;
  TcpOpt.KeepAliveTime          = 0;
  TcpOpt.KeepAliveInterval      = 0;
  TcpOpt.EnableNagle            = FALSE;
  TcpOpt.EnableTimeStamp        = FALSE;
  TcpOpt.EnableWindowScaling    = TRUE;
  TcpOpt.EnableSelectiveAck     = FALSE;
  TcpOpt.EnablePathMtuDiscovery = FALSE;

  ZeroMem (&TcpCfg, sizeof (TcpCfg));
  TcpCfg.TypeOfService                  = 0;
  TcpCfg.TimeToLive                     = 64;
  TcpCfg.AccessPoint.ActiveFlag         = TRUE;
  TcpCfg.AccessPoint.StationPort        = 0;
  TcpCfg.AccessPoint.RemotePort         = RemotePort;
  CopyMem (&TcpCfg.AccessPoint.RemoteAddress, &RemoteIp, sizeof (EFI_IPv4_ADDRESS));
  TcpCfg.ControlOption                  = &TcpOpt;
  if (Config->UseStaticIp) {
    TcpCfg.AccessPoint.UseDefaultAddress = FALSE;
    CopyMem (TcpCfg.AccessPoint.StationAddress.Addr, Config->LocalIp, 4);
    CopyMem (TcpCfg.AccessPoint.SubnetMask.Addr, Config->SubnetMask, 4);
  } else {
    TcpCfg.AccessPoint.UseDefaultAddress = TRUE;
  }

  Status = Tcp4->Configure (Tcp4, &TcpCfg);
  if (Status == EFI_INVALID_PARAMETER || Status == EFI_UNSUPPORTED) {
    TcpCfg.ControlOption = NULL;
    Status               = Tcp4->Configure (Tcp4, &TcpCfg);
  }

  if (Status == EFI_NO_MAPPING) {
    UINT32  Waited = 0;
    if (StageCb != NULL) {
      StageCb ("Waiting for DHCP IPv4...", CbContext);
    }

    while ((Status == EFI_NO_MAPPING) && (Waited < NBHTTP_DHCP_WAIT_MS)) {
      NbPumpWaitMs (200, CancelCb, CbContext, UserCancelled);
      if ((UserCancelled != NULL) && *UserCancelled) {
        return EFI_ABORTED;
      }

      Waited += 200;
      Status  = Tcp4->Configure (Tcp4, &TcpCfg);
    }
  }

  if (EFI_ERROR (Status)) {
    NbLog ("[NBHTTP] Tcp4 Configure -> %r", Status);
    return Status;
  }

  Status = NbCreateDeadlineTimer (NBHTTP_CONNECT_TIMEOUT_S, &ConnTimer);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  ZeroMem (&ConnTok, sizeof (ConnTok));
  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, NbTokenNotify, &Done, &ConnTok.CompletionToken.Event);
  if (EFI_ERROR (Status)) {
    NbCloseTimer (&ConnTimer);
    return Status;
  }

  ConnTok.CompletionToken.Status = EFI_NOT_READY;
  Status = Tcp4->Connect (Tcp4, &ConnTok);
  if (!EFI_ERROR (Status)) {
    Status = NbWaitTcp4Token (Tcp4, &ConnTok.CompletionToken, &Done, ConnTimer, CancelCb, CbContext, UserCancelled);
  }

  gBS->CloseEvent (ConnTok.CompletionToken.Event);
  NbCloseTimer (&ConnTimer);
  return Status;
}

STATIC
EFI_STATUS
NbTcp4SendAll (
  IN  EFI_TCP4_PROTOCOL     *Tcp4,
  IN  CONST UINT8           *Data,
  IN  UINTN                 Length,
  IN  EFI_EVENT             DeadlineTimer,
  IN  AGENT_HTTP_CANCEL_CB  CancelCb OPTIONAL,
  IN  VOID                  *CbContext OPTIONAL,
  OUT BOOLEAN               *UserCancelled
  )
{
  EFI_TCP4_IO_TOKEN       TxTok;
  EFI_TCP4_TRANSMIT_DATA  TxData;
  UINTN                   Sent = 0;
  EFI_STATUS              Status;

  while (Sent < Length) {
    UINT32   Slice = (UINT32)MIN (Length - Sent, (UINTN)NBHTTP_IO_CHUNK_BYTES);
    BOOLEAN  Done  = FALSE;

    ZeroMem (&TxData, sizeof (TxData));
    TxData.Push                            = TRUE;
    TxData.Urgent                          = FALSE;
    TxData.DataLength                      = Slice;
    TxData.FragmentCount                   = 1;
    TxData.FragmentTable[0].FragmentLength = Slice;
    TxData.FragmentTable[0].FragmentBuffer = (VOID *)(Data + Sent);

    ZeroMem (&TxTok, sizeof (TxTok));
    Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, NbTokenNotify, &Done, &TxTok.CompletionToken.Event);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    TxTok.CompletionToken.Status = EFI_NOT_READY;
    TxTok.Packet.TxData          = &TxData;

    Status = Tcp4->Transmit (Tcp4, &TxTok);
    if (!EFI_ERROR (Status)) {
      Status = NbWaitTcp4Token (Tcp4, &TxTok.CompletionToken, &Done, DeadlineTimer, CancelCb, CbContext, UserCancelled);
    }

    gBS->CloseEvent (TxTok.CompletionToken.Event);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Sent += Slice;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
NbTcp4RecvChunk (
  IN  EFI_TCP4_PROTOCOL     *Tcp4,
  OUT UINT8                 *Buf,
  IN  UINTN                 MaxLen,
  OUT UINTN                 *OutLen,
  IN  EFI_EVENT             DeadlineTimer,
  IN  AGENT_HTTP_CANCEL_CB  CancelCb OPTIONAL,
  IN  VOID                  *CbContext OPTIONAL,
  OUT BOOLEAN               *UserCancelled
  )
{
  EFI_TCP4_IO_TOKEN      RxTok;
  EFI_TCP4_RECEIVE_DATA  RxData;
  BOOLEAN                Done = FALSE;
  EFI_STATUS             Status;

  *OutLen = 0;
  ZeroMem (&RxData, sizeof (RxData));
  RxData.UrgentFlag                      = FALSE;
  RxData.DataLength                      = (UINT32)MaxLen;
  RxData.FragmentCount                   = 1;
  RxData.FragmentTable[0].FragmentLength = (UINT32)MaxLen;
  RxData.FragmentTable[0].FragmentBuffer = Buf;

  ZeroMem (&RxTok, sizeof (RxTok));
  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, NbTokenNotify, &Done, &RxTok.CompletionToken.Event);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  RxTok.CompletionToken.Status = EFI_NOT_READY;
  RxTok.Packet.RxData          = &RxData;

  Status = Tcp4->Receive (Tcp4, &RxTok);
  if (!EFI_ERROR (Status)) {
    Status = NbWaitTcp4Token (Tcp4, &RxTok.CompletionToken, &Done, DeadlineTimer, CancelCb, CbContext, UserCancelled);
  }

  gBS->CloseEvent (RxTok.CompletionToken.Event);
  if (!EFI_ERROR (Status)) {
    *OutLen = (UINTN)RxData.FragmentTable[0].FragmentLength;
  } else if ((Status == EFI_CONNECTION_FIN) && (RxData.FragmentTable[0].FragmentLength > 0)) {
    *OutLen = (UINTN)RxData.FragmentTable[0].FragmentLength;
  }

  return Status;
}

STATIC
EFI_STATUS
NbTcp4RecvExact (
  IN  EFI_TCP4_PROTOCOL     *Tcp4,
  OUT UINT8                 *Buf,
  IN  UINTN                 TargetLen,
  IN  EFI_EVENT             DeadlineTimer,
  IN  AGENT_HTTP_CANCEL_CB  CancelCb OPTIONAL,
  IN  VOID                  *CbContext OPTIONAL,
  OUT BOOLEAN               *UserCancelled
  )
{
  UINTN  Got = 0;

  while (Got < TargetLen) {
    UINTN       Chunk  = 0;
    EFI_STATUS  Status = NbTcp4RecvChunk (
                           Tcp4,
                           Buf + Got,
                           TargetLen - Got,
                           &Chunk,
                           DeadlineTimer,
                           CancelCb,
                           CbContext,
                           UserCancelled
                           );
    Got += Chunk;
    if (EFI_ERROR (Status)) {
      if ((Status == EFI_CONNECTION_FIN) && (Got >= TargetLen)) {
        return EFI_SUCCESS;
      }

      return Status;
    }

    if (Chunk == 0) {
      return EFI_CONNECTION_FIN;
    }
  }

  return EFI_SUCCESS;
}

STATIC
VOID
NbTcp4Close (
  IN EFI_TCP4_PROTOCOL  *Tcp4
  )
{
  EFI_TCP4_CLOSE_TOKEN  CloseTok;
  BOOLEAN               Done = FALSE;
  EFI_EVENT             CloseTimer = NULL;

  if (Tcp4 == NULL) {
    return;
  }

  ZeroMem (&CloseTok, sizeof (CloseTok));
  if (!EFI_ERROR (gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, NbTokenNotify, &Done, &CloseTok.CompletionToken.Event))) {
    CloseTok.CompletionToken.Status = EFI_NOT_READY;
    CloseTok.AbortOnClose           = TRUE;
    if (!EFI_ERROR (Tcp4->Close (Tcp4, &CloseTok))) {
      if (!EFI_ERROR (NbCreateDeadlineTimer (1, &CloseTimer))) {
        UINTN  Loops = 0;
        while (!Done && (Loops < 100) && !NbIsDeadlineExpired (CloseTimer)) {
          Tcp4->Poll (Tcp4);
          gBS->Stall (1000);
          Loops++;
        }

        NbCloseTimer (&CloseTimer);
      }
    }

    gBS->CloseEvent (CloseTok.CompletionToken.Event);
  }

  Tcp4->Configure (Tcp4, NULL);
}

STATIC
EFI_STATUS
NbTlsBuildResponse (
  IN  EFI_TLS_PROTOCOL  *Tls,
  IN  UINT8             *InBuf OPTIONAL,
  IN  UINTN             InSize,
  OUT UINT8             **OutBuf,
  OUT UINTN             *OutSize
  )
{
  UINT8       *Buf;
  UINTN       BufSz = 4096U;
  EFI_STATUS  Status;

  *OutBuf  = NULL;
  *OutSize = 0;

  Buf = AllocateZeroPool (BufSz);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = Tls->BuildResponsePacket (Tls, InBuf, InSize, Buf, &BufSz);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    FreePool (Buf);
    Buf = AllocateZeroPool (BufSz);
    if (Buf == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    Status = Tls->BuildResponsePacket (Tls, InBuf, InSize, Buf, &BufSz);
  }

  if (EFI_ERROR (Status)) {
    FreePool (Buf);
    return Status;
  }

  if (BufSz == 0) {
    FreePool (Buf);
    return EFI_SUCCESS;
  }

  *OutBuf  = Buf;
  *OutSize = BufSz;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
NbTlsGetSessionState (
  IN  EFI_TLS_PROTOCOL       *Tls,
  OUT EFI_TLS_SESSION_STATE  *OutState
  )
{
  EFI_TLS_SESSION_STATE  State = EfiTlsSessionNotStarted;
  UINTN                  Size  = sizeof (State);
  EFI_STATUS             Status;

  Status = Tls->GetSessionData (Tls, EfiTlsSessionState, &State, &Size);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *OutState = State;
  return EFI_SUCCESS;
}

STATIC
VOID
NbTlsCleanup (
  IN OUT NB_TLS_CTX  *Ctx
  )
{
  if ((Ctx != NULL) && (Ctx->TlsSb != NULL) && (Ctx->TlsChild != NULL)) {
    Ctx->TlsSb->DestroyChild (Ctx->TlsSb, Ctx->TlsChild);
  }

  if (Ctx != NULL) {
    ZeroMem (Ctx, sizeof (*Ctx));
  }
}

STATIC
EFI_STATUS
NbTlsInitAndHandshake (
  IN  EFI_HANDLE            CtrlHandle,
  IN  EFI_TCP4_PROTOCOL     *Tcp4,
  IN  CONST CHAR8           *Host,
  IN  BOOLEAN               EffectiveTlsVerify,
  IN  EFI_EVENT             DeadlineTimer,
  IN  AGENT_HTTP_STAGE_CB   StageCb OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB  CancelCb OPTIONAL,
  IN  VOID                  *CbContext OPTIONAL,
  OUT NB_TLS_CTX            *Ctx,
  OUT BOOLEAN               *UserCancelled
  )
{
  EFI_TLS_CONNECTION_END  ConnEnd;
  EFI_TLS_VERIFY          Verify;
  EFI_TLS_VERIFY_HOST     VerifyHost;
  EFI_TLS_SESSION_STATE   SessState;
  UINT8                   *OutBuf  = NULL;
  UINTN                   OutSize  = 0;
  UINT8                   *RecBuf  = NULL;
  EFI_STATUS              Status;

  ZeroMem (Ctx, sizeof (*Ctx));
  if (StageCb != NULL) {
    StageCb ("TLS handshake...", CbContext);
  }

  Status = gBS->HandleProtocol (CtrlHandle, &gEfiTlsServiceBindingProtocolGuid, (VOID **)&Ctx->TlsSb);
  if (EFI_ERROR (Status) || (Ctx->TlsSb == NULL)) {
    Status = gBS->LocateProtocol (&gEfiTlsServiceBindingProtocolGuid, NULL, (VOID **)&Ctx->TlsSb);
    if (EFI_ERROR (Status) || (Ctx->TlsSb == NULL)) {
      return EFI_UNSUPPORTED;
    }
  }

  Status = Ctx->TlsSb->CreateChild (Ctx->TlsSb, &Ctx->TlsChild);
  if (EFI_ERROR (Status) || (Ctx->TlsChild == NULL)) {
    return EFI_UNSUPPORTED;
  }

  Status = gBS->HandleProtocol (Ctx->TlsChild, &gEfiTlsProtocolGuid, (VOID **)&Ctx->Tls);
  if (EFI_ERROR (Status) || (Ctx->Tls == NULL)) {
    NbTlsCleanup (Ctx);
    return EFI_UNSUPPORTED;
  }

  ConnEnd             = EfiTlsClient;
  Verify              = EffectiveTlsVerify ? EFI_TLS_VERIFY_PEER : EFI_TLS_VERIFY_NONE;
  VerifyHost.Flags    = EFI_TLS_VERIFY_FLAG_NONE;
  VerifyHost.HostName = (CHAR8 *)Host;
  SessState           = EfiTlsSessionNotStarted;

  Status = Ctx->Tls->SetSessionData (Ctx->Tls, EfiTlsConnectionEnd, &ConnEnd, sizeof (ConnEnd));
  if (EFI_ERROR (Status)) {
    NbTlsCleanup (Ctx);
    return Status;
  }

  Status = Ctx->Tls->SetSessionData (Ctx->Tls, EfiTlsVerifyMethod, &Verify, sizeof (Verify));
  if (EFI_ERROR (Status)) {
    NbTlsCleanup (Ctx);
    return Status;
  }

  Status = Ctx->Tls->SetSessionData (Ctx->Tls, EfiTlsVerifyHost, &VerifyHost, sizeof (VerifyHost));
  if (EFI_ERROR (Status)) {
    NbLog ("[NBHTTP] TLS VerifyHost -> %r", Status);
    NbTlsCleanup (Ctx);
    return Status;
  }

  Status = Ctx->Tls->SetSessionData (Ctx->Tls, EfiTlsSessionState, &SessState, sizeof (SessState));
  if (EFI_ERROR (Status)) {
    NbTlsCleanup (Ctx);
    return Status;
  }

  if (EffectiveTlsVerify) {
    Status = AgentTlsInjectMemoryBundle (Ctx->TlsChild, TRUE);
    if (EFI_ERROR (Status)) {
      NbLog ("[NBHTTP] TLS CA inject -> %r", Status);
    }
  }

  // Send ClientHello
  Status = NbTlsBuildResponse (Ctx->Tls, NULL, 0, &OutBuf, &OutSize);
  if (EFI_ERROR (Status)) {
    NbLog ("[NBHTTP] TLS ClientHello build -> %r", Status);
    NbTlsCleanup (Ctx);
    return Status;
  }

  if (OutSize > 0) {
    Status = NbTcp4SendAll (Tcp4, OutBuf, OutSize, DeadlineTimer, CancelCb, CbContext, UserCancelled);
    FreePool (OutBuf);
    OutBuf = NULL;
    if (EFI_ERROR (Status)) {
      NbTlsCleanup (Ctx);
      return Status;
    }
  }

  while (TRUE) {
    TLS_RECORD_HEADER  RecHdr;
    UINT16             RecLen;

    Status = NbTlsGetSessionState (Ctx->Tls, &SessState);
    if (EFI_ERROR (Status)) {
      break;
    }

    if (SessState == EfiTlsSessionDataTransferring) {
      Ctx->Active = TRUE;
      return EFI_SUCCESS;
    }

    if (SessState == EfiTlsSessionError) {
      Status = EFI_SECURITY_VIOLATION;
      break;
    }

    Status = NbTcp4RecvExact (Tcp4, (UINT8 *)&RecHdr, sizeof (RecHdr), DeadlineTimer, CancelCb, CbContext, UserCancelled);
    if (EFI_ERROR (Status)) {
      break;
    }

    if (RecHdr.Version.Major != 0x03) {
      Status = EFI_PROTOCOL_ERROR;
      break;
    }

    RecLen = SwapBytes16 (RecHdr.Length);
    if (RecLen > TLS_CIPHERTEXT_RECORD_MAX_PAYLOAD_LENGTH) {
      Status = EFI_PROTOCOL_ERROR;
      break;
    }

    RecBuf = AllocatePool (sizeof (RecHdr) + RecLen);
    if (RecBuf == NULL) {
      Status = EFI_OUT_OF_RESOURCES;
      break;
    }

    CopyMem (RecBuf, &RecHdr, sizeof (RecHdr));
    if (RecLen > 0) {
      Status = NbTcp4RecvExact (Tcp4, RecBuf + sizeof (RecHdr), RecLen, DeadlineTimer, CancelCb, CbContext, UserCancelled);
      if (EFI_ERROR (Status)) {
        FreePool (RecBuf);
        RecBuf = NULL;
        break;
      }
    }

    OutBuf  = NULL;
    OutSize = 0;
    Status  = NbTlsBuildResponse (Ctx->Tls, RecBuf, sizeof (RecHdr) + RecLen, &OutBuf, &OutSize);
    FreePool (RecBuf);
    RecBuf = NULL;
    if (EFI_ERROR (Status)) {
      NbLog ("[NBHTTP] TLS handshake BuildResponse -> %r", Status);
      break;
    }

    if (OutSize > 0) {
      Status = NbTcp4SendAll (Tcp4, OutBuf, OutSize, DeadlineTimer, CancelCb, CbContext, UserCancelled);
      FreePool (OutBuf);
      OutBuf = NULL;
      if (EFI_ERROR (Status)) {
        break;
      }
    }
  }

  if (RecBuf != NULL) {
    FreePool (RecBuf);
  }

  if (OutBuf != NULL) {
    FreePool (OutBuf);
  }

  NbTlsCleanup (Ctx);
  return EFI_ERROR (Status) ? Status : EFI_PROTOCOL_ERROR;
}

STATIC
EFI_STATUS
NbTlsSendAll (
  IN  NB_TLS_CTX            *TlsCtx,
  IN  EFI_TCP4_PROTOCOL     *Tcp4,
  IN  CONST UINT8           *Data,
  IN  UINTN                 Length,
  IN  EFI_EVENT             DeadlineTimer,
  IN  AGENT_HTTP_CANCEL_CB  CancelCb OPTIONAL,
  IN  VOID                  *CbContext OPTIONAL,
  OUT BOOLEAN               *UserCancelled
  )
{
  UINTN       Sent = 0;
  EFI_STATUS  Status;

  while (Sent < Length) {
    UINT16                 Slice = (UINT16)MIN (Length - Sent, (UINTN)TLS_PLAINTEXT_RECORD_MAX_PAYLOAD_LENGTH);
    UINT8                  *PlainRec;
    EFI_TLS_FRAGMENT_DATA  *FragTbl;
    EFI_TLS_FRAGMENT_DATA  *OrigTbl;
    UINT32                 FragCnt;
    UINT32                 Idx;

    PlainRec = AllocatePool (TLS_RECORD_HEADER_LENGTH + Slice);
    if (PlainRec == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    // EDK II TlsDxe EfiTlsEncrypt expects Length in HOST byte order.
    ((TLS_RECORD_HEADER *)PlainRec)->ContentType   = TlsContentTypeApplicationData;
    ((TLS_RECORD_HEADER *)PlainRec)->Version.Major = TLS12_PROTOCOL_VERSION_MAJOR;
    ((TLS_RECORD_HEADER *)PlainRec)->Version.Minor = TLS12_PROTOCOL_VERSION_MINOR;
    ((TLS_RECORD_HEADER *)PlainRec)->Length        = Slice;
    CopyMem (PlainRec + TLS_RECORD_HEADER_LENGTH, Data + Sent, Slice);

    FragTbl = AllocateZeroPool (sizeof (EFI_TLS_FRAGMENT_DATA));
    if (FragTbl == NULL) {
      FreePool (PlainRec);
      return EFI_OUT_OF_RESOURCES;
    }

    FragTbl[0].FragmentLength = TLS_RECORD_HEADER_LENGTH + Slice;
    FragTbl[0].FragmentBuffer = PlainRec;
    OrigTbl                   = FragTbl;
    FragCnt                   = 1;

    Status = TlsCtx->Tls->ProcessPacket (TlsCtx->Tls, &FragTbl, &FragCnt, EfiTlsEncrypt);
    FreePool (PlainRec);
    if (FragTbl != OrigTbl) {
      FreePool (OrigTbl);
    }

    if (EFI_ERROR (Status)) {
      if (FragTbl != NULL) {
        FreePool (FragTbl);
      }

      return Status;
    }

    for (Idx = 0; Idx < FragCnt; Idx++) {
      if ((FragTbl[Idx].FragmentBuffer != NULL) && (FragTbl[Idx].FragmentLength > 0)) {
        if (!EFI_ERROR (Status)) {
          Status = NbTcp4SendAll (
                     Tcp4,
                     (CONST UINT8 *)FragTbl[Idx].FragmentBuffer,
                     FragTbl[Idx].FragmentLength,
                     DeadlineTimer,
                     CancelCb,
                     CbContext,
                     UserCancelled
                     );
        }

        FreePool (FragTbl[Idx].FragmentBuffer);
      }
    }

    FreePool (FragTbl);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Sent += Slice;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
NbTlsRecvPlainChunk (
  IN  NB_TLS_CTX            *TlsCtx,
  IN  EFI_TCP4_PROTOCOL     *Tcp4,
  OUT UINT8                 *OutBuf,
  IN  UINTN                 OutMax,
  OUT UINTN                 *OutLen,
  IN  EFI_EVENT             DeadlineTimer,
  IN  AGENT_HTTP_CANCEL_CB  CancelCb OPTIONAL,
  IN  VOID                  *CbContext OPTIONAL,
  OUT BOOLEAN               *UserCancelled
  )
{
  TLS_RECORD_HEADER      RecHdr;
  UINT16                 RecLen;
  UINT8                  *RecBuf;
  EFI_TLS_FRAGMENT_DATA  *FragTbl;
  EFI_TLS_FRAGMENT_DATA  *OrigTbl;
  UINT32                 FragCnt;
  UINT32                 Idx;
  EFI_STATUS             Status;

  *OutLen = 0;

  while (TRUE) {
    Status = NbTcp4RecvExact (Tcp4, (UINT8 *)&RecHdr, sizeof (RecHdr), DeadlineTimer, CancelCb, CbContext, UserCancelled);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (RecHdr.Version.Major != 0x03) {
      return EFI_PROTOCOL_ERROR;
    }

    RecLen = SwapBytes16 (RecHdr.Length);
    if (RecLen > TLS_CIPHERTEXT_RECORD_MAX_PAYLOAD_LENGTH) {
      return EFI_PROTOCOL_ERROR;
    }

    RecBuf = AllocatePool (sizeof (RecHdr) + RecLen);
    if (RecBuf == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    CopyMem (RecBuf, &RecHdr, sizeof (RecHdr));
    if (RecLen > 0) {
      Status = NbTcp4RecvExact (Tcp4, RecBuf + sizeof (RecHdr), RecLen, DeadlineTimer, CancelCb, CbContext, UserCancelled);
      if (EFI_ERROR (Status)) {
        FreePool (RecBuf);
        return Status;
      }
    }

    if (RecHdr.ContentType == TlsContentTypeApplicationData) {
      FragTbl = AllocateZeroPool (sizeof (EFI_TLS_FRAGMENT_DATA));
      if (FragTbl == NULL) {
        FreePool (RecBuf);
        return EFI_OUT_OF_RESOURCES;
      }

      FragTbl[0].FragmentLength = sizeof (RecHdr) + RecLen;
      FragTbl[0].FragmentBuffer = RecBuf;
      OrigTbl                   = FragTbl;
      FragCnt                   = 1;

      Status = TlsCtx->Tls->ProcessPacket (TlsCtx->Tls, &FragTbl, &FragCnt, EfiTlsDecrypt);
      FreePool (RecBuf);
      if (FragTbl != OrigTbl) {
        FreePool (OrigTbl);
      }

      if (EFI_ERROR (Status)) {
        if (FragTbl != NULL) {
          FreePool (FragTbl);
        }

        return Status;
      }

      {
        UINTN  Copied = 0;
        for (Idx = 0; Idx < FragCnt; Idx++) {
          if ((FragTbl[Idx].FragmentBuffer != NULL) && (FragTbl[Idx].FragmentLength >= TLS_RECORD_HEADER_LENGTH)) {
            TLS_RECORD_HEADER  *PlainHdr = (TLS_RECORD_HEADER *)FragTbl[Idx].FragmentBuffer;
            UINTN              PlainLen  = (UINTN)PlainHdr->Length; // Host order from EDK II TlsDxe
            if (PlainLen > (UINTN)(FragTbl[Idx].FragmentLength - TLS_RECORD_HEADER_LENGTH)) {
              PlainLen = (UINTN)(FragTbl[Idx].FragmentLength - TLS_RECORD_HEADER_LENGTH);
            }

            if ((PlainLen > 0) && (Copied + PlainLen <= OutMax)) {
              CopyMem (OutBuf + Copied, (UINT8 *)FragTbl[Idx].FragmentBuffer + TLS_RECORD_HEADER_LENGTH, PlainLen);
              Copied += PlainLen;
            }
          }

          if (FragTbl[Idx].FragmentBuffer != NULL) {
            FreePool (FragTbl[Idx].FragmentBuffer);
          }
        }

        FreePool (FragTbl);
        if (Copied > 0) {
          *OutLen = Copied;
          return EFI_SUCCESS;
        }

        // Ignore zero-plaintext TLS records (e.g. session tickets) and keep reading.
        continue;
      }
    }

    if (RecHdr.ContentType == TlsContentTypeAlert) {
      UINT8                  *RespBuf  = NULL;
      UINTN                  RespSize  = 0;
      EFI_TLS_SESSION_STATE  SessState = EfiTlsSessionError;

      (VOID)NbTlsBuildResponse (TlsCtx->Tls, RecBuf, sizeof (RecHdr) + RecLen, &RespBuf, &RespSize);
      FreePool (RecBuf);
      if ((RespBuf != NULL) && (RespSize > 0)) {
        (VOID)NbTcp4SendAll (Tcp4, RespBuf, RespSize, DeadlineTimer, CancelCb, CbContext, UserCancelled);
        FreePool (RespBuf);
      }

      (VOID)NbTlsGetSessionState (TlsCtx->Tls, &SessState);
      return (SessState == EfiTlsSessionClosing || SessState == EfiTlsSessionNotStarted)
             ? EFI_CONNECTION_FIN
             : EFI_CONNECTION_RESET;
    }

    // Handshake / ChangeCipherSpec (e.g. post-handshake ticket / alert wrapper).
    {
      UINT8  *RespBuf = NULL;
      UINTN  RespSize = 0;

      (VOID)NbTlsBuildResponse (TlsCtx->Tls, RecBuf, sizeof (RecHdr) + RecLen, &RespBuf, &RespSize);
      FreePool (RecBuf);
      if ((RespBuf != NULL) && (RespSize > 0)) {
        (VOID)NbTcp4SendAll (Tcp4, RespBuf, RespSize, DeadlineTimer, CancelCb, CbContext, UserCancelled);
        FreePool (RespBuf);
      }
    }
  }
}

STATIC
EFI_STATUS
NbDeliverBodyBytes (
  IN OUT NB_BODY_DECODER  *Dec,
  IN     CONST UINT8      *Data,
  IN     UINTN            Len
  )
{
  EFI_STATUS  Status;

  if (Len == 0) {
    return EFI_SUCCESS;
  }

  if (Dec->StreamCb != NULL) {
    Status = Dec->StreamCb ((CONST CHAR8 *)Data, Len, Dec->StreamCtx);
    Dec->StreamedBytes += Len;
    return Status;
  }

  if (Dec->BodyBuf == NULL) {
    return EFI_SUCCESS;
  }

  if (Dec->BodyBuf->Length >= AGENT_HTTP_MAX_BODY_BYTES) {
    Dec->BodyLimitHit = TRUE;
    return EFI_SUCCESS;
  }

  if (Dec->BodyBuf->Length + Len > AGENT_HTTP_MAX_BODY_BYTES) {
    Len               = AGENT_HTTP_MAX_BODY_BYTES - Dec->BodyBuf->Length;
    Dec->BodyLimitHit = TRUE;
  }

  return AgentStrBufAppendLen (Dec->BodyBuf, (CONST CHAR8 *)Data, Len);
}

STATIC
EFI_STATUS
NbParseHexSize (
  IN  CONST CHAR8  *Line,
  OUT UINTN        *OutVal
  )
{
  UINTN        Val = 0;
  CONST CHAR8  *P  = Line;
  BOOLEAN      Any = FALSE;

  while ((*P == ' ') || (*P == '\t')) {
    P++;
  }

  while (*P != '\0') {
    UINTN  D;
    if ((*P >= '0') && (*P <= '9')) {
      D = (UINTN)(*P - '0');
    } else if ((*P >= 'a') && (*P <= 'f')) {
      D = (UINTN)(*P - 'a' + 10);
    } else if ((*P >= 'A') && (*P <= 'F')) {
      D = (UINTN)(*P - 'A' + 10);
    } else if ((*P == ';') || (*P == ' ') || (*P == '\t') || (*P == '\r')) {
      break;
    } else {
      return EFI_PROTOCOL_ERROR;
    }

    Any = TRUE;
    Val = (Val << 4) | D;
    P++;
  }

  if (!Any) {
    return EFI_PROTOCOL_ERROR;
  }

  *OutVal = Val;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
NbFeedBody (
  IN OUT NB_BODY_DECODER  *Dec,
  IN     CONST UINT8      *Data,
  IN     UINTN            Len,
  OUT    BOOLEAN          *OutDone
  )
{
  UINTN       Off = 0;
  EFI_STATUS  Status;

  *OutDone = FALSE;
  if (!Dec->Chunked) {
    UINTN  UseLen = Len;
    if (Dec->HasContentLen && (Dec->Received + UseLen > Dec->ContentLen)) {
      UseLen = Dec->ContentLen - Dec->Received;
    }

    Status = NbDeliverBodyBytes (Dec, Data, UseLen);
    Dec->Received += UseLen;
    if (Status == EFI_END_OF_FILE) {
      *OutDone = TRUE;
      return EFI_END_OF_FILE;
    }

    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (Dec->HasContentLen && (Dec->Received >= Dec->ContentLen)) {
      *OutDone = TRUE;
    }

    return EFI_SUCCESS;
  }

  // HTTP/1.1 Transfer-Encoding: chunked state machine.
  while (Off < Len) {
    switch (Dec->State) {
      case NB_CHUNK_SIZE_LINE:
      {
        CHAR8  Ch = (CHAR8)Data[Off++];
        if (Ch == '\n') {
          UINTN  ChunkSz = 0;
          Dec->SizeLine[Dec->SizeLineLen] = '\0';
          Status = NbParseHexSize (Dec->SizeLine, &ChunkSz);
          Dec->SizeLineLen = 0;
          if (EFI_ERROR (Status)) {
            return Status;
          }

          if (ChunkSz == 0) {
            Dec->State = NB_CHUNK_DONE;
            *OutDone   = TRUE;
            return EFI_SUCCESS;
          }

          Dec->ChunkRemaining = ChunkSz;
          Dec->State          = NB_CHUNK_DATA;
        } else if (Ch != '\r') {
          if (Dec->SizeLineLen + 1 < sizeof (Dec->SizeLine)) {
            Dec->SizeLine[Dec->SizeLineLen++] = Ch;
          }
        }

        break;
      }

      case NB_CHUNK_DATA:
      {
        UINTN  Take = MIN (Len - Off, Dec->ChunkRemaining);
        Status = NbDeliverBodyBytes (Dec, Data + Off, Take);
        Off                 += Take;
        Dec->ChunkRemaining -= Take;
        Dec->Received       += Take;
        if (Status == EFI_END_OF_FILE) {
          *OutDone = TRUE;
          return EFI_END_OF_FILE;
        }

        if (EFI_ERROR (Status)) {
          return Status;
        }

        if (Dec->ChunkRemaining == 0) {
          Dec->State = NB_CHUNK_DATA_CR;
        }

        break;
      }

      case NB_CHUNK_DATA_CR:
      {
        CHAR8  Ch = (CHAR8)Data[Off++];
        if (Ch == '\r') {
          Dec->State = NB_CHUNK_DATA_LF;
        } else if (Ch == '\n') {
          Dec->State = NB_CHUNK_SIZE_LINE;
        }

        break;
      }

      case NB_CHUNK_DATA_LF:
        if (Data[Off] == '\n') {
          Off++;
        }

        Dec->State = NB_CHUNK_SIZE_LINE;
        break;

      case NB_CHUNK_DONE:
      default:
        *OutDone = TRUE;
        return EFI_SUCCESS;
    }
  }

  return EFI_SUCCESS;
}

STATIC
VOID
NbParseResponseHeaders (
  IN  CONST CHAR8  *HdrText,
  IN  UINTN        HdrLen,
  OUT UINTN        *OutStatusCode,
  OUT BOOLEAN      *OutChunked,
  OUT BOOLEAN      *OutHasContentLen,
  OUT UINTN        *OutContentLen
  )
{
  CONST CHAR8  *P   = HdrText;
  CONST CHAR8  *End = HdrText + HdrLen;

  *OutStatusCode    = 0;
  *OutChunked       = FALSE;
  *OutHasContentLen = FALSE;
  *OutContentLen    = 0;

  // Status line: "HTTP/1.x NNN ..."
  while ((P < End) && (*P != ' ')) {
    P++;
  }

  while ((P < End) && (*P == ' ')) {
    P++;
  }

  {
    UINTN  Code = 0;
    UINTN  Digs = 0;
    while ((P < End) && (*P >= '0') && (*P <= '9') && (Digs < 3)) {
      Code = Code * 10U + (UINTN)(*P - '0');
      P++;
      Digs++;
    }

    *OutStatusCode = Code;
  }

  // Advance to first header line
  while ((P < End) && (*P != '\n')) {
    P++;
  }

  if (P < End) {
    P++;
  }

  while (P < End) {
    CONST CHAR8  *LineEnd = P;
    UINTN        LineLen;

    while ((LineEnd < End) && (*LineEnd != '\n')) {
      LineEnd++;
    }

    LineLen = (UINTN)(LineEnd - P);
    while ((LineLen > 0) && (P[LineLen - 1] == '\r')) {
      LineLen--;
    }

    if (LineLen == 0) {
      break;
    }

    if ((LineLen >= 18) && (AgentAsciiStrniCmp (P, "transfer-encoding:", 18) == 0)) {
      CONST CHAR8  *Val = P + 18;
      UINTN        Rem  = LineLen - 18;
      while ((Rem > 0) && ((*Val == ' ') || (*Val == '\t'))) {
        Val++;
        Rem--;
      }

      if ((Rem >= 7) && (AgentAsciiStriStr (Val, "chunked") != NULL) &&
          ((UINTN)(AgentAsciiStriStr (Val, "chunked") - Val) < Rem))
      {
        *OutChunked = TRUE;
      }
    } else if ((LineLen >= 15) && (AgentAsciiStrniCmp (P, "content-length:", 15) == 0)) {
      CONST CHAR8  *Val = P + 15;
      UINTN        Rem  = LineLen - 15;
      UINTN        Len  = 0;
      BOOLEAN      Any  = FALSE;

      while ((Rem > 0) && ((*Val == ' ') || (*Val == '\t'))) {
        Val++;
        Rem--;
      }

      while ((Rem > 0) && (*Val >= '0') && (*Val <= '9')) {
        Any = TRUE;
        Len = Len * 10U + (UINTN)(*Val - '0');
        Val++;
        Rem--;
      }

      if (Any) {
        *OutHasContentLen = TRUE;
        *OutContentLen    = Len;
      }
    }

    P = (LineEnd < End) ? (LineEnd + 1) : End;
  }
}

STATIC
INTN
NbFindHeaderEnd (
  IN CONST CHAR8  *Buf,
  IN UINTN        Len,
  OUT UINTN       *OutSepLen
  )
{
  UINTN  Idx;

  for (Idx = 0; Idx + 3 < Len; Idx++) {
    if ((Buf[Idx] == '\r') && (Buf[Idx + 1] == '\n') && (Buf[Idx + 2] == '\r') && (Buf[Idx + 3] == '\n')) {
      *OutSepLen = 4;
      return (INTN)Idx;
    }
  }

  for (Idx = 0; Idx + 1 < Len; Idx++) {
    if ((Buf[Idx] == '\n') && (Buf[Idx + 1] == '\n')) {
      *OutSepLen = 2;
      return (INTN)Idx;
    }
  }

  *OutSepLen = 0;
  return -1;
}

EFI_STATUS
AgentNonBlockHttpPostStream (
  IN  CONST AGENT_CONFIG     *Config,
  IN  CONST CHAR8            *EffectiveUrl,
  IN  CONST CHAR8            *OrigUrl,
  IN  BOOLEAN                UsingProxy,
  IN  BOOLEAN                EffectiveTlsVerify,
  IN  CONST CHAR8            *BearerToken OPTIONAL,
  IN  CONST CHAR8            *JsonBody OPTIONAL,
  IN  UINTN                  JsonBodyLen,
  IN  AGENT_HTTP_STAGE_CB    StageCb       OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB   CancelCb      OPTIONAL,
  IN  VOID                   *CbContext    OPTIONAL,
  IN  AGENT_HTTP_STREAM_CB   StreamCb      OPTIONAL,
  IN  VOID                   *StreamContext OPTIONAL,
  OUT AGENT_HTTP_RESPONSE    *Response
  )
{
  NB_PARSED_URL                 Parsed;
  EFI_SERVICE_BINDING_PROTOCOL  *TcpSb     = NULL;
  EFI_HANDLE                    CtrlHandle = NULL;
  EFI_IPv4_ADDRESS              RemoteIp;
  AGENT_STRBUF                  ReqBuf;
  AGENT_STRBUF                  HdrBuf;
  AGENT_STRBUF                  BodyBuf;
  UINT8                         *Scratch       = NULL;
  EFI_EVENT                     DeadlineTimer  = NULL;
  UINT32                        OverallSec;
  UINTN                         Attempt;
  BOOLEAN                       UserCancelled  = FALSE;
  EFI_STATUS                    Status         = EFI_SUCCESS;

  if ((Config == NULL) || (EffectiveUrl == NULL) || (Response == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Response, sizeof (*Response));
  ZeroMem (&ReqBuf, sizeof (ReqBuf));
  ZeroMem (&HdrBuf, sizeof (HdrBuf));
  ZeroMem (&BodyBuf, sizeof (BodyBuf));

  Status = NbParseHttpUrl (EffectiveUrl, &Parsed);
  if (EFI_ERROR (Status)) {
    return (Status == EFI_UNSUPPORTED) ? EFI_UNSUPPORTED : Status;
  }

  Status = NbSelectTcp4Controller (&TcpSb, &CtrlHandle);
  if (EFI_ERROR (Status)) {
    return EFI_UNSUPPORTED;
  }

  OverallSec = (Config->TimeoutSec < 30U) ? 30U : Config->TimeoutSec;
  Status     = NbCreateDeadlineTimer (OverallSec, &DeadlineTimer);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = NbResolveHostIpv4 (Config, CtrlHandle, Parsed.Host, StageCb, CancelCb, CbContext, &RemoteIp, &UserCancelled);
  if (UserCancelled) {
    Status = EFI_ABORTED;
    AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
    goto Done;
  }

  if (EFI_ERROR (Status)) {
    if (Status == EFI_UNSUPPORTED) {
      goto Done;
    }

    AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "DNS resolve failed for %a: %r", Parsed.Host, Status);
    goto Done;
  }

  NbLog (
    "[NBHTTP] %a %a (%u.%u.%u.%u:%u) Tls=%u Stream=%u",
    UsingProxy ? "PROXY" : "POST",
    Parsed.Host,
    RemoteIp.Addr[0], RemoteIp.Addr[1], RemoteIp.Addr[2], RemoteIp.Addr[3],
    (UINT32)Parsed.Port,
    Parsed.UseTls ? 1U : 0U,
    (StreamCb != NULL) ? 1U : 0U
    );

  // Build HTTP/1.1 request once.
  Status = AgentStrBufInit (&ReqBuf, JsonBodyLen + 512U);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  AgentStrBufAppendFmt (
    &ReqBuf,
    "POST %a HTTP/1.1\r\n"
    "Host: %a\r\n"
    "Content-Type: application/json\r\n"
    "Accept: %a\r\n"
    "Accept-Encoding: identity\r\n"
    "Content-Length: %u\r\n"
    "Connection: close\r\n"
    "User-Agent: UefiAiAgent/2.3\r\n",
    Parsed.Path,
    Parsed.HostHdr,
    (StreamCb != NULL) ? "text/event-stream" : "application/json",
    (UINT32)JsonBodyLen
    );
  if (UsingProxy && (OrigUrl != NULL)) {
    AgentStrBufAppendFmt (&ReqBuf, "X-Original-Url: %a\r\n", OrigUrl);
  }

  if ((BearerToken != NULL) && (BearerToken[0] != '\0')) {
    AgentStrBufAppendFmt (&ReqBuf, "Authorization: Bearer %a\r\n", BearerToken);
  }

  AgentStrBufAppend (&ReqBuf, "\r\n");
  if ((JsonBody != NULL) && (JsonBodyLen > 0)) {
    AgentStrBufAppendLen (&ReqBuf, JsonBody, JsonBodyLen);
  }

  Scratch = AllocatePool (NBHTTP_IO_CHUNK_BYTES);
  if (Scratch == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  Status = AgentStrBufInit (&HdrBuf, 2048U);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AgentStrBufInit (&BodyBuf, 4096U);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  for (Attempt = 0; Attempt < NBHTTP_MAX_ATTEMPTS; Attempt++) {
    EFI_HANDLE         TcpChild   = NULL;
    EFI_TCP4_PROTOCOL  *Tcp4      = NULL;
    NB_TLS_CTX         TlsCtx;
    NB_BODY_DECODER    Dec;
    BOOLEAN            GotHeaders = FALSE;
    BOOLEAN            MsgDone    = FALSE;
    UINTN              SepLen     = 0;

    ZeroMem (&TlsCtx, sizeof (TlsCtx));
    ZeroMem (&Dec, sizeof (Dec));
    AgentStrBufClear (&HdrBuf);
    AgentStrBufClear (&BodyBuf);
    Response->StatusCode        = 0;
    Response->Truncated         = FALSE;
    Response->TruncateReason[0] = '\0';
    Response->ErrorDetail[0]    = '\0';

    if ((CancelCb != NULL) && CancelCb (CbContext)) {
      Status = EFI_ABORTED;
      AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
      break;
    }

    Status = TcpSb->CreateChild (TcpSb, &TcpChild);
    if (EFI_ERROR (Status) || (TcpChild == NULL)) {
      Status = EFI_UNSUPPORTED;
      break;
    }

    Status = gBS->HandleProtocol (TcpChild, &gEfiTcp4ProtocolGuid, (VOID **)&Tcp4);
    if (EFI_ERROR (Status) || (Tcp4 == NULL)) {
      TcpSb->DestroyChild (TcpSb, TcpChild);
      Status = EFI_UNSUPPORTED;
      break;
    }

    Status = NbTcp4Connect (Config, Tcp4, RemoteIp, Parsed.Port, StageCb, CancelCb, CbContext, &UserCancelled);
    if (UserCancelled) {
      Status = EFI_ABORTED;
      AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
      NbTcp4Close (Tcp4);
      TcpSb->DestroyChild (TcpSb, TcpChild);
      break;
    }

    if (EFI_ERROR (Status)) {
      NbLog ("[NBHTTP] TCP connect failed: %r (attempt=%u)", Status, (UINT32)Attempt);
      NbTcp4Close (Tcp4);
      TcpSb->DestroyChild (TcpSb, TcpChild);
      if ((Attempt + 1 < NBHTTP_MAX_ATTEMPTS) && !NbIsDeadlineExpired (DeadlineTimer)) {
        continue;
      }

      AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "TCP connect failed: %r", Status);
      break;
    }

    if (Parsed.UseTls) {
      Status = NbTlsInitAndHandshake (
                 CtrlHandle,
                 Tcp4,
                 Parsed.Host,
                 EffectiveTlsVerify,
                 DeadlineTimer,
                 StageCb,
                 CancelCb,
                 CbContext,
                 &TlsCtx,
                 &UserCancelled
                 );
      if (UserCancelled) {
        Status = EFI_ABORTED;
        AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
        NbTlsCleanup (&TlsCtx);
        NbTcp4Close (Tcp4);
        TcpSb->DestroyChild (TcpSb, TcpChild);
        break;
      }

      if (Status == EFI_UNSUPPORTED) {
        NbTlsCleanup (&TlsCtx);
        NbTcp4Close (Tcp4);
        TcpSb->DestroyChild (TcpSb, TcpChild);
        break;
      }

      if (EFI_ERROR (Status)) {
        NbLog ("[NBHTTP] TLS handshake failed: %r (attempt=%u)", Status, (UINT32)Attempt);
        NbTlsCleanup (&TlsCtx);
        NbTcp4Close (Tcp4);
        TcpSb->DestroyChild (TcpSb, TcpChild);
        if ((Attempt + 1 < NBHTTP_MAX_ATTEMPTS) &&
            !NbIsDeadlineExpired (DeadlineTimer) &&
            ((Status == EFI_CONNECTION_FIN) || (Status == EFI_CONNECTION_RESET)))
        {
          continue;
        }

        AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "TLS handshake failed: %r", Status);
        break;
      }
    }

    if (StageCb != NULL) {
      StageCb ("Sending request...", CbContext);
    }

    if (Parsed.UseTls) {
      Status = NbTlsSendAll (&TlsCtx, Tcp4, (CONST UINT8 *)ReqBuf.Data, ReqBuf.Length, DeadlineTimer, CancelCb, CbContext, &UserCancelled);
    } else {
      Status = NbTcp4SendAll (Tcp4, (CONST UINT8 *)ReqBuf.Data, ReqBuf.Length, DeadlineTimer, CancelCb, CbContext, &UserCancelled);
    }

    if (UserCancelled) {
      Status = EFI_ABORTED;
      AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
      NbTlsCleanup (&TlsCtx);
      NbTcp4Close (Tcp4);
      TcpSb->DestroyChild (TcpSb, TcpChild);
      break;
    }

    if (EFI_ERROR (Status)) {
      NbLog ("[NBHTTP] Send failed: %r (attempt=%u)", Status, (UINT32)Attempt);
      NbTlsCleanup (&TlsCtx);
      NbTcp4Close (Tcp4);
      TcpSb->DestroyChild (TcpSb, TcpChild);
      if ((Attempt + 1 < NBHTTP_MAX_ATTEMPTS) && !NbIsDeadlineExpired (DeadlineTimer)) {
        continue;
      }

      AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP send failed: %r", Status);
      break;
    }

    if (StageCb != NULL) {
      StageCb ("Waiting for AI response...", CbContext);
    }

    // Receive headers (and body) non-blockingly at ~60Hz UI responsiveness.
    Dec.BodyBuf = &BodyBuf;
    while (!MsgDone) {
      UINTN  Got = 0;

      if (Parsed.UseTls) {
        Status = NbTlsRecvPlainChunk (&TlsCtx, Tcp4, Scratch, NBHTTP_IO_CHUNK_BYTES, &Got, DeadlineTimer, CancelCb, CbContext, &UserCancelled);
      } else {
        Status = NbTcp4RecvChunk (Tcp4, Scratch, NBHTTP_IO_CHUNK_BYTES, &Got, DeadlineTimer, CancelCb, CbContext, &UserCancelled);
      }

      if (UserCancelled) {
        Status = EFI_ABORTED;
        AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
        break;
      }

      if (Got > 0) {
        if (!GotHeaders) {
          INTN  SepPos;
          if (HdrBuf.Length + Got > NBHTTP_MAX_HDR_BYTES) {
            Status = EFI_PROTOCOL_ERROR;
            AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP response header too large");
            break;
          }

          AgentStrBufAppendLen (&HdrBuf, (CONST CHAR8 *)Scratch, Got);
          SepPos = NbFindHeaderEnd (HdrBuf.Data, HdrBuf.Length, &SepLen);
          if (SepPos >= 0) {
            UINTN        BodyStart = (UINTN)SepPos + SepLen;
            UINTN        Leftover  = HdrBuf.Length - BodyStart;
            BOOLEAN      Chunked   = FALSE;
            BOOLEAN      HasCl     = FALSE;
            UINTN        ClVal     = 0;
            UINTN        Code      = 0;
            EFI_STATUS   FeedSt;

            NbParseResponseHeaders (HdrBuf.Data, (UINTN)SepPos, &Code, &Chunked, &HasCl, &ClVal);
            Response->StatusCode = Code;
            Dec.Chunked          = Chunked;
            Dec.HasContentLen    = HasCl;
            Dec.ContentLen       = ClVal;
            Dec.StreamCb         = ((Code >= 200) && (Code < 300)) ? StreamCb : NULL;
            Dec.StreamCtx        = StreamContext;
            GotHeaders           = TRUE;

            if (Leftover > 0) {
              FeedSt = NbFeedBody (&Dec, (CONST UINT8 *)(HdrBuf.Data + BodyStart), Leftover, &MsgDone);
              if (FeedSt == EFI_END_OF_FILE) {
                Status  = EFI_SUCCESS;
                MsgDone = TRUE;
              } else if (EFI_ERROR (FeedSt)) {
                Status = FeedSt;
                AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP body parse error: %r", FeedSt);
                break;
              }
            }

            if (MsgDone) {
              Status = EFI_SUCCESS;
              break;
            }

            if (Dec.HasContentLen && (Dec.ContentLen == 0)) {
              MsgDone = TRUE;
              Status  = EFI_SUCCESS;
              break;
            }
          }
        } else {
          EFI_STATUS  FeedSt = NbFeedBody (&Dec, Scratch, Got, &MsgDone);
          if (FeedSt == EFI_END_OF_FILE) {
            Status  = EFI_SUCCESS;
            MsgDone = TRUE;
            break;
          }

          if (EFI_ERROR (FeedSt)) {
            Status = FeedSt;
            AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP body parse error: %r", FeedSt);
            break;
          }
        }
      }

      if (MsgDone) {
        Status = EFI_SUCCESS;
        break;
      }

      if (EFI_ERROR (Status)) {
        if (GotHeaders && ((BodyBuf.Length > 0) || (Dec.StreamedBytes > 0) || (Status == EFI_CONNECTION_FIN))) {
          BOOLEAN  Complete = (!Dec.Chunked && !Dec.HasContentLen && (Status == EFI_CONNECTION_FIN)) ||
                              (Dec.HasContentLen && (Dec.Received >= Dec.ContentLen));
          if (!Complete && !Dec.BodyLimitHit) {
            Response->Truncated = TRUE;
            AsciiSPrint (Response->TruncateReason, sizeof (Response->TruncateReason), "Stream ended early: %r", Status);
          }

          Status = EFI_SUCCESS;
          break;
        }

        break;
      }

      if (Got == 0) {
        if (GotHeaders && ((BodyBuf.Length > 0) || (Dec.StreamedBytes > 0))) {
          Status = EFI_SUCCESS;
        } else {
          Status = EFI_CONNECTION_FIN;
        }

        break;
      }
    }

    NbTlsCleanup (&TlsCtx);
    NbTcp4Close (Tcp4);
    TcpSb->DestroyChild (TcpSb, TcpChild);

    if (UserCancelled) {
      break;
    }

    if (!EFI_ERROR (Status)) {
      Response->Body       = BodyBuf.Data;
      Response->BodyLength = BodyBuf.Length;
      BodyBuf.Data         = NULL;
      break;
    }

    if (!GotHeaders &&
        (Dec.StreamedBytes == 0) &&
        (Attempt + 1 < NBHTTP_MAX_ATTEMPTS) &&
        !NbIsDeadlineExpired (DeadlineTimer) &&
        ((Status == EFI_CONNECTION_FIN) || (Status == EFI_CONNECTION_RESET)))
    {
      NbLog ("[NBHTTP] Transient %r before headers -> retry %u", Status, (UINT32)(Attempt + 1));
      continue;
    }

    if (Response->ErrorDetail[0] == '\0') {
      if (Status == EFI_TIMEOUT) {
        AsciiSPrint (
          Response->ErrorDetail,
          sizeof (Response->ErrorDetail),
          "HTTP Response timed out (%us; try /continue or /stream on)",
          OverallSec
          );
      } else {
        AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP transport failed: %r", Status);
      }
    }

    break;
  }

Done:
  NbCloseTimer (&DeadlineTimer);
  if (Scratch != NULL) {
    FreePool (Scratch);
  }

  AgentStrBufFree (&ReqBuf);
  AgentStrBufFree (&HdrBuf);
  AgentStrBufFree (&BodyBuf);
  return Status;
}
