/** @file
  Native UEFI HTTP/HTTPS client and TLS Root CA loader interface.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"
#include "AgentConfig.h"

#define AGENT_HTTP_MAX_BODY_BYTES  (512 * 1024)

typedef VOID (EFIAPI *AGENT_HTTP_STAGE_CB)(
  IN CONST CHAR8  *StageText,
  IN VOID         *Context
  );

typedef BOOLEAN (EFIAPI *AGENT_HTTP_CANCEL_CB)(
  IN VOID  *Context
  );

typedef EFI_STATUS (EFIAPI *AGENT_HTTP_STREAM_CB)(
  IN CONST CHAR8  *Chunk,
  IN UINTN        ChunkLen,
  IN VOID         *Context
  );

typedef struct {
  UINTN    StatusCode;
  CHAR8    *Body;
  UINTN    BodyLength;
  BOOLEAN  Truncated;
  CHAR8    TruncateReason[96];
  CHAR8    ErrorDetail[256];
} AGENT_HTTP_RESPONSE;

typedef struct {
  BOOLEAN    CaLoaded;
  UINTN      CertCount;
  UINTN      SignatureListBytes;
  CHAR8      Summary[128];
} AGENT_TLS_CA_STATE;

EFI_STATUS
AgentTlsLoadCaBundle (
  IN  CONST AGENT_CONFIG   *Config,
  OUT AGENT_TLS_CA_STATE   *State
  );

EFI_STATUS
AgentNetEnsureConnected (
  IN CONST AGENT_CONFIG  *Config
  );

EFI_STATUS
AgentNetEnsureConnectedEx (
  IN CONST AGENT_CONFIG     *Config,
  IN BOOLEAN                AllowFastPath,
  IN AGENT_HTTP_STAGE_CB    StageCb    OPTIONAL,
  IN AGENT_HTTP_CANCEL_CB   CancelCb   OPTIONAL,
  IN VOID                   *CbContext OPTIONAL
  );

CONST CHAR8 *
AgentNetGetLastDebugLog (
  VOID
  );

EFI_STATUS
AgentNetSwapHttpDxe (
  VOID
  );

EFI_STATUS
AgentNetSwapTlsDxe (
  VOID
  );

VOID
AgentNetSelectBestInterface (
  IN  CONST CHAR8  *NetStatusJson,
  OUT CHAR8        *OutIp,
  IN  UINTN        OutIpSize,
  OUT BOOLEAN      *OutLinkUp,
  OUT BOOLEAN      *OutHttpReady OPTIONAL
  );

VOID
AgentTlsFreeCaBundle (
  VOID
  );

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
  );

EFI_STATUS
AgentHttpTestApi (
  IN  CONST AGENT_CONFIG     *Config,
  IN  AGENT_HTTP_STAGE_CB    StageCb    OPTIONAL,
  IN  AGENT_HTTP_CANCEL_CB   CancelCb   OPTIONAL,
  IN  VOID                   *CbContext OPTIONAL,
  OUT AGENT_STRBUF           *OutReport
  );

VOID
AgentHttpFreeResponse (
  IN OUT AGENT_HTTP_RESPONSE  *Response
  );
