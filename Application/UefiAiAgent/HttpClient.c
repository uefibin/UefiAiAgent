/** @file
  Native UEFI HTTP/HTTPS POST client using EFI_HTTP_PROTOCOL & DxeHttpLib.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentHttp.h"
#include "AgentJson.h"
#include "AgentStrings.h"
#include <Protocol/ServiceBinding.h>
#include <Protocol/Http.h>
#include <Protocol/HttpCallback.h>
#include <Protocol/SimpleNetwork.h>
#include <Protocol/Tcp4.h>
#include <Protocol/Tcp6.h>
#include <Protocol/Ip4.h>
#include <Protocol/Ip4Config2.h>
#include <Protocol/Hash2.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/PciIo.h>
#include <Protocol/UsbIo.h>
#include <Library/DevicePathLib.h>
#include <Library/HttpLib.h>
#include <Library/NetLib.h>
#include <Library/PrintLib.h>

extern EFI_HANDLE  gImageHandle;

EFI_STATUS
AgentTlsInjectMemoryBundle (
  IN EFI_HANDLE  HttpChildHandle,
  IN BOOLEAN     TlsVerify
  );

typedef struct {
  EDKII_HTTP_CALLBACK_PROTOCOL    Proto;
  EFI_HANDLE                      HttpChildHandle;
  BOOLEAN                         TlsVerify;
  AGENT_HTTP_STAGE_CB             StageCb;
  VOID                            *CbContext;
  EFI_STATUS                      LastDnsStatus;
  EFI_STATUS                      LastTcpStatus;
  EFI_STATUS                      LastTlsConfigStatus;
  EFI_STATUS                      LastTlsInjectStatus;
  EFI_STATUS                      LastTlsStatus;
  EFI_STATUS                      LastInitSessionStatus;
} AGENT_HTTP_CALLBACK_CTX;

STATIC
VOID
EFIAPI
NetDbgLine (
  IN CONST CHAR8  *Fmt,
  ...
  );

STATIC
VOID
EFIAPI
AgentHttpCallbackNotify (
  IN EDKII_HTTP_CALLBACK_PROTOCOL  *This,
  IN EDKII_HTTP_CALLBACK_EVENT     Event,
  IN EFI_STATUS                    EventStatus
  )
{
  AGENT_HTTP_CALLBACK_CTX  *Ctx;

  Ctx = (AGENT_HTTP_CALLBACK_CTX *)This;
  if (Ctx == NULL) {
    return;
  }

  switch (Event) {
    case HttpEventDns:
      Ctx->LastDnsStatus = EventStatus;
      NetDbgLine ("[HTTP CB] Dns -> %r", EventStatus);
      if (Ctx->StageCb != NULL) {
        Ctx->StageCb (EFI_ERROR (EventStatus) ? "DNS lookup failed" : "DNS resolved", Ctx->CbContext);
      }

      break;

    case HttpEventConnectTcp:
      Ctx->LastTcpStatus = EventStatus;
      NetDbgLine ("[HTTP CB] ConnectTcp -> %r", EventStatus);
      if (Ctx->StageCb != NULL) {
        Ctx->StageCb (EFI_ERROR (EventStatus) ? "TCP connect failed" : "TCP connected", Ctx->CbContext);
      }

      break;

    case HttpEventTlsConfigured:
      Ctx->LastTlsConfigStatus = EventStatus;
      if (!EFI_ERROR (EventStatus) && (Ctx->HttpChildHandle != NULL)) {
        Ctx->LastTlsInjectStatus = AgentTlsInjectMemoryBundle (Ctx->HttpChildHandle, Ctx->TlsVerify);
      }

      NetDbgLine (
        "[HTTP CB] TlsConfigured -> %r (Verify=%u Inject=%r)",
        EventStatus,
        Ctx->TlsVerify ? 1U : 0U,
        Ctx->LastTlsInjectStatus
        );
      if (Ctx->StageCb != NULL) {
        Ctx->StageCb (EFI_ERROR (EventStatus) ? "TLS configure failed" : "TLS handshake...", Ctx->CbContext);
      }

      break;

    case HttpEventTlsConnectSession:
      Ctx->LastTlsStatus = EventStatus;
      NetDbgLine ("[HTTP CB] TlsConnectSession -> %r", EventStatus);
      if (Ctx->StageCb != NULL) {
        Ctx->StageCb (EFI_ERROR (EventStatus) ? "TLS verify/handshake failed" : "TLS connected, sending...", Ctx->CbContext);
      }

      break;

    case HttpEventInitSession:
      Ctx->LastInitSessionStatus = EventStatus;
      NetDbgLine ("[HTTP CB] InitSession -> %r", EventStatus);
      if (Ctx->StageCb != NULL) {
        Ctx->StageCb ("Sending HTTPS request...", Ctx->CbContext);
      }

      break;

    default:
      break;
  }
}

STATIC
VOID
EFIAPI
HttpTokenNotifyDummy (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  BOOLEAN  *Flag;

  (VOID)Event;
  Flag = (BOOLEAN *)Context;
  if (Flag != NULL) {
    *Flag = TRUE;
  }
}

typedef struct {
  AGENT_STRBUF          *OutBuf;
  AGENT_HTTP_STREAM_CB  StreamCb;
  VOID                  *StreamCtx;
  UINTN                 StreamedBytes;
} HTTP_BODY_PARSER_CTX;

STATIC
EFI_STATUS
EFIAPI
HttpBodyParserCallback (
  IN HTTP_BODY_PARSE_EVENT  EventType,
  IN CHAR8                  *Data,
  IN UINTN                  Length,
  IN VOID                   *Context
  )
{
  HTTP_BODY_PARSER_CTX  *Ctx;
  EFI_STATUS            Status;

  Ctx = (HTTP_BODY_PARSER_CTX *)Context;
  if ((Ctx == NULL) || (EventType != BodyParseEventOnData) || (Length == 0) || (Data == NULL)) {
    return EFI_SUCCESS;
  }

  Ctx->StreamedBytes += Length;
  if ((Ctx->OutBuf != NULL) && (Ctx->OutBuf->Length + Length <= AGENT_HTTP_MAX_BODY_BYTES)) {
    Status = AgentStrBufAppendLen (Ctx->OutBuf, Data, Length);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  } else if ((Ctx->OutBuf != NULL) && (Ctx->StreamCb == NULL)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  if (Ctx->StreamCb != NULL) {
    Status = Ctx->StreamCb (Data, Length, Ctx->StreamCtx);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  return EFI_SUCCESS;
}

STATIC
VOID
BuildProxyEffectiveUrl (
  IN  CONST CHAR8  *ProxyBase,
  IN  CONST CHAR8  *TargetUrl,
  OUT CHAR8        *OutUrl,
  IN  UINTN        OutSize
  )
{
  UINTN        BaseLen;
  CONST CHAR8  *PathStart = "/";
  CONST CHAR8  *SchemeEnd;

  AsciiSPrint (OutUrl, OutSize, "%a", ProxyBase);
  BaseLen = AsciiStrLen (OutUrl);
  while ((BaseLen > 0) && (OutUrl[BaseLen - 1] == '/')) {
    OutUrl[--BaseLen] = '\0';
  }

  SchemeEnd = AgentAsciiStrStr (TargetUrl, "://");
  if (SchemeEnd != NULL) {
    CONST CHAR8  *Slash = SchemeEnd + 3;
    while ((*Slash != '\0') && (*Slash != '/')) {
      Slash++;
    }

    if (*Slash == '/') {
      PathStart = Slash;
    }
  }

  if (BaseLen + AsciiStrLen (PathStart) < OutSize) {
    CopyMem (OutUrl + BaseLen, PathStart, AsciiStrLen (PathStart) + 1);
  }
}

STATIC
UINTN
MapEfiHttpStatusToInt (
  IN EFI_HTTP_STATUS_CODE  Code
  )
{
  switch (Code) {
    case HTTP_STATUS_100_CONTINUE:                     return 100;
    case HTTP_STATUS_101_SWITCHING_PROTOCOLS:          return 101;
    case HTTP_STATUS_200_OK:                           return 200;
    case HTTP_STATUS_201_CREATED:                      return 201;
    case HTTP_STATUS_202_ACCEPTED:                     return 202;
    case HTTP_STATUS_203_NON_AUTHORITATIVE_INFORMATION:return 203;
    case HTTP_STATUS_204_NO_CONTENT:                   return 204;
    case HTTP_STATUS_205_RESET_CONTENT:                return 205;
    case HTTP_STATUS_206_PARTIAL_CONTENT:              return 206;
    case HTTP_STATUS_300_MULTIPLE_CHOICES:             return 300;
    case HTTP_STATUS_301_MOVED_PERMANENTLY:            return 301;
    case HTTP_STATUS_302_FOUND:                        return 302;
    case HTTP_STATUS_303_SEE_OTHER:                    return 303;
    case HTTP_STATUS_304_NOT_MODIFIED:                 return 304;
    case HTTP_STATUS_305_USE_PROXY:                    return 305;
    case HTTP_STATUS_307_TEMPORARY_REDIRECT:           return 307;
    case HTTP_STATUS_308_PERMANENT_REDIRECT:           return 308;
    case HTTP_STATUS_400_BAD_REQUEST:                  return 400;
    case HTTP_STATUS_401_UNAUTHORIZED:                 return 401;
    case HTTP_STATUS_402_PAYMENT_REQUIRED:             return 402;
    case HTTP_STATUS_403_FORBIDDEN:                    return 403;
    case HTTP_STATUS_404_NOT_FOUND:                    return 404;
    case HTTP_STATUS_405_METHOD_NOT_ALLOWED:           return 405;
    case HTTP_STATUS_406_NOT_ACCEPTABLE:               return 406;
    case HTTP_STATUS_407_PROXY_AUTHENTICATION_REQUIRED:return 407;
    case HTTP_STATUS_408_REQUEST_TIME_OUT:             return 408;
    case HTTP_STATUS_409_CONFLICT:                     return 409;
    case HTTP_STATUS_410_GONE:                         return 410;
    case HTTP_STATUS_411_LENGTH_REQUIRED:              return 411;
    case HTTP_STATUS_412_PRECONDITION_FAILED:          return 412;
    case HTTP_STATUS_413_REQUEST_ENTITY_TOO_LARGE:     return 413;
    case HTTP_STATUS_414_REQUEST_URI_TOO_LARGE:        return 414;
    case HTTP_STATUS_415_UNSUPPORTED_MEDIA_TYPE:       return 415;
    case HTTP_STATUS_416_REQUESTED_RANGE_NOT_SATISFIED:return 416;
    case HTTP_STATUS_417_EXPECTATION_FAILED:           return 417;
    case HTTP_STATUS_429_TOO_MANY_REQUESTS:            return 429;
    case HTTP_STATUS_500_INTERNAL_SERVER_ERROR:        return 500;
    case HTTP_STATUS_501_NOT_IMPLEMENTED:              return 501;
    case HTTP_STATUS_502_BAD_GATEWAY:                  return 502;
    case HTTP_STATUS_503_SERVICE_UNAVAILABLE:          return 503;
    case HTTP_STATUS_504_GATEWAY_TIME_OUT:             return 504;
    case HTTP_STATUS_505_HTTP_VERSION_NOT_SUPPORTED:   return 505;
    default:                                           return 0;
  }
}

STATIC
EFI_STATUS
ExtractHostHeaderFromUrl (
  IN  CONST CHAR8  *Url,
  OUT CHAR8        *HostBuf,
  IN  UINTN        HostBufSize
  )
{
  CONST CHAR8  *Start;
  CONST CHAR8  *End;
  UINTN        Len;

  Start = AgentAsciiStrStr (Url, "://");
  if (Start == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Start += 3;
  End    = Start;
  while ((*End != '\0') && (*End != '/') && (*End != '?') && (*End != '#')) {
    End++;
  }

  Len = (UINTN)(End - Start);
  if ((Len == 0) || (Len >= HostBufSize)) {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (HostBuf, Start, Len);
  HostBuf[Len] = '\0';
  return EFI_SUCCESS;
}

STATIC
VOID
PumpEventsWaitMs (
  IN UINTN  Millisec
  )
{
  EFI_EVENT  Timer;
  UINTN      Idx;

  Timer = NULL;
  if (EFI_ERROR (gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &Timer))) {
    gBS->Stall (Millisec * 1000ULL);
    return;
  }

  gBS->SetTimer (Timer, TimerRelative, (UINT64)Millisec * 10000ULL);
  gBS->WaitForEvent (1, &Timer, &Idx);
  gBS->CloseEvent (Timer);
}

STATIC
BOOLEAN
HasNonZeroIpv4 (
  IN EFI_HANDLE  Handle
  )
{
  EFI_STATUS                      Status;
  EFI_IP4_CONFIG2_PROTOCOL        *Ip4Cfg;
  UINTN                           InfoSize;
  EFI_IP4_CONFIG2_INTERFACE_INFO  *IfInfo;
  BOOLEAN                         Ok;

  Ok     = FALSE;
  Status = gBS->HandleProtocol (Handle, &gEfiIp4Config2ProtocolGuid, (VOID **)&Ip4Cfg);
  if (EFI_ERROR (Status) || (Ip4Cfg == NULL)) {
    return FALSE;
  }

  InfoSize = 0;
  Status   = Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeInterfaceInfo, &InfoSize, NULL);
  if ((Status == EFI_BUFFER_TOO_SMALL) && (InfoSize > 0)) {
    IfInfo = AllocateZeroPool (InfoSize);
    if (IfInfo != NULL) {
      if (!EFI_ERROR (Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeInterfaceInfo, &InfoSize, IfInfo))) {
        if ((IfInfo->StationAddress.Addr[0] != 0) ||
            (IfInfo->StationAddress.Addr[1] != 0) ||
            (IfInfo->StationAddress.Addr[2] != 0) ||
            (IfInfo->StationAddress.Addr[3] != 0))
        {
          Ok = TRUE;
        }
      }

      FreePool (IfInfo);
    }
  }

  return Ok;
}

STATIC UINT32        mLoadedDriverMask  = 0;
STATIC AGENT_STRBUF  mNetDebugLog;
STATIC BOOLEAN       mNetDebugLogInit   = FALSE;
STATIC EFI_HANDLE    mLoadedTcpDxeImg   = NULL;
STATIC EFI_HANDLE    mLoadedHttpDxeImg  = NULL;
STATIC BOOLEAN       mHttpDxeSwapped    = FALSE;
STATIC EFI_HANDLE    mLoadedTlsDxeImg   = NULL;
STATIC BOOLEAN       mTlsDxeSwapped     = FALSE;

STATIC
VOID
NetDbgReset (
  VOID
  )
{
  if (!mNetDebugLogInit) {
    if (!EFI_ERROR (AgentStrBufInit (&mNetDebugLog, 4096))) {
      mNetDebugLogInit = TRUE;
    }
  } else {
    AgentStrBufClear (&mNetDebugLog);
  }
}

STATIC
VOID
EnsureNetDbgReady (
  VOID
  )
{
  if (!mNetDebugLogInit) {
    NetDbgReset ();
  } else if (mNetDebugLog.Length > 24576) {
    AgentStrBufClear (&mNetDebugLog);
  }
}

STATIC
VOID
SaveNetDebugLogToEsp (
  VOID
  )
{
  EFI_STATUS  LogSaveStatus;

  if (mNetDebugLogInit && (mNetDebugLog.Data != NULL) && (mNetDebugLog.Length > 0)) {
    LogSaveStatus = AgentWriteFileToEsp (L"\\EFI\\AiAgent\\netdebug.log", mNetDebugLog.Data, mNetDebugLog.Length);
    DEBUG ((DEBUG_INFO, "[NetDbg] Write \\EFI\\AiAgent\\netdebug.log -> %r\n", LogSaveStatus));
  }
}

STATIC
VOID
EFIAPI
NetDbgLine (
  IN CONST CHAR8  *Fmt,
  ...
  )
{
  VA_LIST  Marker;
  CHAR8    Buf[256];

  if (Fmt == NULL) {
    return;
  }

  VA_START (Marker, Fmt);
  AsciiVSPrint (Buf, sizeof (Buf), Fmt, Marker);
  VA_END (Marker);

  DEBUG ((DEBUG_INFO, "[NetDbg] %a\n", Buf));
  if (mNetDebugLogInit && (mNetDebugLog.Length < 32768)) {
    AgentStrBufAppend (&mNetDebugLog, Buf);
    AgentStrBufAppendChar (&mNetDebugLog, '\n');
  }
}

CONST CHAR8 *
AgentNetGetLastDebugLog (
  VOID
  )
{
  if (!mNetDebugLogInit || (mNetDebugLog.Data == NULL)) {
    return "";
  }

  return mNetDebugLog.Data;
}

VOID
AgentNetSelectBestInterface (
  IN  CONST CHAR8  *NetStatusJson,
  OUT CHAR8        *OutIp,
  IN  UINTN        OutIpSize,
  OUT BOOLEAN      *OutLinkUp,
  OUT BOOLEAN      *OutHttpReady OPTIONAL
  )
{
  JSON_VALUE        *Root   = NULL;
  CONST JSON_VALUE  *Ifaces = NULL;
  UINTN             Count;
  UINTN             Idx;
  CONST CHAR8       *BestIp     = NULL;
  BOOLEAN           BestMedia   = FALSE;
  BOOLEAN           FoundWithIp = FALSE;
  BOOLEAN           FoundUp     = FALSE;
  BOOLEAN           HttpReady   = FALSE;

  if ((OutIp != NULL) && (OutIpSize > 0)) {
    OutIp[0] = '\0';
  }

  if (OutLinkUp != NULL) {
    *OutLinkUp = FALSE;
  }

  if (OutHttpReady != NULL) {
    *OutHttpReady = FALSE;
  }

  if ((NetStatusJson == NULL) || (*NetStatusJson == '\0')) {
    return;
  }

  if (EFI_ERROR (JsonParse (NetStatusJson, AsciiStrLen (NetStatusJson), &Root)) || (Root == NULL)) {
    return;
  }

  JsonGetBool (JsonGetObjectField (Root, "http_ready"), &HttpReady);
  Ifaces = JsonGetObjectField (Root, "interfaces");
  Count  = JsonArrayLen (Ifaces);

  for (Idx = 0; Idx < Count; Idx++) {
    CONST JSON_VALUE  *Iface = JsonArrayGet (Ifaces, Idx);
    CONST CHAR8       *IpStr;
    BOOLEAN           Media = FALSE;
    BOOLEAN           HasIp;

    if (Iface == NULL) {
      continue;
    }

    IpStr = JsonGetString (JsonGetObjectField (Iface, "ipv4"));
    JsonGetBool (JsonGetObjectField (Iface, "media_present"), &Media);
    HasIp = (IpStr != NULL) && (IpStr[0] != '\0') && (AsciiStrCmp (IpStr, "0.0.0.0") != 0);

    if (HasIp) {
      BestIp      = IpStr;
      BestMedia   = TRUE;
      FoundWithIp = TRUE;
      break;
    }

    if (Media && !FoundUp) {
      BestIp    = IpStr;
      BestMedia = TRUE;
      FoundUp   = TRUE;
    } else if ((Idx == 0) && !FoundUp && !FoundWithIp) {
      BestIp    = IpStr;
      BestMedia = Media;
    }
  }

  if ((OutIp != NULL) && (OutIpSize > 0) && (BestIp != NULL)) {
    AsciiSPrint (OutIp, OutIpSize, "%a", BestIp);
  }

  if (OutLinkUp != NULL) {
    *OutLinkUp = BestMedia || FoundWithIp;
  }

  if (OutHttpReady != NULL) {
    *OutHttpReady = HttpReady;
  }

  JsonFree (Root);
}

STATIC
BOOLEAN
HasProtocolInstance (
  IN CONST EFI_GUID  *Guid
  )
{
  VOID  *Proto = NULL;

  if (Guid == NULL) {
    return FALSE;
  }

  return !EFI_ERROR (gBS->LocateProtocol ((EFI_GUID *)Guid, NULL, &Proto));
}

STATIC
UINTN
CountProtocolInstances (
  IN CONST EFI_GUID  *Guid
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  EFI_STATUS  Status;

  if (Guid == NULL) {
    return 0;
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, (EFI_GUID *)Guid, NULL, &Count, &Handles);
  if (Handles != NULL) {
    FreePool (Handles);
  }

  return EFI_ERROR (Status) ? 0 : Count;
}

STATIC
VOID
DumpProtocolCounts (
  IN CONST CHAR8  *Stage
  )
{
  UINTN  Hash2Cnt = CountProtocolInstances (&gEfiHash2ServiceBindingProtocolGuid) +
                    CountProtocolInstances (&gEfiHash2ProtocolGuid);

  NetDbgLine (
    "[%a] UsbIo=%u UsbEth=%u NII=%u SNP=%u MNP=%u Ip4Sb=%u Ip4Cfg2=%u Dhcp4=%u Dpc=%u Hash2=%u Tcp4=%u Dns4=%u HttpUtil=%u Http=%u Tls=%u",
    Stage,
    (UINT32)CountProtocolInstances (&gEfiUsbIoProtocolGuid),
    (UINT32)CountProtocolInstances (&gEdkIIUsbEthProtocolGuid),
    (UINT32)CountProtocolInstances (&gEfiNetworkInterfaceIdentifierProtocolGuid_31),
    (UINT32)CountProtocolInstances (&gEfiSimpleNetworkProtocolGuid),
    (UINT32)CountProtocolInstances (&gEfiManagedNetworkServiceBindingProtocolGuid),
    (UINT32)CountProtocolInstances (&gEfiIp4ServiceBindingProtocolGuid),
    (UINT32)CountProtocolInstances (&gEfiIp4Config2ProtocolGuid),
    (UINT32)CountProtocolInstances (&gEfiDhcp4ServiceBindingProtocolGuid),
    (UINT32)CountProtocolInstances (&gEfiDpcProtocolGuid),
    (UINT32)Hash2Cnt,
    (UINT32)CountProtocolInstances (&gEfiTcp4ServiceBindingProtocolGuid),
    (UINT32)CountProtocolInstances (&gEfiDns4ServiceBindingProtocolGuid),
    (UINT32)CountProtocolInstances (&gEfiHttpUtilitiesProtocolGuid),
    (UINT32)CountProtocolInstances (&gEfiHttpServiceBindingProtocolGuid),
    (UINT32)CountProtocolInstances (&gEfiTlsServiceBindingProtocolGuid)
    );
}

STATIC
VOID
FormatUsbDevicePathNodes (
  IN  EFI_HANDLE  Handle,
  OUT CHAR8       *Out,
  IN  UINTN       OutSize
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *DevPath = NULL;
  EFI_DEVICE_PATH_PROTOCOL  *Node;
  UINTN                     Pos = 0;

  if ((Out == NULL) || (OutSize == 0)) {
    return;
  }

  Out[0] = '-';
  Out[1] = '\0';

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid, (VOID **)&DevPath)) ||
      (DevPath == NULL))
  {
    return;
  }

  for (Node = DevPath; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
    if ((DevicePathType (Node) == MESSAGING_DEVICE_PATH) &&
        (DevicePathSubType (Node) == MSG_USB_DP))
    {
      USB_DEVICE_PATH  *UsbDp = (USB_DEVICE_PATH *)Node;
      CHAR8            Seg[32];
      UINTN            SegLen;
      AsciiSPrint (
        Seg,
        sizeof (Seg),
        "%aUsb(%u,%u)",
        (Pos > 0) ? "/" : "",
        (UINT32)UsbDp->ParentPortNumber,
        (UINT32)UsbDp->InterfaceNumber
        );
      SegLen = AsciiStrLen (Seg);
      if ((Pos + SegLen + 1) < OutSize) {
        CopyMem (Out + Pos, Seg, SegLen + 1);
        Pos += SegLen;
      }
    }
  }
}

STATIC
VOID
DumpUsbDevices (
  IN CONST CHAR8  *Tag
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       Idx;
  EFI_STATUS  Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL) || (Count == 0)) {
    NetDbgLine ("[USB %a] UsbIo handles: 0 (%r)", Tag, Status);
    if (Handles != NULL) {
      FreePool (Handles);
    }

    return;
  }

  NetDbgLine ("[USB %a] UsbIo handles: %u", Tag, (UINT32)Count);
  for (Idx = 0; (Idx < Count) && (Idx < 32); Idx++) {
    EFI_USB_IO_PROTOCOL                   *UsbIo = NULL;
    EFI_USB_DEVICE_DESCRIPTOR             DevDesc;
    EFI_USB_CONFIG_DESCRIPTOR             CfgDesc;
    EFI_USB_INTERFACE_DESCRIPTOR          IfDesc;
    EFI_STATUS                            DevSt;
    EFI_STATUS                            CfgSt;
    EFI_STATUS                            IfSt;
    CHAR8                                 DpBuf[96];
    CHAR8                                 EpBuf[160];
    UINTN                                 EpPos  = 0;
    UINT8                                 EpIdx;
    UINTN                                 ByDrv  = 0;
    EFI_OPEN_PROTOCOL_INFORMATION_ENTRY   *OpenInfo = NULL;
    UINTN                                 OpenCnt   = 0;
    UINTN                                 K;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiUsbIoProtocolGuid, (VOID **)&UsbIo)) || (UsbIo == NULL)) {
      continue;
    }

    ZeroMem (&DevDesc, sizeof (DevDesc));
    ZeroMem (&CfgDesc, sizeof (CfgDesc));
    ZeroMem (&IfDesc, sizeof (IfDesc));

    DevSt = UsbIo->UsbGetDeviceDescriptor (UsbIo, &DevDesc);
    CfgSt = UsbIo->UsbGetConfigDescriptor (UsbIo, &CfgDesc);
    IfSt  = UsbIo->UsbGetInterfaceDescriptor (UsbIo, &IfDesc);

    FormatUsbDevicePathNodes (Handles[Idx], DpBuf, sizeof (DpBuf));

    if (!EFI_ERROR (gBS->OpenProtocolInformation (Handles[Idx], &gEfiUsbIoProtocolGuid, &OpenInfo, &OpenCnt)) &&
        (OpenInfo != NULL))
    {
      for (K = 0; K < OpenCnt; K++) {
        if ((OpenInfo[K].Attributes & EFI_OPEN_PROTOCOL_BY_DRIVER) != 0) {
          ByDrv++;
        }
      }

      FreePool (OpenInfo);
    }

    EpBuf[0] = '-';
    EpBuf[1] = '\0';
    if (!EFI_ERROR (IfSt)) {
      for (EpIdx = 0; (EpIdx < IfDesc.NumEndpoints) && (EpIdx < 8); EpIdx++) {
        EFI_USB_ENDPOINT_DESCRIPTOR  EpDesc;
        if (!EFI_ERROR (UsbIo->UsbGetEndpointDescriptor (UsbIo, EpIdx, &EpDesc))) {
          CHAR8  One[32];
          UINTN  OneLen;
          AsciiSPrint (
            One,
            sizeof (One),
            "%a%02x/%02x/%u",
            (EpPos > 0) ? " " : "",
            (UINT32)EpDesc.EndpointAddress,
            (UINT32)EpDesc.Attributes,
            (UINT32)EpDesc.MaxPacketSize
            );
          OneLen = AsciiStrLen (One);
          if ((EpPos + OneLen + 1) < sizeof (EpBuf)) {
            CopyMem (EpBuf + EpPos, One, OneLen + 1);
            EpPos += OneLen;
          }
        }
      }
    }

    NetDbgLine (
      "  USB[%u] %04X:%04X Dev=%02X/%02X/%02X Cfg=%u/%u If=%u.%u %02X/%02X/%02X Ep=%u ByDrv=%u Path=%a",
      (UINT32)Idx,
      !EFI_ERROR (DevSt) ? (UINT32)DevDesc.IdVendor : 0U,
      !EFI_ERROR (DevSt) ? (UINT32)DevDesc.IdProduct : 0U,
      !EFI_ERROR (DevSt) ? (UINT32)DevDesc.DeviceClass : 0U,
      !EFI_ERROR (DevSt) ? (UINT32)DevDesc.DeviceSubClass : 0U,
      !EFI_ERROR (DevSt) ? (UINT32)DevDesc.DeviceProtocol : 0U,
      !EFI_ERROR (CfgSt) ? (UINT32)CfgDesc.ConfigurationValue : 0U,
      !EFI_ERROR (DevSt) ? (UINT32)DevDesc.NumConfigurations : 0U,
      !EFI_ERROR (IfSt) ? (UINT32)IfDesc.InterfaceNumber : 0U,
      !EFI_ERROR (IfSt) ? (UINT32)IfDesc.AlternateSetting : 0U,
      !EFI_ERROR (IfSt) ? (UINT32)IfDesc.InterfaceClass : 0U,
      !EFI_ERROR (IfSt) ? (UINT32)IfDesc.InterfaceSubClass : 0U,
      !EFI_ERROR (IfSt) ? (UINT32)IfDesc.InterfaceProtocol : 0U,
      !EFI_ERROR (IfSt) ? (UINT32)IfDesc.NumEndpoints : 0U,
      (UINT32)ByDrv,
      DpBuf
      );
    NetDbgLine ("         Eps=[%a] (DevSt=%r CfgSt=%r IfSt=%r)", EpBuf, DevSt, CfgSt, IfSt);
  }

  FreePool (Handles);
}

STATIC
VOID
DumpSnpAndIp4State (
  VOID
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       Idx;
  EFI_STATUS  Status;
  EFI_TIME    Now;

  ZeroMem (&Now, sizeof (Now));
  if (!EFI_ERROR (gRT->GetTime (&Now, NULL))) {
    NetDbgLine (
      "[RTC] %04u-%02u-%02u %02u:%02u:%02u",
      (UINT32)Now.Year,
      (UINT32)Now.Month,
      (UINT32)Now.Day,
      (UINT32)Now.Hour,
      (UINT32)Now.Minute,
      (UINT32)Now.Second
      );
  } else {
    NetDbgLine ("[RTC] GetTime failed");
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleNetworkProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL) || (Count == 0)) {
    NetDbgLine ("[SNP] handles: 0 (%r)", Status);
    if (Handles != NULL) {
      FreePool (Handles);
    }
  } else {
    NetDbgLine ("[SNP] handles: %u", (UINT32)Count);
    for (Idx = 0; (Idx < Count) && (Idx < 16); Idx++) {
      EFI_SIMPLE_NETWORK_PROTOCOL  *Snp = NULL;
      if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimpleNetworkProtocolGuid, (VOID **)&Snp)) &&
          (Snp != NULL) && (Snp->Mode != NULL))
      {
        NetDbgLine (
          "  SNP[%u] MAC=%02X:%02X:%02X:%02X:%02X:%02X State=%u MediaSup=%u Media=%u",
          (UINT32)Idx,
          Snp->Mode->CurrentAddress.Addr[0],
          Snp->Mode->CurrentAddress.Addr[1],
          Snp->Mode->CurrentAddress.Addr[2],
          Snp->Mode->CurrentAddress.Addr[3],
          Snp->Mode->CurrentAddress.Addr[4],
          Snp->Mode->CurrentAddress.Addr[5],
          (UINT32)Snp->Mode->State,
          Snp->Mode->MediaPresentSupported ? 1U : 0U,
          Snp->Mode->MediaPresent ? 1U : 0U
          );
      }
    }

    FreePool (Handles);
  }

  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiIp4Config2ProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL) || (Count == 0)) {
    NetDbgLine ("[IP4CFG2] handles: 0 (%r)", Status);
    if (Handles != NULL) {
      FreePool (Handles);
    }
  } else {
    NetDbgLine ("[IP4CFG2] handles: %u", (UINT32)Count);
    for (Idx = 0; (Idx < Count) && (Idx < 16); Idx++) {
      EFI_IP4_CONFIG2_PROTOCOL        *Ip4Cfg = NULL;
      EFI_IP4_CONFIG2_POLICY          Policy  = Ip4Config2PolicyMax;
      UINTN                           PSize   = sizeof (Policy);
      UINTN                           ISize   = 0;
      EFI_IP4_CONFIG2_INTERFACE_INFO  *IfInfo = NULL;
      EFI_STATUS                      PolSt;
      EFI_STATUS                      InfoSt;

      if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiIp4Config2ProtocolGuid, (VOID **)&Ip4Cfg)) ||
          (Ip4Cfg == NULL))
      {
        continue;
      }

      PolSt  = Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypePolicy, &PSize, &Policy);
      InfoSt = Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeInterfaceInfo, &ISize, NULL);
      if ((InfoSt == EFI_BUFFER_TOO_SMALL) && (ISize > 0)) {
        IfInfo = AllocateZeroPool (ISize);
        if (IfInfo != NULL) {
          InfoSt = Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeInterfaceInfo, &ISize, IfInfo);
        }
      }

      if (!EFI_ERROR (InfoSt) && (IfInfo != NULL)) {
        NetDbgLine (
          "  Ip4Cfg2[%u] Pol=%u(%r) IP=%u.%u.%u.%u Mask=%u.%u.%u.%u",
          (UINT32)Idx,
          (UINT32)Policy,
          PolSt,
          IfInfo->StationAddress.Addr[0],
          IfInfo->StationAddress.Addr[1],
          IfInfo->StationAddress.Addr[2],
          IfInfo->StationAddress.Addr[3],
          IfInfo->SubnetMask.Addr[0],
          IfInfo->SubnetMask.Addr[1],
          IfInfo->SubnetMask.Addr[2],
          IfInfo->SubnetMask.Addr[3]
          );

        {
          UINTN  MaxRoutes = (ISize > sizeof (EFI_IP4_CONFIG2_INTERFACE_INFO))
                             ? ((ISize - sizeof (EFI_IP4_CONFIG2_INTERFACE_INFO)) / sizeof (EFI_IP4_ROUTE_TABLE))
                             : 0;
          UINTN  RouteCnt  = (IfInfo->RouteTableSize <= MaxRoutes)
                             ? (UINTN)IfInfo->RouteTableSize
                             : ((UINTN)IfInfo->RouteTableSize / sizeof (EFI_IP4_ROUTE_TABLE));
          UINTN  RIdx;

          if (RouteCnt > MaxRoutes) {
            RouteCnt = MaxRoutes;
          }

          if ((IfInfo->RouteTable != NULL) && (RouteCnt > 0)) {
            for (RIdx = 0; (RIdx < RouteCnt) && (RIdx < 8); RIdx++) {
              NetDbgLine (
                "    Route[%u] Net=%u.%u.%u.%u/%u.%u.%u.%u GW=%u.%u.%u.%u",
                (UINT32)RIdx,
                IfInfo->RouteTable[RIdx].SubnetAddress.Addr[0],
                IfInfo->RouteTable[RIdx].SubnetAddress.Addr[1],
                IfInfo->RouteTable[RIdx].SubnetAddress.Addr[2],
                IfInfo->RouteTable[RIdx].SubnetAddress.Addr[3],
                IfInfo->RouteTable[RIdx].SubnetMask.Addr[0],
                IfInfo->RouteTable[RIdx].SubnetMask.Addr[1],
                IfInfo->RouteTable[RIdx].SubnetMask.Addr[2],
                IfInfo->RouteTable[RIdx].SubnetMask.Addr[3],
                IfInfo->RouteTable[RIdx].GatewayAddress.Addr[0],
                IfInfo->RouteTable[RIdx].GatewayAddress.Addr[1],
                IfInfo->RouteTable[RIdx].GatewayAddress.Addr[2],
                IfInfo->RouteTable[RIdx].GatewayAddress.Addr[3]
                );
            }
          } else {
            NetDbgLine (
              "    RouteTable: empty (Field=%u Max=%u)",
              (UINT32)IfInfo->RouteTableSize,
              (UINT32)MaxRoutes
              );
          }
        }
      } else {
        NetDbgLine ("  Ip4Cfg2[%u] Pol=%u(%r) GetInfo=%r", (UINT32)Idx, (UINT32)Policy, PolSt, InfoSt);
      }

      {
        UINTN             DnsSize    = 0;
        EFI_IPv4_ADDRESS  *DnsAddrs  = NULL;
        EFI_STATUS        DnsSt;

        DnsSt = Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeDnsServer, &DnsSize, NULL);
        if ((DnsSt == EFI_BUFFER_TOO_SMALL) && (DnsSize >= sizeof (EFI_IPv4_ADDRESS))) {
          DnsAddrs = AllocateZeroPool (DnsSize);
          if (DnsAddrs != NULL) {
            DnsSt = Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeDnsServer, &DnsSize, DnsAddrs);
            if (!EFI_ERROR (DnsSt)) {
              UINTN  DnsCnt = DnsSize / sizeof (EFI_IPv4_ADDRESS);
              UINTN  DIdx;
              for (DIdx = 0; (DIdx < DnsCnt) && (DIdx < 6); DIdx++) {
                NetDbgLine (
                  "    DNS[%u]=%u.%u.%u.%u",
                  (UINT32)DIdx,
                  DnsAddrs[DIdx].Addr[0],
                  DnsAddrs[DIdx].Addr[1],
                  DnsAddrs[DIdx].Addr[2],
                  DnsAddrs[DIdx].Addr[3]
                  );
              }
            } else {
              NetDbgLine ("    DNS=(GetData %r)", DnsSt);
            }

            FreePool (DnsAddrs);
          }
        } else {
          NetDbgLine ("    DNS=(none: %r, size=%u)", DnsSt, (UINT32)DnsSize);
        }
      }

      if (IfInfo != NULL) {
        FreePool (IfInfo);
      }
    }

    FreePool (Handles);
  }
}

STATIC
EFI_STATUS
TryLoadAndStartDriverOnFs (
  IN  EFI_HANDLE    FsHandle,
  IN  CONST CHAR16  *DriverRelPath,
  OUT EFI_STATUS    *OutLoadStatus,
  OUT EFI_STATUS    *OutStartStatus,
  OUT EFI_HANDLE    *OutDriverHandle OPTIONAL
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *DevPath;
  EFI_HANDLE                DriverImg = NULL;
  EFI_STATUS                Status;

  if (OutLoadStatus != NULL) {
    *OutLoadStatus = EFI_NOT_STARTED;
  }

  if (OutStartStatus != NULL) {
    *OutStartStatus = EFI_NOT_STARTED;
  }

  if (OutDriverHandle != NULL) {
    *OutDriverHandle = NULL;
  }

  if ((FsHandle == NULL) || (DriverRelPath == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  DevPath = FileDevicePath (FsHandle, DriverRelPath);
  if (DevPath == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = gBS->LoadImage (FALSE, gImageHandle, DevPath, NULL, 0, &DriverImg);
  FreePool (DevPath);
  if (OutLoadStatus != NULL) {
    *OutLoadStatus = Status;
  }

  if (EFI_ERROR (Status) || (DriverImg == NULL)) {
    return Status;
  }

  Status = gBS->StartImage (DriverImg, NULL, NULL);
  if (OutStartStatus != NULL) {
    *OutStartStatus = Status;
  }

  if (EFI_ERROR (Status)) {
    gBS->UnloadImage (DriverImg);
    return Status;
  }

  if (OutDriverHandle != NULL) {
    *OutDriverHandle = DriverImg;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
LoadDriverFromEspWithHandle (
  IN  UINT32        BitIdx,
  IN  CONST CHAR16  *FileName,
  IN  BOOLEAN       ForceReload,
  OUT EFI_HANDLE    *OutDriverImg OPTIONAL
  )
{
  UINT32                     BitMask;
  CHAR16                     RelPath[96];
  EFI_LOADED_IMAGE_PROTOCOL  *LoadedImg = NULL;
  EFI_HANDLE                 SelfFs     = NULL;
  EFI_HANDLE                 *FsHandles = NULL;
  UINTN                      FsCount    = 0;
  UINTN                      Idx;
  EFI_STATUS                 Status;
  EFI_STATUS                 LoadSt     = EFI_NOT_STARTED;
  EFI_STATUS                 StartSt    = EFI_NOT_STARTED;
  EFI_HANDLE                 DrvHandle  = NULL;

  if (OutDriverImg != NULL) {
    *OutDriverImg = NULL;
  }

  if ((BitIdx >= 32) || (FileName == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  BitMask = (1U << BitIdx);
  if (!ForceReload && ((mLoadedDriverMask & BitMask) != 0)) {
    NetDbgLine ("  Driver %s: cached-loaded", FileName);
    return EFI_SUCCESS;
  }

  UnicodeSPrint (RelPath, sizeof (RelPath), L"\\EFI\\AiAgent\\Drivers\\%s", FileName);

  if (!EFI_ERROR (gBS->HandleProtocol (gImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImg)) &&
      (LoadedImg != NULL) &&
      (LoadedImg->DeviceHandle != NULL))
  {
    SelfFs = LoadedImg->DeviceHandle;
    Status = TryLoadAndStartDriverOnFs (SelfFs, RelPath, &LoadSt, &StartSt, &DrvHandle);
    if (!EFI_ERROR (Status) || (Status == EFI_ALREADY_STARTED)) {
      mLoadedDriverMask |= BitMask;
      if (OutDriverImg != NULL) {
        *OutDriverImg = DrvHandle;
      }

      NetDbgLine ("  Driver %s: OK via SelfFs (Load=%r Start=%r)", FileName, LoadSt, StartSt);
      return EFI_SUCCESS;
    }

    NetDbgLine ("  Driver %s: SelfFs failed (Load=%r Start=%r)", FileName, LoadSt, StartSt);
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &FsCount, &FsHandles);
  if (EFI_ERROR (Status) || (FsHandles == NULL)) {
    NetDbgLine ("  Driver %s: No FS handles (%r)", FileName, Status);
    return EFI_NOT_FOUND;
  }

  for (Idx = 0; Idx < FsCount; Idx++) {
    if (FsHandles[Idx] == SelfFs) {
      continue;
    }

    Status = TryLoadAndStartDriverOnFs (FsHandles[Idx], RelPath, &LoadSt, &StartSt, &DrvHandle);
    if (!EFI_ERROR (Status) || (Status == EFI_ALREADY_STARTED)) {
      mLoadedDriverMask |= BitMask;
      if (OutDriverImg != NULL) {
        *OutDriverImg = DrvHandle;
      }

      NetDbgLine ("  Driver %s: OK via Fs[%u] (Load=%r Start=%r)", FileName, (UINT32)Idx, LoadSt, StartSt);
      FreePool (FsHandles);
      return EFI_SUCCESS;
    }

    NetDbgLine ("  Driver %s: Fs[%u] failed (Load=%r Start=%r)", FileName, (UINT32)Idx, LoadSt, StartSt);
  }

  NetDbgLine ("  Driver %s: NOT LOADED (checked %u FS)", FileName, (UINT32)FsCount);
  FreePool (FsHandles);
  return EFI_NOT_FOUND;
}

STATIC
VOID
LoadDriverFromEspOnce (
  IN UINT32        BitIdx,
  IN CONST CHAR16  *FileName
  )
{
  (VOID)LoadDriverFromEspWithHandle (BitIdx, FileName, FALSE, NULL);
}

STATIC
VOID
DisconnectProtocolDriversForCtrl (
  IN CONST EFI_GUID  *ProtoGuid,
  IN CONST CHAR8     *ProtoName,
  IN EFI_HANDLE      CtrlHandle
  )
{
  EFI_HANDLE                           *Handles  = NULL;
  UINTN                                Cnt       = 0;
  EFI_OPEN_PROTOCOL_INFORMATION_ENTRY  *OpenInfo = NULL;
  UINTN                                OpenCnt   = 0;
  UINTN                                Idx;
  UINTN                                K;
  EFI_STATUS                           Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, (EFI_GUID *)ProtoGuid, NULL, &Cnt, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    NetDbgLine ("  Locate %a handles -> %r (Cnt=%u)", ProtoName, Status, (UINT32)Cnt);
    return;
  }

  for (Idx = 0; Idx < Cnt; Idx++) {
    OpenInfo = NULL;
    OpenCnt  = 0;
    if (!EFI_ERROR (gBS->OpenProtocolInformation (Handles[Idx], (EFI_GUID *)ProtoGuid, &OpenInfo, &OpenCnt)) &&
        (OpenInfo != NULL))
    {
      for (K = 0; K < OpenCnt; K++) {
        if (((OpenInfo[K].Attributes & EFI_OPEN_PROTOCOL_BY_DRIVER) != 0) &&
            (OpenInfo[K].ControllerHandle == CtrlHandle) &&
            (OpenInfo[K].AgentHandle != NULL))
        {
          EFI_STATUS  DiscSt = gBS->DisconnectController (Handles[Idx], OpenInfo[K].AgentHandle, NULL);
          NetDbgLine (
            "  Disconnect %a child=%p agent=%p -> %r",
            ProtoName,
            Handles[Idx],
            OpenInfo[K].AgentHandle,
            DiscSt
            );
        }
      }

      FreePool (OpenInfo);
    }
  }

  FreePool (Handles);
}

STATIC
BOOLEAN
IsFuncPtrInImage (
  IN EFI_HANDLE  ImageHandle,
  IN CONST VOID  *FuncPtr
  )
{
  EFI_LOADED_IMAGE_PROTOCOL  *Img = NULL;
  UINTN                      Base;
  UINTN                      Addr;

  if ((ImageHandle == NULL) || (FuncPtr == NULL)) {
    return FALSE;
  }

  if (EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Img)) ||
      (Img == NULL) || (Img->ImageBase == NULL))
  {
    return FALSE;
  }

  Base = (UINTN)Img->ImageBase;
  Addr = (UINTN)FuncPtr;
  return (Addr >= Base) && (Addr < (Base + (UINTN)Img->ImageSize));
}

STATIC
VOID
LogActiveTcp4States (
  IN CONST CHAR8  *Tag
  )
{
  EFI_HANDLE                   *Handles = NULL;
  UINTN                        Count    = 0;
  UINTN                        Idx;
  AGENT_STRBUF                 Line;
  EFI_TCP4_PROTOCOL            *Tcp4;
  EFI_TCP4_CONNECTION_STATE    State;
  EFI_STATUS                   St;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiTcp4ProtocolGuid, NULL, &Count, &Handles)) ||
      (Handles == NULL))
  {
    NetDbgLine ("[TCP] %a: active Tcp4 handles=0", (Tag != NULL) ? Tag : "state");
    return;
  }

  if (EFI_ERROR (AgentStrBufInit (&Line, 128))) {
    FreePool (Handles);
    return;
  }

  AgentStrBufAppendFmt (&Line, "[TCP] %a: active=%u states=[", (Tag != NULL) ? Tag : "state", (UINT32)Count);
  for (Idx = 0; (Idx < Count) && (Idx < 8U); Idx++) {
    Tcp4  = NULL;
    State = Tcp4StateClosed;
    if (Idx > 0) {
      AgentStrBufAppendChar (&Line, ',');
    }

    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiTcp4ProtocolGuid, (VOID **)&Tcp4)) &&
        (Tcp4 != NULL))
    {
      St = Tcp4->GetModeData (Tcp4, &State, NULL, NULL, NULL, NULL);
      if (!EFI_ERROR (St)) {
        AgentStrBufAppendFmt (&Line, "%u", (UINT32)State);
      } else {
        AgentStrBufAppendFmt (&Line, "err:%r", St);
      }
    } else {
      AgentStrBufAppend (&Line, "?");
    }
  }

  AgentStrBufAppendChar (&Line, ']');
  NetDbgLine ("%a", Line.Data);
  AgentStrBufFree (&Line);
  FreePool (Handles);
}

STATIC
EFI_STATUS
TrySwapFirmwareHttpDxe (
  IN EFI_HANDLE   CtrlHandle,
  IN CONST CHAR8  *Reason
  )
{
  EFI_STATUS                    Status;
  EFI_STATUS                    AfterDiscSt;
  EFI_STATUS                    VerifySt;
  EFI_SERVICE_BINDING_PROTOCOL  *OldHttpSb      = NULL;
  EFI_SERVICE_BINDING_PROTOCOL  *AfterDiscSb    = NULL;
  EFI_SERVICE_BINDING_PROTOCOL  *TestSb         = NULL;
  VOID                          *OldCreateChild = NULL;
  VOID                          *NewCreateChild = NULL;
  BOOLEAN                       InEspImage      = FALSE;
  BOOLEAN                       Swapped;

  if (mHttpDxeSwapped || (CtrlHandle == NULL)) {
    return EFI_ALREADY_STARTED;
  }

  mHttpDxeSwapped = TRUE;
  (VOID)gBS->HandleProtocol (CtrlHandle, &gEfiHttpServiceBindingProtocolGuid, (VOID **)&OldHttpSb);
  if (OldHttpSb != NULL) {
    OldCreateChild = (VOID *)(UINTN)OldHttpSb->CreateChild;
  }

  NetDbgLine (
    "[HTTP] %a -> swapping firmware HttpDxe to ESP HttpDxe.efi",
    (Reason != NULL) ? Reason : "Fallback"
    );
  SaveNetDebugLogToEsp ();

  DisconnectProtocolDriversForCtrl (&gEfiTcp4ProtocolGuid, "Tcp4", CtrlHandle);

  AfterDiscSt = gBS->HandleProtocol (CtrlHandle, &gEfiHttpServiceBindingProtocolGuid, (VOID **)&AfterDiscSb);
  if (!EFI_ERROR (AfterDiscSt)) {
    DisconnectProtocolDriversForCtrl (&gEfiTcp6ProtocolGuid, "Tcp6", CtrlHandle);
    AfterDiscSt = gBS->HandleProtocol (CtrlHandle, &gEfiHttpServiceBindingProtocolGuid, (VOID **)&AfterDiscSb);
  }

  NetDbgLine ("  AfterDisconnect HttpSb -> %r (Old=%p Cur=%p)", AfterDiscSt, OldHttpSb, AfterDiscSb);

  if (!HasProtocolInstance (&gEfiHttpUtilitiesProtocolGuid)) {
    LoadDriverFromEspOnce (13, L"HttpUtilitiesDxe.efi");
  }

  if (mLoadedHttpDxeImg == NULL) {
    Status = LoadDriverFromEspWithHandle (15, L"HttpDxe.efi", TRUE, &mLoadedHttpDxeImg);
    if (EFI_ERROR (Status) || (mLoadedHttpDxeImg == NULL)) {
      NetDbgLine ("  Load ESP HttpDxe.efi failed (%r)", Status);
      return EFI_NOT_FOUND;
    }
  }

  {
    EFI_HANDLE  DriverList[2];
    DriverList[0] = mLoadedHttpDxeImg;
    DriverList[1] = NULL;
    Status = gBS->ConnectController (CtrlHandle, DriverList, NULL, FALSE);
    NetDbgLine ("  ConnectController(Ctrl, ESP HttpDxe) -> %r", Status);
  }

  VerifySt = gBS->HandleProtocol (CtrlHandle, &gEfiHttpServiceBindingProtocolGuid, (VOID **)&TestSb);
  if (!EFI_ERROR (VerifySt) && (TestSb != NULL)) {
    NewCreateChild = (VOID *)(UINTN)TestSb->CreateChild;
  }

  InEspImage = IsFuncPtrInImage (mLoadedHttpDxeImg, NewCreateChild);
  Swapped = (!EFI_ERROR (VerifySt) && (TestSb != NULL) &&
             (InEspImage || ((NewCreateChild != NULL) && (NewCreateChild != OldCreateChild))));
  NetDbgLine (
    "  Verify HttpServiceBinding -> %r (OldFn=%p NewFn=%p InEspImg=%u Swapped=%u)",
    VerifySt,
    OldCreateChild,
    NewCreateChild,
    InEspImage ? 1U : 0U,
    Swapped ? 1U : 0U
    );
  return Swapped ? EFI_SUCCESS : EFI_NOT_FOUND;
}

/**
  Replace firmware TlsDxe service binding handles with ESP TlsDxe.efi when
  firmware TlsDxe rejects UEFI 2.8+ TLS options (e.g. EfiTlsVerifyHost).

  @param[in] Reason  Diagnostic reason string for netdebug.log.

  @retval EFI_SUCCESS          ESP TlsDxe.efi is bound on TlsServiceBinding.
  @retval EFI_ALREADY_STARTED  Swap already attempted.
  @retval EFI_NOT_FOUND        Failed to load or verify ESP TlsDxe.efi.
**/
STATIC
EFI_STATUS
TrySwapFirmwareTlsDxe (
  IN CONST CHAR8  *Reason
  )
{
  EFI_STATUS                    Status;
  EFI_STATUS                    VerifySt;
  EFI_HANDLE                    *Handles        = NULL;
  UINTN                         Count           = 0;
  EFI_HANDLE                    *NewHandles     = NULL;
  UINTN                         NewCount        = 0;
  UINTN                         Idx;
  EFI_SERVICE_BINDING_PROTOCOL  *TestSb         = NULL;
  VOID                          *OldCreateChild = NULL;
  VOID                          *NewCreateChild = NULL;
  BOOLEAN                       InEspImage      = FALSE;
  BOOLEAN                       Swapped;

  if (mTlsDxeSwapped) {
    return EFI_ALREADY_STARTED;
  }

  mTlsDxeSwapped = TRUE;
  NetDbgLine (
    "[TLS] %a -> swapping firmware TlsDxe to ESP TlsDxe.efi",
    (Reason != NULL) ? Reason : "Fallback"
    );

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiTlsServiceBindingProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    for (Idx = 0; Idx < Count; Idx++) {
      EFI_SERVICE_BINDING_PROTOCOL  *OldSb = NULL;
      EFI_STATUS                    HSt;
      EFI_STATUS                    UnSt;

      HSt = gBS->HandleProtocol (Handles[Idx], &gEfiTlsServiceBindingProtocolGuid, (VOID **)&OldSb);
      if (!EFI_ERROR (HSt) && (OldSb != NULL)) {
        if (OldCreateChild == NULL) {
          OldCreateChild = (VOID *)(UINTN)OldSb->CreateChild;
        }

        UnSt = gBS->UninstallMultipleProtocolInterfaces (
                      Handles[Idx],
                      &gEfiTlsServiceBindingProtocolGuid,
                      OldSb,
                      NULL
                      );
        NetDbgLine ("  Uninstall old TlsSb[%u] (%p) -> %r", (UINT32)Idx, Handles[Idx], UnSt);
      }
    }

    FreePool (Handles);
    Handles = NULL;
  } else {
    NetDbgLine ("  Locate old TlsSb -> %r (Cnt=%u)", Status, (UINT32)Count);
  }

  mLoadedTlsDxeImg = NULL;
  Status = LoadDriverFromEspWithHandle (14, L"TlsDxe.efi", TRUE, &mLoadedTlsDxeImg);
  if (EFI_ERROR (Status) || (mLoadedTlsDxeImg == NULL)) {
    NetDbgLine ("  Load ESP TlsDxe.efi failed (%r)", Status);
    return EFI_NOT_FOUND;
  }

  VerifySt = gBS->LocateHandleBuffer (
                    ByProtocol,
                    &gEfiTlsServiceBindingProtocolGuid,
                    NULL,
                    &NewCount,
                    &NewHandles
                    );
  if (!EFI_ERROR (VerifySt) && (NewHandles != NULL)) {
    for (Idx = 0; Idx < NewCount; Idx++) {
      EFI_SERVICE_BINDING_PROTOCOL  *CandSb = NULL;
      if (!EFI_ERROR (gBS->HandleProtocol (NewHandles[Idx], &gEfiTlsServiceBindingProtocolGuid, (VOID **)&CandSb)) &&
          (CandSb != NULL))
      {
        TestSb         = CandSb;
        NewCreateChild = (VOID *)(UINTN)CandSb->CreateChild;
        if (IsFuncPtrInImage (mLoadedTlsDxeImg, NewCreateChild)) {
          InEspImage = TRUE;
          break;
        }
      }
    }

    FreePool (NewHandles);
    NewHandles = NULL;
  }

  Swapped = (!EFI_ERROR (VerifySt) && (TestSb != NULL) &&
             (InEspImage || ((NewCreateChild != NULL) && (NewCreateChild != OldCreateChild))));
  NetDbgLine (
    "  Verify TlsServiceBinding -> %r (Cnt=%u OldFn=%p NewFn=%p InEspImg=%u Swapped=%u)",
    VerifySt,
    (UINT32)NewCount,
    OldCreateChild,
    NewCreateChild,
    InEspImage ? 1U : 0U,
    Swapped ? 1U : 0U
    );
  return Swapped ? EFI_SUCCESS : EFI_NOT_FOUND;
}

STATIC
VOID
ConnectAllProtocolHandles (
  IN CONST EFI_GUID  *Guid
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       Idx;

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, (EFI_GUID *)Guid, NULL, &Count, &Handles)) &&
      (Handles != NULL))
  {
    for (Idx = 0; Idx < Count; Idx++) {
      gBS->ConnectController (Handles[Idx], NULL, NULL, TRUE);
    }

    FreePool (Handles);
  }
}

STATIC
VOID
ExplicitConnectProtocolWithDriver (
  IN CONST EFI_GUID  *CtrlProtoGuid,
  IN CONST CHAR8     *CtrlName,
  IN EFI_HANDLE      DriverImg,
  IN CONST CHAR8     *DriverName
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       Idx;
  EFI_HANDLE  DriverList[2];

  if (DriverImg == NULL) {
    return;
  }

  DriverList[0] = DriverImg;
  DriverList[1] = NULL;

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, (EFI_GUID *)CtrlProtoGuid, NULL, &Count, &Handles)) &&
      (Handles != NULL))
  {
    for (Idx = 0; Idx < Count; Idx++) {
      EFI_STATUS  St = gBS->ConnectController (Handles[Idx], DriverList, NULL, FALSE);
      NetDbgLine ("  Explicit ConnectController(%a[%u], %a) -> %r", CtrlName, (UINT32)Idx, DriverName, St);
    }

    FreePool (Handles);
  }
}

STATIC
VOID
ConnectUsbHostControllersForNet (
  VOID
  )
{
  EFI_HANDLE  *PciHandles = NULL;
  UINTN       PciCount    = 0;
  UINTN       Idx;
  UINTN       UsbHcCount  = 0;

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &PciCount, &PciHandles)) &&
      (PciHandles != NULL))
  {
    for (Idx = 0; Idx < PciCount; Idx++) {
      EFI_PCI_IO_PROTOCOL  *PciIo = NULL;
      UINT8                ClassCode[3];
      if (!EFI_ERROR (gBS->HandleProtocol (PciHandles[Idx], &gEfiPciIoProtocolGuid, (VOID **)&PciIo)) &&
          (PciIo != NULL) &&
          !EFI_ERROR (PciIo->Pci.Read (PciIo, EfiPciIoWidthUint8, 0x09, 3, ClassCode)))
      {
        if ((ClassCode[2] == 0x0C) && (ClassCode[1] == 0x03)) {
          EFI_STATUS  ConnSt = gBS->ConnectController (PciHandles[Idx], NULL, NULL, TRUE);
          UsbHcCount++;
          NetDbgLine (
            "  PCI USB HC[%u] ProgIf=%02X Connect=%r",
            (UINT32)UsbHcCount,
            (UINT32)ClassCode[0],
            ConnSt
            );
        }
      }
    }

    FreePool (PciHandles);
  }

  if (UsbHcCount == 0) {
    NetDbgLine ("  PCI USB HC: none found (PciCount=%u)", (UINT32)PciCount);
  }
}

EFI_STATUS
AgentNetEnsureConnected (
  IN CONST AGENT_CONFIG  *Config
  )
{
  return AgentNetEnsureConnectedEx (Config, FALSE, NULL, NULL, NULL);
}

EFI_STATUS
AgentNetEnsureConnectedEx (
  IN CONST AGENT_CONFIG     *Config,
  IN BOOLEAN                AllowFastPath,
  IN AGENT_HTTP_STAGE_CB    StageCb    OPTIONAL,
  IN AGENT_HTTP_CANCEL_CB   CancelCb   OPTIONAL,
  IN VOID                   *CbContext OPTIONAL
  )
{
  EFI_STATUS                Status;
  EFI_HANDLE                *Handles;
  UINTN                     Count;
  UINTN                     Idx;
  EFI_IP4_CONFIG2_PROTOCOL  *Ip4Cfg;
  EFI_IP4_CONFIG2_POLICY    Policy;
  UINTN                     PolicySize;
  UINTN                     WaitLoops;
  BOOLEAN                   AnyIp;
  BOOLEAN                   UsbDriversTried = FALSE;
  EFI_STATUS                FinalStatus = EFI_NOT_READY;

  NetDbgReset ();
  NetDbgLine ("=== UEFI NET/USB DEBUG ===");
  DumpProtocolCounts ("Init");

  // Fast-path: if HTTP (and TLS when verify is enabled) plus a non-zero IPv4 are already ready,
  // skip redundant USB enumeration, ConnectController calls, and DHCP polling.
  if (AllowFastPath &&
      HasProtocolInstance (&gEfiHttpServiceBindingProtocolGuid) &&
      ((Config == NULL) || !Config->TlsVerify || HasProtocolInstance (&gEfiTlsServiceBindingProtocolGuid)))
  {
    Handles = NULL;
    Count   = 0;
    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiIp4Config2ProtocolGuid, NULL, &Count, &Handles)) &&
        (Handles != NULL))
    {
      AnyIp = FALSE;
      for (Idx = 0; Idx < Count; Idx++) {
        if (HasNonZeroIpv4 (Handles[Idx])) {
          AnyIp = TRUE;
          break;
        }
      }

      FreePool (Handles);
      if (AnyIp) {
        NetDbgLine ("[FastPath] Network stack and IPv4 already ready");
        FinalStatus = EFI_SUCCESS;
        goto DoneSave;
      }
    }
  }

  DumpUsbDevices ("BeforeBind");

  // Phase 1: Ensure USB host controllers and USB networking drivers (RNDIS / CDC-NCM / CDC-ECM) are bound.
  if (StageCb != NULL) {
    StageCb (AgentStr (STRING_TOKEN (STR_STAGE_NET_DRV)), CbContext);
  }

  if (!HasProtocolInstance (&gEfiUsbIoProtocolGuid) || !HasProtocolInstance (&gEfiSimpleNetworkProtocolGuid)) {
    NetDbgLine ("[Phase1] Connecting PCI USB Host Controllers...");
    ConnectUsbHostControllersForNet ();
    PumpEventsWaitMs (50);
  }

  ConnectAllProtocolHandles (&gEfiUsbIoProtocolGuid);

  if (!HasProtocolInstance (&gEfiSimpleNetworkProtocolGuid) ||
      (HasProtocolInstance (&gEfiUsbIoProtocolGuid) && !HasProtocolInstance (&gEdkIIUsbEthProtocolGuid)))
  {
    NetDbgLine ("[Phase1] Loading USB Ethernet drivers from ESP...");
    UsbDriversTried = TRUE;
    LoadDriverFromEspOnce (0, L"UsbRndis.efi");
    LoadDriverFromEspOnce (1, L"UsbCdcNcm.efi");
    LoadDriverFromEspOnce (2, L"UsbCdcEcm.efi");
    LoadDriverFromEspOnce (3, L"NetworkCommon.efi");
    ConnectAllProtocolHandles (&gEfiUsbIoProtocolGuid);
    ConnectAllProtocolHandles (&gEdkIIUsbEthProtocolGuid);
  }

  DumpProtocolCounts ("AfterP1");
  if (UsbDriversTried) {
    DumpUsbDevices ("AfterBind");
  }

  // Phase 2: Connect built-in SNP / UNDI / NII NIC handles so firmware's native stack binds first.
  ConnectAllProtocolHandles (&gEfiSimpleNetworkProtocolGuid);
  ConnectAllProtocolHandles (&gEfiNetworkInterfaceIdentifierProtocolGuid_31);
  DumpProtocolCounts ("AfterP2");

  // Phase 3: Load only missing EDK2 NetworkPkg drivers from \EFI\AiAgent\Drivers\ in dependency order.
  if (!HasProtocolInstance (&gEfiSimpleNetworkProtocolGuid) &&
      HasProtocolInstance (&gEfiNetworkInterfaceIdentifierProtocolGuid_31))
  {
    NetDbgLine ("[Phase3] Loading missing SnpDxe.efi...");
    LoadDriverFromEspOnce (4, L"SnpDxe.efi");
    ConnectAllProtocolHandles (&gEfiNetworkInterfaceIdentifierProtocolGuid_31);
  }

  if (!HasProtocolInstance (&gEfiHttpServiceBindingProtocolGuid) ||
      !HasProtocolInstance (&gEfiTlsServiceBindingProtocolGuid) ||
      !HasProtocolInstance (&gEfiTcp4ServiceBindingProtocolGuid) ||
      !HasProtocolInstance (&gEfiIp4Config2ProtocolGuid))
  {
    if (StageCb != NULL) {
      StageCb (AgentStr (STRING_TOKEN (STR_STAGE_NET_STACK)), CbContext);
    }

    NetDbgLine ("[Phase3] Loading missing NetworkPkg drivers...");
    if (!HasProtocolInstance (&gEfiDpcProtocolGuid)) {
      LoadDriverFromEspOnce (5, L"DpcDxe.efi");
    }

    if (!HasProtocolInstance (&gEfiManagedNetworkServiceBindingProtocolGuid)) {
      LoadDriverFromEspOnce (6, L"MnpDxe.efi");
    }

    if (!HasProtocolInstance (&gEfiArpServiceBindingProtocolGuid)) {
      LoadDriverFromEspOnce (7, L"ArpDxe.efi");
    }

    if (!HasProtocolInstance (&gEfiIp4Config2ProtocolGuid)) {
      LoadDriverFromEspOnce (8, L"Ip4Dxe.efi");
    }

    if (!HasProtocolInstance (&gEfiUdp4ServiceBindingProtocolGuid)) {
      LoadDriverFromEspOnce (9, L"Udp4Dxe.efi");
    }

    if (!HasProtocolInstance (&gEfiDhcp4ServiceBindingProtocolGuid)) {
      LoadDriverFromEspOnce (10, L"Dhcp4Dxe.efi");
    }

    if (!HasProtocolInstance (&gEfiHash2ProtocolGuid) &&
        !HasProtocolInstance (&gEfiHash2ServiceBindingProtocolGuid))
    {
      LoadDriverFromEspOnce (16, L"Hash2DxeCrypto.efi");
    }

    if (!HasProtocolInstance (&gEfiTcp4ServiceBindingProtocolGuid)) {
      LoadDriverFromEspWithHandle (11, L"TcpDxe.efi", FALSE, &mLoadedTcpDxeImg);
    }

    if (!HasProtocolInstance (&gEfiDns4ServiceBindingProtocolGuid)) {
      LoadDriverFromEspOnce (12, L"DnsDxe.efi");
    }

    if (!HasProtocolInstance (&gEfiHttpUtilitiesProtocolGuid)) {
      LoadDriverFromEspOnce (13, L"HttpUtilitiesDxe.efi");
    }

    if (!HasProtocolInstance (&gEfiTlsServiceBindingProtocolGuid)) {
      LoadDriverFromEspOnce (14, L"TlsDxe.efi");
    }

    if (!HasProtocolInstance (&gEfiHttpServiceBindingProtocolGuid)) {
      LoadDriverFromEspWithHandle (15, L"HttpDxe.efi", FALSE, &mLoadedHttpDxeImg);
    }

    ConnectAllProtocolHandles (&gEfiSimpleNetworkProtocolGuid);
    ConnectAllProtocolHandles (&gEfiManagedNetworkServiceBindingProtocolGuid);
    ConnectAllProtocolHandles (&gEfiIp4ServiceBindingProtocolGuid);
    if (!HasProtocolInstance (&gEfiTcp4ServiceBindingProtocolGuid)) {
      ExplicitConnectProtocolWithDriver (&gEfiIp4ServiceBindingProtocolGuid, "Ip4Sb", mLoadedTcpDxeImg, "TcpDxe");
    }

    ConnectAllProtocolHandles (&gEfiTcp4ServiceBindingProtocolGuid);
    if (!HasProtocolInstance (&gEfiHttpServiceBindingProtocolGuid)) {
      ExplicitConnectProtocolWithDriver (&gEfiTcp4ServiceBindingProtocolGuid, "Tcp4Sb", mLoadedHttpDxeImg, "HttpDxe");
    }
  }

  DumpProtocolCounts ("AfterP3");

  // Phase 4: Configure IPv4 policy (DHCP or Static) on all Ip4Config2 handles.
  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiIp4Config2ProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL) || (Count == 0)) {
    NetDbgLine ("[Phase4] No Ip4Config2 handles found (%r)", Status);
    DumpSnpAndIp4State ();
    FinalStatus = EFI_NOT_FOUND;
    goto DoneSave;
  }

  for (Idx = 0; Idx < Count; Idx++) {
    Status = gBS->HandleProtocol (Handles[Idx], &gEfiIp4Config2ProtocolGuid, (VOID **)&Ip4Cfg);
    if (EFI_ERROR (Status) || (Ip4Cfg == NULL)) {
      continue;
    }

    if ((Config != NULL) && Config->UseStaticIp) {
      EFI_IP4_CONFIG2_MANUAL_ADDRESS  ManualAddr;
      EFI_IPv4_ADDRESS                Gw;
      EFI_STATUS                      PolSetSt;
      EFI_STATUS                      AddrSetSt;
      Policy    = Ip4Config2PolicyStatic;
      PolSetSt  = Ip4Cfg->SetData (Ip4Cfg, Ip4Config2DataTypePolicy, sizeof (Policy), &Policy);
      CopyMem (ManualAddr.Address.Addr, Config->LocalIp, 4);
      CopyMem (ManualAddr.SubnetMask.Addr, Config->SubnetMask, 4);
      AddrSetSt = Ip4Cfg->SetData (Ip4Cfg, Ip4Config2DataTypeManualAddress, sizeof (ManualAddr), &ManualAddr);
      if ((Config->GatewayIp[0] | Config->GatewayIp[1] | Config->GatewayIp[2] | Config->GatewayIp[3]) != 0) {
        CopyMem (Gw.Addr, Config->GatewayIp, 4);
        Ip4Cfg->SetData (Ip4Cfg, Ip4Config2DataTypeGateway, sizeof (Gw), &Gw);
      }

      NetDbgLine ("[Phase4] Ip4Cfg2[%u] Static PolSet=%r AddrSet=%r", (UINT32)Idx, PolSetSt, AddrSetSt);
    } else {
      EFI_STATUS  PolGetSt;
      EFI_STATUS  PolSetSt = EFI_SUCCESS;
      PolicySize = sizeof (Policy);
      Policy     = Ip4Config2PolicyMax;
      PolGetSt   = Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypePolicy, &PolicySize, &Policy);
      if (EFI_ERROR (PolGetSt) || (Policy != Ip4Config2PolicyDhcp)) {
        Policy   = Ip4Config2PolicyDhcp;
        PolSetSt = Ip4Cfg->SetData (Ip4Cfg, Ip4Config2DataTypePolicy, sizeof (Policy), &Policy);
      }

      NetDbgLine ("[Phase4] Ip4Cfg2[%u] DHCP PolGet=%r(%u) PolSet=%r", (UINT32)Idx, PolGetSt, (UINT32)Policy, PolSetSt);
    }
  }

  // Poll with WaitForEvent (pumping network timers/DPCs) up to ~8 seconds for DHCP IPv4.
  AnyIp = FALSE;
  for (WaitLoops = 0; WaitLoops < 40; WaitLoops++) {
    for (Idx = 0; Idx < Count; Idx++) {
      if (HasNonZeroIpv4 (Handles[Idx])) {
        AnyIp = TRUE;
        break;
      }
    }

    if (AnyIp) {
      break;
    }

    if ((WaitLoops == 0) || ((WaitLoops % 5) == 0)) {
      if (StageCb != NULL) {
        CHAR8  StageBuf[64];
        AsciiSPrint (
          StageBuf,
          sizeof (StageBuf),
          AgentStr (STRING_TOKEN (STR_STAGE_NET_DHCP_FMT)),
          (UINT32)(WaitLoops / 5 + 1)
          );
        StageCb (StageBuf, CbContext);
      }
    }

    if ((CancelCb != NULL) && CancelCb (CbContext)) {
      NetDbgLine ("[Phase4] DHCP wait cancelled by user");
      FreePool (Handles);
      FinalStatus = EFI_ABORTED;
      goto DoneSave;
    }

    PumpEventsWaitMs (200);
  }

  NetDbgLine (
    "[Phase4] WaitResult AnyIp=%u WaitedMs=%u",
    AnyIp ? 1U : 0U,
    (UINT32)(WaitLoops * 200)
    );
  FreePool (Handles);
  DumpSnpAndIp4State ();
  FinalStatus = AnyIp ? EFI_SUCCESS : EFI_NOT_READY;

DoneSave:
  NetDbgLine ("[Done] AgentNetEnsureConnected -> %r", FinalStatus);
  SaveNetDebugLogToEsp ();

  return FinalStatus;
}

STATIC
EFI_STATUS
SelectHttpServiceBinding (
  OUT EFI_SERVICE_BINDING_PROTOCOL  **OutSb,
  OUT EFI_HANDLE                    *OutControllerHandle
  )
{
  EFI_STATUS                    Status;
  EFI_HANDLE                    *Handles;
  UINTN                         Count;
  UINTN                         Idx;
  EFI_SERVICE_BINDING_PROTOCOL  *Sb;
  EFI_SERVICE_BINDING_PROTOCOL  *FirstSb;
  EFI_HANDLE                    FirstHandle;
  EFI_IP4_CONFIG2_PROTOCOL      *Ip4Cfg;
  EFI_IP4_CONFIG2_INTERFACE_INFO *IfInfo;
  UINTN                         InfoSize;
  EFI_SIMPLE_NETWORK_PROTOCOL   *Snp;

  *OutSb               = NULL;
  *OutControllerHandle = NULL;
  Handles              = NULL;
  Count                = 0;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiHttpServiceBindingProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (EFI_ERROR (Status) || (Count == 0)) {
    return EFI_NOT_FOUND;
  }

  FirstSb     = NULL;
  FirstHandle = NULL;

  for (Idx = 0; Idx < Count; Idx++) {
    Status = gBS->HandleProtocol (Handles[Idx], &gEfiHttpServiceBindingProtocolGuid, (VOID **)&Sb);
    if (EFI_ERROR (Status) || (Sb == NULL)) {
      continue;
    }

    if (FirstSb == NULL) {
      FirstSb     = Sb;
      FirstHandle = Handles[Idx];
    }

    // Prefer an interface that already has link up or configured IPv4.
    Status = gBS->HandleProtocol (Handles[Idx], &gEfiIp4Config2ProtocolGuid, (VOID **)&Ip4Cfg);
    if (!EFI_ERROR (Status) && (Ip4Cfg != NULL)) {
      InfoSize = 0;
      Status   = Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeInterfaceInfo, &InfoSize, NULL);
      if ((Status == EFI_BUFFER_TOO_SMALL) && (InfoSize > 0)) {
        IfInfo = AllocateZeroPool (InfoSize);
        if (IfInfo != NULL) {
          Status = Ip4Cfg->GetData (Ip4Cfg, Ip4Config2DataTypeInterfaceInfo, &InfoSize, IfInfo);
          if (!EFI_ERROR (Status) &&
              ((IfInfo->StationAddress.Addr[0] != 0) ||
               (IfInfo->StationAddress.Addr[1] != 0) ||
               (IfInfo->StationAddress.Addr[2] != 0) ||
               (IfInfo->StationAddress.Addr[3] != 0)))
          {
            FreePool (IfInfo);
            *OutSb               = Sb;
            *OutControllerHandle = Handles[Idx];
            FreePool (Handles);
            return EFI_SUCCESS;
          }

          FreePool (IfInfo);
        }
      }
    }

    Status = gBS->HandleProtocol (Handles[Idx], &gEfiSimpleNetworkProtocolGuid, (VOID **)&Snp);
    if (!EFI_ERROR (Status) && (Snp != NULL) && (Snp->Mode != NULL) && Snp->Mode->MediaPresent) {
      *OutSb               = Sb;
      *OutControllerHandle = Handles[Idx];
      FreePool (Handles);
      return EFI_SUCCESS;
    }
  }

  FreePool (Handles);
  if (FirstSb != NULL) {
    *OutSb               = FirstSb;
    *OutControllerHandle = FirstHandle;
    return EFI_SUCCESS;
  }

  return EFI_NOT_FOUND;
}

EFI_STATUS
AgentNetSwapHttpDxe (
  VOID
  )
{
  EFI_SERVICE_BINDING_PROTOCOL  *Sb         = NULL;
  EFI_HANDLE                    CtrlHandle = NULL;
  EFI_STATUS                    Status;

  EnsureNetDbgReady ();
  NetDbgLine ("--- MANUAL /swaphttp ---");
  Status = SelectHttpServiceBinding (&Sb, &CtrlHandle);
  if (EFI_ERROR (Status) || (CtrlHandle == NULL)) {
    NetDbgLine ("[HTTP] Manual swap: no controller handle (%r)", Status);
    SaveNetDebugLogToEsp ();
    return EFI_NOT_FOUND;
  }

  Status = TrySwapFirmwareHttpDxe (CtrlHandle, "Manual /swaphttp");
  SaveNetDebugLogToEsp ();
  return Status;
}

EFI_STATUS
AgentNetSwapTlsDxe (
  VOID
  )
{
  EFI_STATUS  Status;

  EnsureNetDbgReady ();
  NetDbgLine ("--- MANUAL /swaptls ---");
  Status = TrySwapFirmwareTlsDxe ("Manual /swaptls");
  SaveNetDebugLogToEsp ();
  return Status;
}

STATIC
VOID
FreeHttpHeadersArray (
  IN OUT EFI_HTTP_MESSAGE  *Msg
  )
{
  UINTN  Idx;

  if ((Msg == NULL) || (Msg->Headers == NULL)) {
    return;
  }

  for (Idx = 0; Idx < Msg->HeaderCount; Idx++) {
    if (Msg->Headers[Idx].FieldName != NULL) {
      FreePool (Msg->Headers[Idx].FieldName);
    }

    if (Msg->Headers[Idx].FieldValue != NULL) {
      FreePool (Msg->Headers[Idx].FieldValue);
    }
  }

  FreePool (Msg->Headers);
  Msg->Headers     = NULL;
  Msg->HeaderCount = 0;
}

STATIC
BOOLEAN
IsRetryableHttpTransportError (
  IN EFI_STATUS  Status,
  IN BOOLEAN     IsPlainHttp
  )
{
  if ((Status == EFI_ABORTED) ||
      (Status == EFI_CONNECTION_FIN) ||
      (Status == EFI_CONNECTION_RESET) ||
      (Status == EFI_NO_RESPONSE) ||
      (Status == EFI_PROTOCOL_ERROR))
  {
    return TRUE;
  }

  if (!IsPlainHttp && (Status == EFI_TIMEOUT)) {
    return TRUE;
  }

  return FALSE;
}

STATIC
EFI_STATUS
WaitHttpTokenWithCancel (
  IN  EFI_HTTP_PROTOCOL     *Http,
  IN  EFI_HTTP_TOKEN        *Token,
  IN  BOOLEAN               *DoneFlag,
  IN  UINT32                TimeoutSec,
  IN  AGENT_HTTP_CANCEL_CB  CancelCb OPTIONAL,
  IN  VOID                  *CbContext OPTIONAL,
  OUT BOOLEAN               *OutCancelled OPTIONAL
  )
{
  EFI_STATUS  Status;
  EFI_EVENT   TimeoutEvent;
  UINT32      EffectiveSec;
  UINTN       LoopCount;

  if (OutCancelled != NULL) {
    *OutCancelled = FALSE;
  }

  TimeoutEvent = NULL;
  Status       = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &TimeoutEvent);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  EffectiveSec = (TimeoutSec < 5) ? 5 : TimeoutSec;
  Status       = gBS->SetTimer (TimeoutEvent, TimerRelative, (UINT64)EffectiveSec * 10000000ULL);
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (TimeoutEvent);
    return Status;
  }

  LoopCount = 0;
  while (!(*DoneFlag) && EFI_ERROR (gBS->CheckEvent (TimeoutEvent))) {
    Http->Poll (Http);
    if (*DoneFlag) {
      break;
    }

    // Poll UI mouse/cancel every ~16ms (~60Hz) without hammering network/ConIn.
    if (((LoopCount % 16) == 0) && (CancelCb != NULL) && CancelCb (CbContext)) {
      if (OutCancelled != NULL) {
        *OutCancelled = TRUE;
      }

      Http->Cancel (Http, Token);
      Http->Poll (Http);
      gBS->SetTimer (TimeoutEvent, TimerCancel, 0);
      gBS->CloseEvent (TimeoutEvent);
      return EFI_ABORTED;
    }

    gBS->Stall (1000); // 1ms yield for network stack
    LoopCount++;
  }

  gBS->SetTimer (TimeoutEvent, TimerCancel, 0);
  gBS->CloseEvent (TimeoutEvent);

  if (!(*DoneFlag)) {
    Http->Cancel (Http, Token);
    Http->Poll (Http);
    return EFI_TIMEOUT;
  }

  return Token->Status;
}

EFI_STATUS
AgentHttpPostJson (
  IN  CONST AGENT_CONFIG     *Config,
  IN  CONST CHAR8            *Url,
  IN  CONST CHAR8            *BearerToken,
  IN  CONST CHAR8            *JsonBody,
  IN  UINTN                  JsonBodyLen,
  IN  AGENT_HTTP_STAGE_CB    StageCb    OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB   CancelCb   OPTIONAL,
  IN  VOID                   *CbContext OPTIONAL,
  OUT AGENT_HTTP_RESPONSE    *Response
  )
{
  return AgentHttpPostJsonStream (
           Config,
           Url,
           BearerToken,
           JsonBody,
           JsonBodyLen,
           StageCb,
           CancelCb,
           CbContext,
           NULL,
           NULL,
           Response
           );
}

STATIC
UINT32
ComputeElapsedSecSince (
  IN CONST EFI_TIME  *StartTime,
  IN BOOLEAN         StartValid
  )
{
  EFI_TIME  Now;
  UINT64    StartSec;
  UINT64    NowSec;

  if (!StartValid || (StartTime == NULL)) {
    return 0;
  }

  ZeroMem (&Now, sizeof (Now));
  if (EFI_ERROR (gRT->GetTime (&Now, NULL))) {
    return 0;
  }

  if ((Now.Year != StartTime->Year) || (Now.Month != StartTime->Month)) {
    return 0;
  }

  StartSec = (UINT64)StartTime->Day * 86400ULL +
             (UINT64)StartTime->Hour * 3600ULL +
             (UINT64)StartTime->Minute * 60ULL +
             (UINT64)StartTime->Second;
  NowSec   = (UINT64)Now.Day * 86400ULL +
             (UINT64)Now.Hour * 3600ULL +
             (UINT64)Now.Minute * 60ULL +
             (UINT64)Now.Second;
  if (NowSec < StartSec) {
    return 0;
  }

  return (UINT32)(NowSec - StartSec);
}

VOID
AgentNetDbgLog (
  IN CONST CHAR8  *Line
  )
{
  if ((Line != NULL) && (*Line != '\0')) {
    NetDbgLine ("%a", Line);
  }
}

extern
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
  );

EFI_STATUS
AgentHttpPostJsonStream (
  IN  CONST AGENT_CONFIG     *Config,
  IN  CONST CHAR8            *Url,
  IN  CONST CHAR8            *BearerToken,
  IN  CONST CHAR8            *JsonBody,
  IN  UINTN                  JsonBodyLen,
  IN  AGENT_HTTP_STAGE_CB    StageCb       OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB   CancelCb      OPTIONAL,
  IN  VOID                   *CbContext    OPTIONAL,
  IN  AGENT_HTTP_STREAM_CB   StreamCb      OPTIONAL,
  IN  VOID                   *StreamContext OPTIONAL,
  OUT AGENT_HTTP_RESPONSE    *Response
  )
{
  EFI_STATUS                    Status;
  EFI_SERVICE_BINDING_PROTOCOL  *HttpSb;
  EFI_HANDLE                    CtrlHandle;
  EFI_HANDLE                    SavedCtrlHandle;
  EFI_HANDLE                    HttpChildHandle;
  EFI_HTTP_PROTOCOL             *Http;
  EFI_HTTP_CONFIG_DATA          HttpConfig;
  EFI_HTTPv4_ACCESS_POINT       Ipv4Node;
  EFI_HTTPv6_ACCESS_POINT       Ipv6Node;
  EFI_HTTP_HEADER               ReqHeaders[10];
  UINTN                         ReqHeaderCount;
  CHAR8                         EffectiveUrl[640];
  BOOLEAN                       UsingProxy;
  CHAR8                         HostHdr[256];
  CHAR8                         LenHdr[32];
  CHAR8                         *AuthHdr;
  CHAR16                        *UrlUcs2;
  EFI_HTTP_REQUEST_DATA         ReqData;
  EFI_HTTP_MESSAGE              ReqMsg;
  EFI_HTTP_TOKEN                ReqToken;
  BOOLEAN                       ReqDone;
  EFI_HTTP_RESPONSE_DATA        RspData;
  EFI_HTTP_MESSAGE              RspMsg;
  EFI_HTTP_TOKEN                RspToken;
  BOOLEAN                       RspDone;
  VOID                          *MsgParser;
  UINTN                         ContentLen;
  BOOLEAN                       IdentityMode;
  UINTN                         Received;
  CHAR8                         *RxScratch;
  UINTN                         RxScratchSize;
  AGENT_STRBUF                  BodyBuf;
  HTTP_BODY_PARSER_CTX          ParserCtx;
  AGENT_HTTP_CALLBACK_CTX       CbCtx;
  EFI_HANDLE                    CbHandle;
  BOOLEAN                       CbInstalled;
  EFI_EVENT                     OverallTimer;
  UINT32                        OverallSec;
  EFI_TIME                      PostStartTime;
  BOOLEAN                       HasStartTime;
  UINTN                         Attempt;
  BOOLEAN                       IsPlainHttp;
  BOOLEAN                       EffectiveTlsVerify;
  BOOLEAN                       UserCancelled;
  BOOLEAN                       UsingEspHttpDxe;
  BOOLEAN                       NeedRetryAttempt;
  BOOLEAN                       SwapHttpBeforeRetry;
  BOOLEAN                       SwapHttpAfterCleanup;
  CONST CHAR8                   *SwapHttpReason;
  BOOLEAN                       SwapTlsBeforeRetry;
  EFI_HTTP_TOKEN                BodyTokens[2];
  UINTN                         BodyTokIdx;
  EFI_EVENT                     ActiveBodyEvent;
  EFI_STATUS                    AttemptErrStatus;
  UINTN                         MappedStatus;
  BOOLEAN                       PrematureFin;
  BOOLEAN                       HeaderFailed;
  BOOLEAN                       UseIpv6;

  if ((Config == NULL) || (Url == NULL) || (Response == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Response, sizeof (AGENT_HTTP_RESPONSE));
  ZeroMem (&BodyBuf, sizeof (BodyBuf));
  ZeroMem (&ParserCtx, sizeof (ParserCtx));
  ZeroMem (&ReqToken, sizeof (ReqToken));
  ZeroMem (&RspToken, sizeof (RspToken));
  ZeroMem (&RspMsg, sizeof (RspMsg));
  ZeroMem (&CbCtx, sizeof (CbCtx));

  UsingProxy = (Config->HttpProxy[0] != '\0');
  if (UsingProxy) {
    BuildProxyEffectiveUrl (Config->HttpProxy, Url, EffectiveUrl, sizeof (EffectiveUrl));
  } else {
    AsciiSPrint (EffectiveUrl, sizeof (EffectiveUrl), "%a", Url);
  }

  HttpSb              = NULL;
  CtrlHandle          = NULL;
  SavedCtrlHandle     = NULL;
  HttpChildHandle     = NULL;
  Http                = NULL;
  AuthHdr             = NULL;
  UrlUcs2             = NULL;
  MsgParser           = NULL;
  RxScratch           = NULL;
  OverallTimer        = NULL;
  CbHandle            = NULL;
  CbInstalled         = FALSE;
  IsPlainHttp         = (AgentAsciiStrniCmp (EffectiveUrl, "http://", 7) == 0);
  EffectiveTlsVerify  = Config->TlsVerify;
  UserCancelled       = FALSE;
  UsingEspHttpDxe     = FALSE;
  NeedRetryAttempt     = FALSE;
  SwapHttpBeforeRetry  = FALSE;
  SwapHttpAfterCleanup = FALSE;
  SwapHttpReason       = NULL;
  SwapTlsBeforeRetry   = FALSE;
  BodyTokIdx           = 0;
  ActiveBodyEvent      = NULL;
  ZeroMem (BodyTokens, sizeof (BodyTokens));
  AttemptErrStatus    = EFI_SUCCESS;
  MappedStatus        = 0;
  UseIpv6             = FALSE;
  Status              = EFI_SUCCESS;

  EnsureNetDbgReady ();
  NetDbgLine ("--- HTTP POST ---");
  if (UsingProxy) {
    NetDbgLine ("[HTTP] Via proxy -> %a (Orig=%a)", EffectiveUrl, Url);
  }

  if (!IsPlainHttp && EffectiveTlsVerify) {
    EFI_TIME    Now;
    EFI_STATUS  TimeSt;
    ZeroMem (&Now, sizeof (Now));
    TimeSt = gRT->GetTime (&Now, NULL);
    if (!EFI_ERROR (TimeSt) && (Now.Year < 2024)) {
      EffectiveTlsVerify = FALSE;
      NetDbgLine (
        "[HTTP] WARN: BIOS RTC %04u-%02u-%02u (<2024); auto-relaxing TLS verify to NONE (set BIOS clock!)",
        (UINT32)Now.Year,
        (UINT32)Now.Month,
        (UINT32)Now.Day
        );
    }
  }

  NetDbgLine (
    "[HTTP] POST %a (Body=%uB TlsVerify=%u Effective=%u Timeout=%us Stream=%u)",
    EffectiveUrl,
    (UINT32)JsonBodyLen,
    Config->TlsVerify ? 1U : 0U,
    EffectiveTlsVerify ? 1U : 0U,
    Config->TimeoutSec,
    (StreamCb != NULL) ? 1U : 0U
    );

  if (StageCb != NULL) {
    StageCb ("Locating network stack...", CbContext);
  }

  // Prefer native non-blocking TCP4/TLS/DNS4 HTTP engine so the UI stays 60Hz interactive
  // throughout DNS, TLS handshake, LLM wait, and SSE streaming.
  if (!Config->PreferIpv6) {
    EFI_STATUS  NbSt = AgentNonBlockHttpPostStream (
                         Config,
                         EffectiveUrl,
                         Url,
                         UsingProxy,
                         EffectiveTlsVerify,
                         BearerToken,
                         JsonBody,
                         JsonBodyLen,
                         StageCb,
                         CancelCb,
                         CbContext,
                         StreamCb,
                         StreamContext,
                         Response
                         );
    if (NbSt != EFI_UNSUPPORTED) {
      NetDbgLine (
        "[HTTP] NonBlock -> %r HttpStatus=%u BodyLen=%u Trunc=%u Err=%a",
        NbSt,
        (UINT32)Response->StatusCode,
        (UINT32)Response->BodyLength,
        Response->Truncated ? 1U : 0U,
        (Response->ErrorDetail[0] != '\0') ? Response->ErrorDetail : (Response->Truncated ? Response->TruncateReason : "-")
        );
      SaveNetDebugLogToEsp ();
      return NbSt;
    }

    NetDbgLine ("[HTTP] NonBlock unsupported; falling back to HttpDxe");
  }

  Status = ExtractHostHeaderFromUrl (EffectiveUrl, HostHdr, sizeof (HostHdr));
  if (EFI_ERROR (Status)) {
    AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Invalid URL format");
    NetDbgLine ("[HTTP] ExtractHostHeader -> %r", Status);
    SaveNetDebugLogToEsp ();
    return Status;
  }

  Status = AgentUtf8ToUcs2 (EffectiveUrl, &UrlUcs2);
  if (EFI_ERROR (Status)) {
    NetDbgLine ("[HTTP] AgentUtf8ToUcs2 -> %r", Status);
    SaveNetDebugLogToEsp ();
    return Status;
  }

  AsciiSPrint (LenHdr, sizeof (LenHdr), "%u", (UINT32)JsonBodyLen);
  ReqHeaderCount = 0;
  ReqHeaders[ReqHeaderCount].FieldName  = "Host";
  ReqHeaders[ReqHeaderCount].FieldValue = HostHdr;
  ReqHeaderCount++;
  ReqHeaders[ReqHeaderCount].FieldName  = "Content-Type";
  ReqHeaders[ReqHeaderCount].FieldValue = "application/json";
  ReqHeaderCount++;
  ReqHeaders[ReqHeaderCount].FieldName  = "Accept";
  ReqHeaders[ReqHeaderCount].FieldValue = (StreamCb != NULL) ? "text/event-stream" : "application/json";
  ReqHeaderCount++;
  ReqHeaders[ReqHeaderCount].FieldName  = "Accept-Encoding";
  ReqHeaders[ReqHeaderCount].FieldValue = "identity";
  ReqHeaderCount++;
  ReqHeaders[ReqHeaderCount].FieldName  = "Content-Length";
  ReqHeaders[ReqHeaderCount].FieldValue = LenHdr;
  ReqHeaderCount++;
  ReqHeaders[ReqHeaderCount].FieldName  = "Connection";
  ReqHeaders[ReqHeaderCount].FieldValue = "close";
  ReqHeaderCount++;
  ReqHeaders[ReqHeaderCount].FieldName  = "User-Agent";
  ReqHeaders[ReqHeaderCount].FieldValue = "UefiAiAgent/2.3";
  ReqHeaderCount++;

  if (UsingProxy) {
    ReqHeaders[ReqHeaderCount].FieldName  = "X-Original-Url";
    ReqHeaders[ReqHeaderCount].FieldValue = (CHAR8 *)Url;
    ReqHeaderCount++;
  }

  if ((BearerToken != NULL) && (BearerToken[0] != '\0')) {
    AuthHdr = AllocateZeroPool (AsciiStrLen (BearerToken) + 16);
    if (AuthHdr == NULL) {
      Status = EFI_OUT_OF_RESOURCES;
      goto Cleanup;
    }

    AsciiSPrint (AuthHdr, AsciiStrLen (BearerToken) + 16, "Bearer %a", BearerToken);
    ReqHeaders[ReqHeaderCount].FieldName  = "Authorization";
    ReqHeaders[ReqHeaderCount].FieldValue = AuthHdr;
    ReqHeaderCount++;
  }

  ZeroMem (&ReqData, sizeof (ReqData));
  ReqData.Method = HttpMethodPost;
  ReqData.Url    = UrlUcs2;

  ZeroMem (&ReqMsg, sizeof (ReqMsg));
  ReqMsg.Data.Request = &ReqData;
  ReqMsg.HeaderCount  = ReqHeaderCount;
  ReqMsg.Headers      = ReqHeaders;
  ReqMsg.BodyLength   = JsonBodyLen;
  ReqMsg.Body         = (VOID *)JsonBody;

  RxScratchSize = 32768;
  RxScratch     = AllocateZeroPool (RxScratchSize);
  if (RxScratch == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Cleanup;
  }

  Status = AgentStrBufInit (&BodyBuf, 4096);
  if (EFI_ERROR (Status)) {
    goto Cleanup;
  }

  OverallSec = (Config->TimeoutSec < 30) ? 30 : Config->TimeoutSec;
  Status     = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &OverallTimer);
  if (EFI_ERROR (Status)) {
    goto Cleanup;
  }

  Status = gBS->SetTimer (OverallTimer, TimerRelative, (UINT64)OverallSec * 10000000ULL);
  if (EFI_ERROR (Status)) {
    goto Cleanup;
  }

  ZeroMem (&PostStartTime, sizeof (PostStartTime));
  HasStartTime = !EFI_ERROR (gRT->GetTime (&PostStartTime, NULL));

  for (Attempt = 0; Attempt < 4; Attempt++) {
    UserCancelled       = FALSE;
    UsingEspHttpDxe     = FALSE;
    NeedRetryAttempt    = FALSE;
    SwapHttpBeforeRetry = FALSE;
    SwapHttpReason      = NULL;
    SwapTlsBeforeRetry  = FALSE;
    AttemptErrStatus    = EFI_SUCCESS;
    Response->StatusCode        = 0;
    Response->Truncated         = FALSE;
    Response->TruncateReason[0] = '\0';
    Response->ErrorDetail[0]    = '\0';
    AgentStrBufClear (&BodyBuf);

    if ((CancelCb != NULL) && CancelCb (CbContext)) {
      Status = EFI_ABORTED;
      AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
      goto Cleanup;
    }

    Status = SelectHttpServiceBinding (&HttpSb, &CtrlHandle);
    NetDbgLine ("[HTTP] SelectHttpSb(attempt=%u) -> %r Ctrl=%p", (UINT32)Attempt, Status, CtrlHandle);
    if (EFI_ERROR (Status)) {
      if (StageCb != NULL) {
        StageCb ("Binding UEFI network drivers...", CbContext);
      }

      AgentNetEnsureConnected (Config);
      Status = SelectHttpServiceBinding (&HttpSb, &CtrlHandle);
      NetDbgLine ("[HTTP] SelectHttpSb after reconnect -> %r Ctrl=%p", Status, CtrlHandle);
    }

    if (EFI_ERROR (Status)) {
      AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "No EFI_HTTP_SERVICE_BINDING_PROTOCOL found");
      goto Cleanup;
    }

    SavedCtrlHandle = CtrlHandle;
    UsingEspHttpDxe = (mLoadedHttpDxeImg != NULL) &&
                      IsFuncPtrInImage (mLoadedHttpDxeImg, (VOID *)(UINTN)HttpSb->CreateChild);

    {
      VOID  *DummyProto = NULL;
      NetDbgLine (
        "[HTTP] Ctrl protocols: Ip4Cfg2=%u Tcp4Sb=%u Dns4Sb=%u HttpUtil=%u EspHttp=%u",
        !EFI_ERROR (gBS->HandleProtocol (CtrlHandle, &gEfiIp4Config2ProtocolGuid, &DummyProto)) ? 1U : 0U,
        !EFI_ERROR (gBS->HandleProtocol (CtrlHandle, &gEfiTcp4ServiceBindingProtocolGuid, &DummyProto)) ? 1U : 0U,
        !EFI_ERROR (gBS->HandleProtocol (CtrlHandle, &gEfiDns4ServiceBindingProtocolGuid, &DummyProto)) ? 1U : 0U,
        HasProtocolInstance (&gEfiHttpUtilitiesProtocolGuid) ? 1U : 0U,
        UsingEspHttpDxe ? 1U : 0U
        );
    }

    Status = HttpSb->CreateChild (HttpSb, &HttpChildHandle);
    NetDbgLine ("[HTTP] CreateChild -> %r Child=%p", Status, HttpChildHandle);
    if (EFI_ERROR (Status) || (HttpChildHandle == NULL)) {
      AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP CreateChild failed: %r", Status);
      goto Cleanup;
    }

    Status = gBS->HandleProtocol (HttpChildHandle, &gEfiHttpProtocolGuid, (VOID **)&Http);
    if (EFI_ERROR (Status) || (Http == NULL)) {
      NetDbgLine ("[HTTP] Open EFI_HTTP_PROTOCOL -> %r", Status);
      AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Open EFI_HTTP_PROTOCOL failed: %r", Status);
      goto Cleanup;
    }

    // Register EDKII HTTP callback so we get DNS/TCP/TLS progress & can inject CA / VerifyMethod.
    ZeroMem (&CbCtx, sizeof (CbCtx));
    CbCtx.Proto.Callback         = AgentHttpCallbackNotify;
    CbCtx.HttpChildHandle        = HttpChildHandle;
    CbCtx.TlsVerify              = EffectiveTlsVerify;
    CbCtx.StageCb                = StageCb;
    CbCtx.CbContext              = CbContext;
    CbCtx.LastDnsStatus          = EFI_NOT_STARTED;
    CbCtx.LastTcpStatus          = EFI_NOT_STARTED;
    CbCtx.LastTlsConfigStatus    = EFI_NOT_STARTED;
    CbCtx.LastTlsInjectStatus    = EFI_NOT_STARTED;
    CbCtx.LastTlsStatus          = EFI_NOT_STARTED;
    CbCtx.LastInitSessionStatus  = EFI_NOT_STARTED;
    Status = gBS->InstallMultipleProtocolInterfaces (
                    &CbHandle,
                    &gEdkiiHttpCallbackProtocolGuid,
                    &CbCtx.Proto,
                    NULL
                    );
    if (!EFI_ERROR (Status)) {
      CbInstalled = TRUE;
    }

    ZeroMem (&Ipv4Node, sizeof (Ipv4Node));
    ZeroMem (&Ipv6Node, sizeof (Ipv6Node));
    if (Config->UseStaticIp) {
      Ipv4Node.UseDefaultAddress = FALSE;
      CopyMem (Ipv4Node.LocalAddress.Addr, Config->LocalIp, 4);
      CopyMem (Ipv4Node.LocalSubnet.Addr, Config->SubnetMask, 4);
    } else {
      Ipv4Node.UseDefaultAddress = TRUE;
    }

    UseIpv6 = FALSE;
    if (Config->PreferIpv6) {
      VOID  *Ip6Dummy = NULL;
      if (!EFI_ERROR (gBS->HandleProtocol (CtrlHandle, &gEfiIp6ConfigProtocolGuid, &Ip6Dummy))) {
        UseIpv6 = TRUE;
      }
    }

    ZeroMem (&HttpConfig, sizeof (HttpConfig));
    HttpConfig.HttpVersion     = HttpVersion11;
    HttpConfig.TimeOutMillisec = Config->TimeoutSec * 1000;
    if (UseIpv6) {
      HttpConfig.LocalAddressIsIPv6   = TRUE;
      HttpConfig.AccessPoint.IPv6Node = &Ipv6Node;
    } else {
      HttpConfig.LocalAddressIsIPv6   = FALSE;
      HttpConfig.AccessPoint.IPv4Node = &Ipv4Node;
    }

    Status = Http->Configure (Http, &HttpConfig);
    if (UseIpv6 && EFI_ERROR (Status)) {
      NetDbgLine ("[HTTP] IPv6 Configure failed (%r), falling back to IPv4", Status);
      ZeroMem (&HttpConfig, sizeof (HttpConfig));
      HttpConfig.HttpVersion          = HttpVersion11;
      HttpConfig.TimeOutMillisec      = Config->TimeoutSec * 1000;
      HttpConfig.LocalAddressIsIPv6   = FALSE;
      HttpConfig.AccessPoint.IPv4Node = &Ipv4Node;
      Status                          = Http->Configure (Http, &HttpConfig);
    }
    NetDbgLine ("[HTTP] Configure -> %r", Status);
    if (Status == EFI_NO_MAPPING) {
      UINTN  Retry;
      if (StageCb != NULL) {
        StageCb ("Waiting for DHCP IPv4...", CbContext);
      }

      for (Retry = 0; Retry < 40; Retry++) {
        if ((CancelCb != NULL) && CancelCb (CbContext)) {
          UserCancelled = TRUE;
          Status        = EFI_ABORTED;
          break;
        }

        PumpEventsWaitMs (250);
        Status = Http->Configure (Http, &HttpConfig);
        if (Status != EFI_NO_MAPPING) {
          break;
        }
      }

      NetDbgLine ("[HTTP] Configure after NO_MAPPING wait -> %r", Status);
    }

    if (UserCancelled) {
      AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
      goto Cleanup;
    }

    if (EFI_ERROR (Status)) {
      AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP Configure failed: %r", Status);
      goto Cleanup;
    }

    ReqDone = FALSE;
    Status  = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, HttpTokenNotifyDummy, &ReqDone, &ReqToken.Event);
    if (EFI_ERROR (Status)) {
      goto Cleanup;
    }

    ReqToken.Status  = EFI_NOT_READY;
    ReqToken.Message = &ReqMsg;

    if (StageCb != NULL) {
      StageCb ("Connecting & sending request...", CbContext);
    }

    Status = Http->Request (Http, &ReqToken);
    NetDbgLine ("[HTTP] Http->Request -> %r", Status);
    if (!EFI_ERROR (Status)) {
      Status = WaitHttpTokenWithCancel (Http, &ReqToken, &ReqDone, Config->TimeoutSec, CancelCb, CbContext, &UserCancelled);
      NetDbgLine ("[HTTP] WaitRequest -> %r", Status);
      if (UserCancelled) {
        AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
        goto Cleanup;
      }
    }

    if (EFI_ERROR (Status)) {
      BOOLEAN  NeedHttpSwap;
      BOOLEAN  NeedTlsSwap;

      NeedHttpSwap = !mHttpDxeSwapped && !UsingEspHttpDxe &&
                     ((IsPlainHttp && (Status == EFI_ACCESS_DENIED)) ||
                      ((CbCtx.LastDnsStatus == EFI_NOT_STARTED) &&
                       (CbCtx.LastTcpStatus == EFI_NOT_STARTED) &&
                       (CbCtx.LastTlsConfigStatus == EFI_NOT_STARTED) &&
                       (CbCtx.LastTlsInjectStatus == EFI_NOT_STARTED)));

      NeedTlsSwap = !IsPlainHttp && !NeedHttpSwap && !mTlsDxeSwapped &&
                    (((CbCtx.LastTlsConfigStatus != EFI_NOT_STARTED) && EFI_ERROR (CbCtx.LastTlsConfigStatus)) ||
                     (CbCtx.LastInitSessionStatus == EFI_UNSUPPORTED));

      if ((Attempt + 1 < 4) && (NeedHttpSwap || NeedTlsSwap)) {
        NeedRetryAttempt    = TRUE;
        SwapHttpBeforeRetry = NeedHttpSwap;
        SwapTlsBeforeRetry  = NeedTlsSwap;
        SwapHttpReason      = (IsPlainHttp && (Status == EFI_ACCESS_DENIED))
                              ? "Plain HTTP Access Denied"
                              : "Firmware HttpDxe failed without callback";
        AttemptErrStatus    = Status;
      } else if (((CbCtx.LastTcpStatus == EFI_SUCCESS) ||
                  IsRetryableHttpTransportError (CbCtx.LastTcpStatus, IsPlainHttp)) &&
                 IsRetryableHttpTransportError (Status, IsPlainHttp) &&
                 (Attempt + 1 < 4) &&
                 EFI_ERROR (gBS->CheckEvent (OverallTimer)))
      {
        NeedRetryAttempt    = TRUE;
        SwapHttpBeforeRetry = FALSE;
        AttemptErrStatus    = Status;
      } else {
        if (EFI_ERROR (CbCtx.LastTlsStatus) && (CbCtx.LastTlsStatus != EFI_NOT_STARTED)) {
          if ((CbCtx.LastTlsStatus == EFI_CONNECTION_FIN) ||
              (CbCtx.LastTlsStatus == EFI_CONNECTION_RESET))
          {
            AsciiSPrint (
              Response->ErrorDetail,
              sizeof (Response->ErrorDetail),
              "TLS handshake interrupted by peer: %r [DNS=%r TCP=%r]",
              CbCtx.LastTlsStatus,
              CbCtx.LastDnsStatus,
              CbCtx.LastTcpStatus
              );
          } else if (EffectiveTlsVerify) {
            AsciiSPrint (
              Response->ErrorDetail,
              sizeof (Response->ErrorDetail),
              "TLS handshake failed: %r (check RTC/CA) [DNS=%r TCP=%r TlsInj=%r]",
              CbCtx.LastTlsStatus,
              CbCtx.LastDnsStatus,
              CbCtx.LastTcpStatus,
              CbCtx.LastTlsInjectStatus
              );
          } else {
            AsciiSPrint (
              Response->ErrorDetail,
              sizeof (Response->ErrorDetail),
              "TLS handshake failed: %r [DNS=%r TCP=%r]",
              CbCtx.LastTlsStatus,
              CbCtx.LastDnsStatus,
              CbCtx.LastTcpStatus
              );
          }
        } else if ((CbCtx.LastTlsConfigStatus != EFI_NOT_STARTED) && EFI_ERROR (CbCtx.LastTlsConfigStatus)) {
          AsciiSPrint (
            Response->ErrorDetail,
            sizeof (Response->ErrorDetail),
            "TLS configure failed: %r [DNS=%r TlsCfg=%r]",
            CbCtx.LastTlsConfigStatus,
            CbCtx.LastDnsStatus,
            CbCtx.LastTlsConfigStatus
            );
        } else {
          AsciiSPrint (
            Response->ErrorDetail,
            sizeof (Response->ErrorDetail),
            "HTTP Request failed: %r [DNS=%r TCP=%r TLS=%r]",
            Status,
            CbCtx.LastDnsStatus,
            CbCtx.LastTcpStatus,
            CbCtx.LastTlsStatus
            );
        }

        goto Cleanup;
      }
    }

    if (!NeedRetryAttempt) {
      if (StageCb != NULL) {
        StageCb ("Waiting for AI response...", CbContext);
      }

      RspDone = FALSE;
      Status  = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, HttpTokenNotifyDummy, &RspDone, &RspToken.Event);
      if (EFI_ERROR (Status)) {
        goto Cleanup;
      }

      while (TRUE) {
        if ((CancelCb != NULL) && CancelCb (CbContext)) {
          Status        = EFI_ABORTED;
          UserCancelled = TRUE;
          break;
        }

        gBS->CheckEvent (RspToken.Event);
        ZeroMem (&RspData, sizeof (RspData));
        ZeroMem (&RspMsg, sizeof (RspMsg));
        RspMsg.Data.Response = &RspData;
        RspMsg.BodyLength    = RxScratchSize;
        RspMsg.Body          = RxScratch;
        RspToken.Message     = &RspMsg;
        RspToken.Status      = EFI_NOT_READY;
        RspDone              = FALSE;

        Status = Http->Response (Http, &RspToken);
        if (EFI_ERROR (Status)) {
          NetDbgLine (
            "[HTTP] Http->Response(hdr) -> %r (Attempt=%u Plain=%u EspHttp=%u)",
            Status,
            (UINT32)Attempt,
            IsPlainHttp ? 1U : 0U,
            UsingEspHttpDxe ? 1U : 0U
            );
          if (Status == EFI_TIMEOUT) {
            if (IsPlainHttp) {
              if (!EFI_ERROR (gBS->CheckEvent (OverallTimer))) {
                break;
              }

              if (StageCb != NULL) {
                StageCb ("Waiting for AI response...", CbContext);
              }

              continue;
            }

            // Never call Http->Response() again on the same HTTPS child after EFI_TIMEOUT:
            // EDK2 TlsCommonReceive leaves stale TlsIsRxDone=TRUE after Tcp4->Cancel (EFI_ABORTED).
            break;
          }

          break;
        }

        Status = WaitHttpTokenWithCancel (Http, &RspToken, &RspDone, Config->TimeoutSec, CancelCb, CbContext, &UserCancelled);
        if (UserCancelled) {
          break;
        }

        if (EFI_ERROR (Status)) {
          NetDbgLine ("[HTTP] WaitResponse(hdr) -> %r (Attempt=%u)", Status, (UINT32)Attempt);
        }

        if (Status == EFI_TIMEOUT) {
          if (IsPlainHttp && EFI_ERROR (gBS->CheckEvent (OverallTimer))) {
            if (StageCb != NULL) {
              StageCb ("Waiting for AI response...", CbContext);
            }

            continue;
          }

          break;
        }

        break;
      }

      if (!UserCancelled && (CancelCb != NULL) && CancelCb (CbContext)) {
        UserCancelled = TRUE;
        Status        = EFI_ABORTED;
      }

      if (UserCancelled) {
        FreeHttpHeadersArray (&RspMsg);
        AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
        goto Cleanup;
      }

      MappedStatus = MapEfiHttpStatusToInt (RspData.StatusCode);
      PrematureFin = (Status == EFI_CONNECTION_FIN) && (MappedStatus == 0);
      HeaderFailed = PrematureFin || (EFI_ERROR (Status) && (Status != EFI_CONNECTION_FIN) && (Status != EFI_HTTP_ERROR));

      if (HeaderFailed) {
        BOOLEAN  NeedHttpSwapOnTimeout;

        FreeHttpHeadersArray (&RspMsg);

        NeedHttpSwapOnTimeout = (Status == EFI_TIMEOUT) &&
                                !UsingEspHttpDxe &&
                                !mHttpDxeSwapped &&
                                (Attempt + 1 < 4);
        if (NeedHttpSwapOnTimeout) {
          NeedRetryAttempt    = TRUE;
          SwapHttpBeforeRetry = TRUE;
          SwapHttpReason      = "Firmware HttpDxe header timeout";
          AttemptErrStatus    = Status;
        } else if (!EFI_ERROR (gBS->CheckEvent (OverallTimer))) {
          if (Status == EFI_TIMEOUT) {
            UINT32  ElapsedSec = ComputeElapsedSecSince (&PostStartTime, HasStartTime);
            if (!UsingEspHttpDxe) {
              if (ElapsedSec > 0) {
                AsciiSPrint (
                  Response->ErrorDetail,
                  sizeof (Response->ErrorDetail),
                  "HTTP Response header timed out (%us/%us, fw HttpDxe; try /swaphttp or /continue)",
                  ElapsedSec,
                  OverallSec
                  );
              } else {
                AsciiSPrint (
                  Response->ErrorDetail,
                  sizeof (Response->ErrorDetail),
                  "HTTP Response header timed out (%us limit, fw HttpDxe; try /swaphttp or /continue)",
                  OverallSec
                  );
              }
            } else {
              if (ElapsedSec > 0) {
                AsciiSPrint (
                  Response->ErrorDetail,
                  sizeof (Response->ErrorDetail),
                  "HTTP Response header timed out (%us/%us; try /continue or /stream on)",
                  ElapsedSec,
                  OverallSec
                  );
              } else {
                AsciiSPrint (
                  Response->ErrorDetail,
                  sizeof (Response->ErrorDetail),
                  "HTTP Response header timed out (%us limit; try /continue or /stream on)",
                  OverallSec
                  );
              }
            }
          } else {
            AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP Response header failed: %r", Status);
          }

          goto Cleanup;
        } else if ((Attempt + 1 < 4) &&
                   (IsRetryableHttpTransportError (Status, IsPlainHttp) || PrematureFin))
        {
          SwapHttpBeforeRetry = FALSE;
          NeedRetryAttempt    = TRUE;
          AttemptErrStatus    = Status;
        } else {
          if (Status == EFI_TIMEOUT) {
            UINT32  ElapsedSec = ComputeElapsedSecSince (&PostStartTime, HasStartTime);
            if (!UsingEspHttpDxe) {
              if (ElapsedSec > 0) {
                AsciiSPrint (
                  Response->ErrorDetail,
                  sizeof (Response->ErrorDetail),
                  "HTTP Response header timed out (%us/%us, fw HttpDxe; try /swaphttp or /continue)",
                  ElapsedSec,
                  OverallSec
                  );
              } else {
                AsciiSPrint (
                  Response->ErrorDetail,
                  sizeof (Response->ErrorDetail),
                  "HTTP Response header timed out (%us limit, fw HttpDxe; try /swaphttp or /continue)",
                  OverallSec
                  );
              }
            } else {
              if (ElapsedSec > 0) {
                AsciiSPrint (
                  Response->ErrorDetail,
                  sizeof (Response->ErrorDetail),
                  "HTTP Response header timed out (%us/%us; try /continue or /stream on)",
                  ElapsedSec,
                  OverallSec
                  );
              } else {
                AsciiSPrint (
                  Response->ErrorDetail,
                  sizeof (Response->ErrorDetail),
                  "HTTP Response header timed out (%us limit; try /continue or /stream on)",
                  OverallSec
                  );
              }
            }
          } else {
            AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP Response start failed: %r", Status);
          }

          goto Cleanup;
        }
      }
    }

    if (!NeedRetryAttempt) {
      Response->StatusCode = MappedStatus;

      ParserCtx.OutBuf        = &BodyBuf;
      ParserCtx.StreamCb      = ((MappedStatus >= 200) && (MappedStatus < 300)) ? StreamCb : NULL;
      ParserCtx.StreamCtx     = StreamContext;
      ParserCtx.StreamedBytes = 0;

      Status = HttpInitMsgParser (
                 HttpMethodPost,
                 RspData.StatusCode,
                 RspMsg.HeaderCount,
                 RspMsg.Headers,
                 HttpBodyParserCallback,
                 &ParserCtx,
                 &MsgParser
                 );

      // Free headers allocated by HttpDxe immediately after parser inspects them.
      FreeHttpHeadersArray (&RspMsg);

      if (EFI_ERROR (Status)) {
        AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HttpInitMsgParser failed: %r", Status);
        goto Cleanup;
      }

      ContentLen   = 0;
      IdentityMode = !EFI_ERROR (HttpGetEntityLength (MsgParser, &ContentLen));

      // Feed initial body fragment received alongside the headers.
      BOOLEAN  StreamEof = FALSE;
      if (RspMsg.BodyLength > 0) {
        Status = HttpParseMessageBody (MsgParser, RspMsg.BodyLength, RxScratch);
        if (Status == EFI_END_OF_FILE) {
          StreamEof = TRUE;
          Status    = EFI_SUCCESS;
        } else if (EFI_ERROR (Status)) {
          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Body parse error: %r", Status);
          goto Cleanup;
        }
      }

      UINTN  ZeroReadCount = 0;
      UINTN  BodyReads     = 0;
      Received = RspMsg.BodyLength;
      while (!StreamEof) {
        EFI_HTTP_TOKEN  *CurTok;

        if (ActiveBodyEvent != NULL) {
          gBS->CloseEvent (ActiveBodyEvent);
          ActiveBodyEvent = NULL;
        }

        if (IdentityMode && (Received >= ContentLen)) {
          break;
        }

        if (!IdentityMode && HttpIsMessageComplete (MsgParser)) {
          break;
        }

        if ((CancelCb != NULL) && CancelCb (CbContext)) {
          Status        = EFI_ABORTED;
          UserCancelled = TRUE;
          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
          goto Cleanup;
        }

        // Flush any completed DPC and use a fresh token/event per body read to avoid
        // HttpTokenExist -> EFI_ACCESS_DENIED on OEM firmware HttpDxe drivers.
        Http->Poll (Http);
        CurTok = &BodyTokens[BodyTokIdx & 1U];
        BodyTokIdx++;
        ZeroMem (CurTok, sizeof (*CurTok));
        Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, HttpTokenNotifyDummy, &RspDone, &CurTok->Event);
        if (EFI_ERROR (Status)) {
          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Create body event failed: %r", Status);
          goto Cleanup;
        }

        ActiveBodyEvent      = CurTok->Event;
        ZeroMem (&RspMsg, sizeof (RspMsg));
        RspMsg.Data.Response = NULL; // Continue receiving body
        RspMsg.BodyLength    = RxScratchSize;
        RspMsg.Body          = RxScratch;
        CurTok->Message      = &RspMsg;
        CurTok->Status       = EFI_NOT_READY;
        RspDone              = FALSE;

        BodyReads++;
        Status = Http->Response (Http, CurTok);
        if (EFI_ERROR (Status) && (CancelCb != NULL) && CancelCb (CbContext)) {
          Status = EFI_ABORTED;
          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
          goto Cleanup;
        }

        if (Status == EFI_TIMEOUT) {
          BOOLEAN  MsgDone = (IdentityMode && (Received >= ContentLen)) ||
                             (!IdentityMode && HttpIsMessageComplete (MsgParser));
          BOOLEAN  HasData = (BodyBuf.Length > 0) || (ParserCtx.StreamedBytes > 0);
          if (!UsingEspHttpDxe &&
              !mHttpDxeSwapped &&
              !HasData &&
              (Attempt + 1 < 4))
          {
            NeedRetryAttempt    = TRUE;
            SwapHttpBeforeRetry = TRUE;
            SwapHttpReason      = "Firmware HttpDxe body timeout";
            AttemptErrStatus    = Status;
            break;
          }

          if (IsPlainHttp) {
            if (!EFI_ERROR (gBS->CheckEvent (OverallTimer))) {
              if (HasData) {
                if (!MsgDone) {
                  Response->Truncated = TRUE;
                  AsciiSPrint (Response->TruncateReason, sizeof (Response->TruncateReason), "HTTP body recv timeout");
                  NetDbgLine ("[HTTP] WARN: truncated body on timeout (BodyLen=%u Streamed=%u)", (UINT32)BodyBuf.Length, (UINT32)ParserCtx.StreamedBytes);
                }

                Status = EFI_SUCCESS;
                break;
              }

              AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP body recv timed out (%us)", OverallSec);
              goto Cleanup;
            }

            continue;
          }

          NetDbgLine (
            "[HTTP] Http->Response(body) -> Time out (Attempt=%u BodyLen=%u Streamed=%u)",
            (UINT32)Attempt,
            (UINT32)BodyBuf.Length,
            (UINT32)ParserCtx.StreamedBytes
            );
          if (((StreamCb == NULL) || (ParserCtx.StreamedBytes == 0)) &&
              (Attempt + 1 < 4) &&
              EFI_ERROR (gBS->CheckEvent (OverallTimer)))
          {
            NeedRetryAttempt    = TRUE;
            SwapHttpBeforeRetry = FALSE;
            AttemptErrStatus    = Status;
            break;
          }

          if (HasData) {
            if (!MsgDone) {
              Response->Truncated = TRUE;
              AsciiSPrint (Response->TruncateReason, sizeof (Response->TruncateReason), "HTTP body recv timeout");
              NetDbgLine ("[HTTP] WARN: truncated body on timeout (BodyLen=%u Streamed=%u)", (UINT32)BodyBuf.Length, (UINT32)ParserCtx.StreamedBytes);
            }

            Status = EFI_SUCCESS;
            break;
          }

          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP body recv timed out (%us)", OverallSec);
          goto Cleanup;
        }

        if (EFI_ERROR (Status)) {
          BOOLEAN  MsgDone = (IdentityMode && (Received >= ContentLen)) ||
                             (!IdentityMode && HttpIsMessageComplete (MsgParser));
          BOOLEAN  HasData = (BodyBuf.Length > 0) || (ParserCtx.StreamedBytes > 0);
          NetDbgLine (
            "[HTTP] Http->Response(body) -> %r (Attempt=%u Reads=%u BodyLen=%u Streamed=%u)",
            Status,
            (UINT32)Attempt,
            (UINT32)BodyReads,
            (UINT32)BodyBuf.Length,
            (UINT32)ParserCtx.StreamedBytes
            );
          if (Status == EFI_ACCESS_DENIED) {
            LogActiveTcp4States ("body Access Denied");
            if (!UsingEspHttpDxe && !mHttpDxeSwapped) {
              if ((ParserCtx.StreamedBytes == 0) && (Attempt + 1 < 4)) {
                NeedRetryAttempt    = TRUE;
                SwapHttpBeforeRetry = TRUE;
                SwapHttpReason      = "Firmware HttpDxe Access Denied on Response(body)";
                AttemptErrStatus    = Status;
                break;
              }

              SwapHttpAfterCleanup = TRUE;
              NetDbgLine ("[HTTP] Firmware HttpDxe Access Denied mid-stream -> scheduling swap to ESP HttpDxe.efi");
            }
          }

          if (((ParserCtx.StreamedBytes == 0) ||
               (!IdentityMode && !HttpIsMessageComplete (MsgParser) && !IsPlainHttp && (StreamCb == NULL))) &&
              IsRetryableHttpTransportError (Status, IsPlainHttp) &&
              (Attempt + 1 < 4) &&
              EFI_ERROR (gBS->CheckEvent (OverallTimer)))
          {
            NeedRetryAttempt    = TRUE;
            SwapHttpBeforeRetry = FALSE;
            AttemptErrStatus    = Status;
            break;
          }

          if (HasData) {
            if (!MsgDone) {
              Response->Truncated = TRUE;
              AsciiSPrint (Response->TruncateReason, sizeof (Response->TruncateReason), "HTTP body error: %r", Status);
              NetDbgLine ("[HTTP] WARN: truncated body on %r (BodyLen=%u Streamed=%u)", Status, (UINT32)BodyBuf.Length, (UINT32)ParserCtx.StreamedBytes);
            }

            Status = EFI_SUCCESS;
            break;
          }

          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP body recv start failed: %r", Status);
          goto Cleanup;
        }

        Status = WaitHttpTokenWithCancel (Http, CurTok, &RspDone, Config->TimeoutSec, CancelCb, CbContext, &UserCancelled);
        if (UserCancelled || ((CancelCb != NULL) && CancelCb (CbContext))) {
          Status = EFI_ABORTED;
          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
          goto Cleanup;
        }

        if (Status == EFI_TIMEOUT) {
          if (!UsingEspHttpDxe &&
              !mHttpDxeSwapped &&
              (BodyBuf.Length == 0) &&
              (ParserCtx.StreamedBytes == 0) &&
              (Attempt + 1 < 4))
          {
            NeedRetryAttempt    = TRUE;
            SwapHttpBeforeRetry = TRUE;
            SwapHttpReason      = "Firmware HttpDxe body timeout";
            AttemptErrStatus    = Status;
            break;
          }

          if (IsPlainHttp && EFI_ERROR (gBS->CheckEvent (OverallTimer))) {
            continue;
          }

          if (!IsPlainHttp &&
              ((StreamCb == NULL) || (ParserCtx.StreamedBytes == 0)) &&
              (Attempt + 1 < 4) &&
              EFI_ERROR (gBS->CheckEvent (OverallTimer)))
          {
            NeedRetryAttempt    = TRUE;
            SwapHttpBeforeRetry = FALSE;
            AttemptErrStatus    = Status;
            break;
          }

          if ((BodyBuf.Length > 0) || (ParserCtx.StreamedBytes > 0)) {
            BOOLEAN  MsgDone = (IdentityMode && (Received >= ContentLen)) ||
                               (!IdentityMode && HttpIsMessageComplete (MsgParser));
            if (!MsgDone) {
              Response->Truncated = TRUE;
              AsciiSPrint (Response->TruncateReason, sizeof (Response->TruncateReason), "HTTP body recv timeout");
              NetDbgLine ("[HTTP] WARN: truncated body on wait timeout (BodyLen=%u Streamed=%u)", (UINT32)BodyBuf.Length, (UINT32)ParserCtx.StreamedBytes);
            }

            Status = EFI_SUCCESS;
            break;
          }

          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP body recv timed out (%us)", OverallSec);
          goto Cleanup;
        }

        if ((Status == EFI_CONNECTION_FIN) || (Status == EFI_ABORTED)) {
          BOOLEAN  MsgDone;
          BOOLEAN  HasData;
          if (RspMsg.BodyLength > 0) {
            HttpParseMessageBody (MsgParser, RspMsg.BodyLength, RxScratch);
            Received += RspMsg.BodyLength;
          }

          MsgDone = (IdentityMode && (Received >= ContentLen)) ||
                    (!IdentityMode && HttpIsMessageComplete (MsgParser));
          HasData = (BodyBuf.Length > 0) || (ParserCtx.StreamedBytes > 0);
          if ((Status == EFI_CONNECTION_FIN) && HasData) {
            if (!MsgDone) {
              Response->Truncated = TRUE;
              AsciiSPrint (Response->TruncateReason, sizeof (Response->TruncateReason), "TCP connection closed early (FIN)");
              NetDbgLine ("[HTTP] WARN: truncated body on FIN (BodyLen=%u Streamed=%u)", (UINT32)BodyBuf.Length, (UINT32)ParserCtx.StreamedBytes);
            }

            Status = EFI_SUCCESS;
            break;
          }

          if ((Status == EFI_ABORTED) && HasData) {
            Response->Truncated = TRUE;
            AsciiSPrint (Response->TruncateReason, sizeof (Response->TruncateReason), "HTTP stream aborted");
            NetDbgLine ("[HTTP] WARN: truncated body on ABORTED (BodyLen=%u Streamed=%u)", (UINT32)BodyBuf.Length, (UINT32)ParserCtx.StreamedBytes);
            Status = EFI_SUCCESS;
            break;
          }

          if ((BodyBuf.Length == 0) && (ParserCtx.StreamedBytes == 0) && (Attempt + 1 < 4) && EFI_ERROR (gBS->CheckEvent (OverallTimer))) {
            NeedRetryAttempt    = TRUE;
            SwapHttpBeforeRetry = FALSE;
            AttemptErrStatus    = Status;
            break;
          }

          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP recv aborted: %r", Status);
          goto Cleanup;
        }

        if (EFI_ERROR (Status)) {
          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "HTTP body recv failed: %r", Status);
          goto Cleanup;
        }

        if (RspMsg.BodyLength == 0) {
          BOOLEAN  MsgDone = (IdentityMode && (Received >= ContentLen)) ||
                             (!IdentityMode && HttpIsMessageComplete (MsgParser));
          if (MsgDone) {
            break;
          }

          ZeroReadCount++;
          if ((ZeroReadCount < 8) && EFI_ERROR (gBS->CheckEvent (OverallTimer))) {
            continue;
          }

          Response->Truncated = TRUE;
          AsciiSPrint (Response->TruncateReason, sizeof (Response->TruncateReason), "Empty reads before stream end");
          NetDbgLine ("[HTTP] WARN: 8 consecutive zero-byte reads before completion");
          break;
        }

        ZeroReadCount = 0;
        Received += RspMsg.BodyLength;
        Status    = HttpParseMessageBody (MsgParser, RspMsg.BodyLength, RxScratch);
        if (Status == EFI_END_OF_FILE) {
          Status = EFI_SUCCESS;
          NetDbgLine (
            "[HTTP] SSE stream completed cleanly on [DONE] (Reads=%u BodyLen=%u Streamed=%u)",
            (UINT32)BodyReads,
            (UINT32)BodyBuf.Length,
            (UINT32)ParserCtx.StreamedBytes
            );
          break;
        }

        if (EFI_ERROR (Status)) {
          if (Status == EFI_ABORTED) {
            AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Stream aborted by callback");
          } else {
            AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Chunk parse error: %r", Status);
          }

          goto Cleanup;
        }

        // Service queued TCP/USB-RNDIS packets right after UI streaming callback returns.
        Http->Poll (Http);
      }

      if (ActiveBodyEvent != NULL) {
        gBS->CloseEvent (ActiveBodyEvent);
        ActiveBodyEvent = NULL;
      }

      if (!NeedRetryAttempt) {
        Response->Body       = BodyBuf.Data;
        Response->BodyLength = BodyBuf.Length;
        BodyBuf.Data         = NULL;
        Status               = EFI_SUCCESS;
        break;
      }
    }

    if (NeedRetryAttempt) {
      EFI_STATUS  SwapSt = EFI_SUCCESS;

      if (MsgParser != NULL) {
        HttpFreeMsgParser (MsgParser);
        MsgParser = NULL;
      }

      FreeHttpHeadersArray (&RspMsg);

      if (RspToken.Event != NULL) {
        gBS->CloseEvent (RspToken.Event);
        RspToken.Event = NULL;
      }

      if (ReqToken.Event != NULL) {
        gBS->CloseEvent (ReqToken.Event);
        ReqToken.Event = NULL;
      }

      if (CbInstalled && (CbHandle != NULL)) {
        gBS->UninstallMultipleProtocolInterfaces (CbHandle, &gEdkiiHttpCallbackProtocolGuid, &CbCtx.Proto, NULL);
        CbHandle    = NULL;
        CbInstalled = FALSE;
      }

      if (Http != NULL) {
        Http->Configure (Http, NULL);
        Http = NULL;
      }

      if ((HttpSb != NULL) && (HttpChildHandle != NULL)) {
        HttpSb->DestroyChild (HttpSb, HttpChildHandle);
        HttpChildHandle = NULL;
      }

      HttpSb     = NULL;
      CtrlHandle = NULL;

      if (SwapHttpBeforeRetry) {
        if (StageCb != NULL) {
          StageCb ("Switching to ESP HttpDxe & retrying...", CbContext);
        }

        SwapSt = TrySwapFirmwareHttpDxe (SavedCtrlHandle, (SwapHttpReason != NULL) ? SwapHttpReason : "Firmware HttpDxe fallback");
        NetDbgLine ("[HTTP] HttpDxe swap -> %r; retrying POST (NextAttempt=%u)", SwapSt, (UINT32)(Attempt + 1));
        if (!EFI_ERROR (SwapSt)) {
          gBS->SetTimer (OverallTimer, TimerRelative, (UINT64)OverallSec * 10000000ULL);
          ZeroMem (&PostStartTime, sizeof (PostStartTime));
          HasStartTime = !EFI_ERROR (gRT->GetTime (&PostStartTime, NULL));
        }
      } else if (SwapTlsBeforeRetry) {
        SwapSt = TrySwapFirmwareTlsDxe ("Firmware TlsDxe configure/session unsupported");
        NetDbgLine ("[HTTP] TlsDxe swap -> %r; retrying POST (NextAttempt=%u)", SwapSt, (UINT32)(Attempt + 1));
        if (EFI_ERROR (SwapSt)) {
          Status = AttemptErrStatus;
          if (EFI_ERROR (CbCtx.LastTlsStatus) && (CbCtx.LastTlsStatus != EFI_NOT_STARTED)) {
            AsciiSPrint (
              Response->ErrorDetail,
              sizeof (Response->ErrorDetail),
              "TLS handshake failed: %r [DNS=%r TCP=%r]",
              CbCtx.LastTlsStatus,
              CbCtx.LastDnsStatus,
              CbCtx.LastTcpStatus
              );
          } else if ((CbCtx.LastTlsConfigStatus != EFI_NOT_STARTED) && EFI_ERROR (CbCtx.LastTlsConfigStatus)) {
            AsciiSPrint (
              Response->ErrorDetail,
              sizeof (Response->ErrorDetail),
              "TLS configure failed: %r [DNS=%r TlsCfg=%r]",
              CbCtx.LastTlsConfigStatus,
              CbCtx.LastDnsStatus,
              CbCtx.LastTlsConfigStatus
              );
          } else {
            AsciiSPrint (
              Response->ErrorDetail,
              sizeof (Response->ErrorDetail),
              "HTTP Request failed: %r [DNS=%r TCP=%r TLS=%r]",
              Status,
              CbCtx.LastDnsStatus,
              CbCtx.LastTcpStatus,
              CbCtx.LastTlsStatus
              );
          }

          goto Cleanup;
        }
      } else {
        if ((CancelCb != NULL) && CancelCb (CbContext)) {
          Status = EFI_ABORTED;
          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
          goto Cleanup;
        }

        if (StageCb != NULL) {
          StageCb ("Retrying AI request...", CbContext);
        }

        NetDbgLine (
          "[HTTP] Transient %r on Attempt=%u -> retrying fresh HTTP child (NextAttempt=%u)",
          AttemptErrStatus,
          (UINT32)Attempt,
          (UINT32)(Attempt + 1)
          );
        PumpEventsWaitMs (250);
        if ((CancelCb != NULL) && CancelCb (CbContext)) {
          Status = EFI_ABORTED;
          AsciiSPrint (Response->ErrorDetail, sizeof (Response->ErrorDetail), "Request cancelled by user");
          goto Cleanup;
        }
      }

      continue;
    }
  }

Cleanup:
  NetDbgLine (
    "[HTTP] Final=%r HttpStatus=%u BodyLen=%u Trunc=%u Err=%a",
    Status,
    (UINT32)Response->StatusCode,
    (UINT32)Response->BodyLength,
    Response->Truncated ? 1U : 0U,
    (Response->ErrorDetail[0] != '\0') ? Response->ErrorDetail : (Response->Truncated ? Response->TruncateReason : "-")
    );
  SaveNetDebugLogToEsp ();

  if (OverallTimer != NULL) {
    gBS->SetTimer (OverallTimer, TimerCancel, 0);
    gBS->CloseEvent (OverallTimer);
  }

  if (MsgParser != NULL) {
    HttpFreeMsgParser (MsgParser);
  }

  FreeHttpHeadersArray (&RspMsg);

  if (ActiveBodyEvent != NULL) {
    gBS->CloseEvent (ActiveBodyEvent);
    ActiveBodyEvent = NULL;
  }

  if (RspToken.Event != NULL) {
    gBS->CloseEvent (RspToken.Event);
  }

  if (ReqToken.Event != NULL) {
    gBS->CloseEvent (ReqToken.Event);
  }

  if (CbInstalled && (CbHandle != NULL)) {
    gBS->UninstallMultipleProtocolInterfaces (CbHandle, &gEdkiiHttpCallbackProtocolGuid, &CbCtx.Proto, NULL);
  }

  if (Http != NULL) {
    Http->Configure (Http, NULL);
  }

  if ((HttpSb != NULL) && (HttpChildHandle != NULL)) {
    HttpSb->DestroyChild (HttpSb, HttpChildHandle);
  }

  if (SwapHttpAfterCleanup && !mHttpDxeSwapped && (SavedCtrlHandle != NULL)) {
    TrySwapFirmwareHttpDxe (SavedCtrlHandle, "Firmware HttpDxe Access Denied on Response(body)");
    SaveNetDebugLogToEsp ();
  }

  if (RxScratch != NULL) {
    FreePool (RxScratch);
  }

  if (AuthHdr != NULL) {
    FreePool (AuthHdr);
  }

  if (UrlUcs2 != NULL) {
    FreePool (UrlUcs2);
  }

  AgentStrBufFree (&BodyBuf);
  return Status;
}

EFI_STATUS
AgentHttpTestApi (
  IN  CONST AGENT_CONFIG     *Config,
  IN  AGENT_HTTP_STAGE_CB    StageCb    OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB   CancelCb   OPTIONAL,
  IN  VOID                   *CbContext OPTIONAL,
  OUT AGENT_STRBUF           *OutReport
  )
{
  AGENT_STRBUF         Body;
  AGENT_HTTP_RESPONSE  Rsp;
  EFI_TIME             T0;
  EFI_TIME             T1;
  EFI_STATUS           Status;
  INT64                ElapsedSec = 0;

  if ((Config == NULL) || (OutReport == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (EFI_ERROR (AgentStrBufInit (&Body, 256))) {
    return EFI_OUT_OF_RESOURCES;
  }

  AgentStrBufAppend (&Body, "{\"model\":\"");
  AgentStrBufAppend (&Body, Config->Model);
  AgentStrBufAppend (&Body, "\",\"messages\":[{\"role\":\"user\",\"content\":\"ping\"}],\"max_tokens\":1,\"stream\":false}");

  ZeroMem (&T0, sizeof (T0));
  ZeroMem (&T1, sizeof (T1));
  gRT->GetTime (&T0, NULL);

  Status = AgentHttpPostJson (
             Config,
             Config->ApiUrl,
             Config->ApiKey,
             Body.Data,
             Body.Length,
             StageCb,
             CancelCb,
             CbContext,
             &Rsp
             );
  gRT->GetTime (&T1, NULL);
  AgentStrBufFree (&Body);

  ElapsedSec = ((INT64)T1.Hour * 3600 + (INT64)T1.Minute * 60 + (INT64)T1.Second) -
               ((INT64)T0.Hour * 3600 + (INT64)T0.Minute * 60 + (INT64)T0.Second);
  if (ElapsedSec < 0) {
    ElapsedSec = 0;
  }

  AgentStrBufAppendFmt (
    OutReport,
    "Endpoint   : %a\n"
    "Proxy      : %a\n"
    "Model      : %a\n"
    "Result     : %r | HTTP Status: %u | Elapsed: ~%lds\n",
    Config->ApiUrl,
    (Config->HttpProxy[0] != '\0') ? Config->HttpProxy : "(direct)",
    Config->Model,
    Status,
    (UINT32)Rsp.StatusCode,
    ElapsedSec
    );
  if (Rsp.ErrorDetail[0] != '\0') {
    AgentStrBufAppendFmt (OutReport, "Detail     : %a\n", Rsp.ErrorDetail);
  }

  if ((Rsp.StatusCode == 401) || (Rsp.StatusCode == 403)) {
    AgentStrBufAppend (OutReport, "Hint       : TCP/TLS OK, check api_key in agent.ini.\n");
  } else if ((Rsp.StatusCode >= 200) && (Rsp.StatusCode < 300)) {
    AgentStrBufAppendFmt (OutReport, "Status     : OK (%u bytes received)\n", (UINT32)Rsp.BodyLength);
  }

  AgentHttpFreeResponse (&Rsp);
  return Status;
}

VOID
AgentHttpFreeResponse (
  IN OUT AGENT_HTTP_RESPONSE  *Response
  )
{
  if (Response == NULL) {
    return;
  }

  if (Response->Body != NULL) {
    FreePool (Response->Body);
    Response->Body = NULL;
  }

  Response->BodyLength = 0;
  Response->StatusCode = 0;
}
