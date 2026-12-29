/** @file
  Non-blocking EFI_TCP4_PROTOCOL NDJSON JSON-RPC 2.0 server for UefiMcpDxe.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "McpInternal.h"
#include <Protocol/ServiceBinding.h>
#include <Protocol/Tcp4.h>
#include <Protocol/Ip4Config2.h>
#include <Library/NetLib.h>

typedef enum {
  MCP_TCP_IDLE = 0,
  MCP_TCP_LISTENING,
  MCP_TCP_CONNECTED,
  MCP_TCP_TX_BUSY
} MCP_TCP_STATE;

STATIC MCP_CONFIG                    mCfg;
STATIC EFI_EVENT                     mWakeAppEvent    = NULL;
STATIC MCP_TCP_STATE                 mState           = MCP_TCP_IDLE;
STATIC UINT32                        mRetryTicks      = 0;
STATIC BOOLEAN                       mDhcpKicked      = FALSE;

STATIC EFI_HANDLE                    mSbHandle        = NULL;
STATIC EFI_SERVICE_BINDING_PROTOCOL  *mTcpSb          = NULL;
STATIC EFI_HANDLE                    mListenHandle    = NULL;
STATIC EFI_TCP4_PROTOCOL             *mListenTcp      = NULL;
STATIC EFI_HANDLE                    mClientHandle    = NULL;
STATIC EFI_TCP4_PROTOCOL             *mClientTcp      = NULL;

STATIC EFI_EVENT                     mAcceptEvent     = NULL;
STATIC EFI_EVENT                     mRxEvent         = NULL;
STATIC EFI_EVENT                     mTxEvent         = NULL;
STATIC EFI_TCP4_LISTEN_TOKEN         mAcceptToken;
STATIC EFI_TCP4_IO_TOKEN             mRxToken;
STATIC EFI_TCP4_RECEIVE_DATA         mRxData;
STATIC EFI_TCP4_IO_TOKEN             mTxToken;
STATIC EFI_TCP4_TRANSMIT_DATA        mTxData;
STATIC UINT8                         mRxChunk[4096];

STATIC volatile BOOLEAN              mAcceptDone      = FALSE;
STATIC volatile BOOLEAN              mRxDone          = FALSE;
STATIC volatile BOOLEAN              mTxDone          = FALSE;
STATIC BOOLEAN                       mAcceptPosted    = FALSE;
STATIC BOOLEAN                       mRxPosted        = FALSE;
STATIC BOOLEAN                       mTxPosted        = FALSE;

STATIC AGENT_STRBUF                  mRxBuf;
STATIC AGENT_STRBUF                  mTxBuf;
STATIC UINTN                         mTxOffset        = 0;
STATIC CHAR8                         *mPendingLine    = NULL;
STATIC volatile BOOLEAN              mPendingReqReady = FALSE;
STATIC CHAR8                         mBoundIp[32];

STATIC
VOID
EFIAPI
OnTcpFlagNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  if (Context != NULL) {
    *(volatile BOOLEAN *)Context = TRUE;
  }
}

STATIC
VOID
UpdateBoundIpv4 (
  VOID
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  mBoundIp[0] = '\0';
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiIp4Config2ProtocolGuid, NULL, &Count, &Handles)) ||
      (Handles == NULL))
  {
    return;
  }

  for (I = 0; I < Count; I++) {
    EFI_IP4_CONFIG2_PROTOCOL        *Cfg2 = NULL;
    EFI_IP4_CONFIG2_INTERFACE_INFO  *Info = NULL;
    UINTN                           Size  = 0;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiIp4Config2ProtocolGuid, (VOID **)&Cfg2)) || (Cfg2 == NULL)) {
      continue;
    }

    if (Cfg2->GetData (Cfg2, Ip4Config2DataTypeInterfaceInfo, &Size, NULL) == EFI_BUFFER_TOO_SMALL && Size > 0) {
      Info = AllocateZeroPool (Size);
      if (Info != NULL) {
        if (!EFI_ERROR (Cfg2->GetData (Cfg2, Ip4Config2DataTypeInterfaceInfo, &Size, Info))) {
          UINT8  *A = Info->StationAddress.Addr;
          if ((A[0] | A[1] | A[2] | A[3]) != 0) {
            AsciiSPrint (mBoundIp, sizeof (mBoundIp), "%u.%u.%u.%u", A[0], A[1], A[2], A[3]);
            FreePool (Info);
            break;
          }
        }

        FreePool (Info);
      }
    }
  }

  FreePool (Handles);
}

STATIC
VOID
TryKickDhcpOnce (
  VOID
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       I;

  if (mDhcpKicked || !mCfg.AutoConnectNet) {
    return;
  }

  mDhcpKicked = TRUE;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiIp4Config2ProtocolGuid, NULL, &Count, &Handles)) ||
      (Handles == NULL))
  {
    return;
  }

  for (I = 0; I < Count; I++) {
    EFI_IP4_CONFIG2_PROTOCOL  *Cfg2   = NULL;
    EFI_IP4_CONFIG2_POLICY    Policy  = Ip4Config2PolicyStatic;
    UINTN                     Size    = sizeof (Policy);

    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiIp4Config2ProtocolGuid, (VOID **)&Cfg2)) || (Cfg2 == NULL)) {
      continue;
    }

    if (EFI_ERROR (Cfg2->GetData (Cfg2, Ip4Config2DataTypePolicy, &Size, &Policy)) ||
        (Policy != Ip4Config2PolicyDhcp))
    {
      Policy = Ip4Config2PolicyDhcp;
      Cfg2->SetData (Cfg2, Ip4Config2DataTypePolicy, sizeof (Policy), &Policy);
    }
  }

  FreePool (Handles);
}

STATIC
VOID
CloseEventSafe (
  IN OUT EFI_EVENT  *Ev
  )
{
  if ((Ev != NULL) && (*Ev != NULL)) {
    gBS->CloseEvent (*Ev);
    *Ev = NULL;
  }
}

STATIC
VOID
CloseClient (
  VOID
  )
{
  if (mClientTcp != NULL) {
    mClientTcp->Cancel (mClientTcp, NULL);
    mClientTcp->Configure (mClientTcp, NULL);
    mClientTcp = NULL;
  }

  if ((mTcpSb != NULL) && (mClientHandle != NULL)) {
    mTcpSb->DestroyChild (mTcpSb, mClientHandle);
  }

  mClientHandle = NULL;
  mRxPosted     = FALSE;
  mTxPosted     = FALSE;
  mRxDone       = FALSE;
  mTxDone       = FALSE;
  mTxOffset     = 0;
  AgentStrBufClear (&mRxBuf);
  AgentStrBufClear (&mTxBuf);
  if (mPendingLine != NULL) {
    FreePool (mPendingLine);
    mPendingLine = NULL;
  }

  mPendingReqReady = FALSE;
  if (mListenTcp != NULL) {
    mState = MCP_TCP_LISTENING;
  } else {
    mState = MCP_TCP_IDLE;
  }
}

STATIC
VOID
CloseListener (
  VOID
  )
{
  CloseClient ();
  if (mListenTcp != NULL) {
    mListenTcp->Cancel (mListenTcp, NULL);
    mListenTcp->Configure (mListenTcp, NULL);
    mListenTcp = NULL;
  }

  if ((mTcpSb != NULL) && (mListenHandle != NULL)) {
    mTcpSb->DestroyChild (mTcpSb, mListenHandle);
  }

  mListenHandle = NULL;
  mAcceptPosted = FALSE;
  mAcceptDone   = FALSE;
  mTcpSb        = NULL;
  mSbHandle     = NULL;
  mState        = MCP_TCP_IDLE;
}

STATIC
EFI_STATUS
PostAccept (
  VOID
  )
{
  EFI_STATUS  Status;

  if ((mListenTcp == NULL) || mAcceptPosted) {
    return EFI_SUCCESS;
  }

  ZeroMem (&mAcceptToken, sizeof (mAcceptToken));
  mAcceptDone                         = FALSE;
  mAcceptToken.CompletionToken.Event  = mAcceptEvent;
  mAcceptToken.CompletionToken.Status = EFI_NOT_READY;
  mAcceptToken.NewChildHandle         = NULL;
  Status = mListenTcp->Accept (mListenTcp, &mAcceptToken);
  if (!EFI_ERROR (Status)) {
    mAcceptPosted = TRUE;
  } else {
    DEBUG ((DEBUG_INFO, "UefiMcpDxe: Accept failed: %r\n", Status));
  }

  return Status;
}

STATIC
EFI_STATUS
PostReceive (
  VOID
  )
{
  EFI_STATUS  Status;

  if ((mClientTcp == NULL) || mRxPosted) {
    return EFI_SUCCESS;
  }

  ZeroMem (&mRxToken, sizeof (mRxToken));
  ZeroMem (&mRxData, sizeof (mRxData));
  mRxDone                                  = FALSE;
  mRxData.UrgentFlag                       = FALSE;
  mRxData.DataLength                       = sizeof (mRxChunk);
  mRxData.FragmentCount                    = 1;
  mRxData.FragmentTable[0].FragmentLength  = sizeof (mRxChunk);
  mRxData.FragmentTable[0].FragmentBuffer  = mRxChunk;
  mRxToken.CompletionToken.Event           = mRxEvent;
  mRxToken.CompletionToken.Status          = EFI_NOT_READY;
  mRxToken.Packet.RxData                   = &mRxData;

  Status = mClientTcp->Receive (mClientTcp, &mRxToken);
  if (!EFI_ERROR (Status)) {
    mRxPosted = TRUE;
  }

  return Status;
}

STATIC
VOID
EnsureReceiveOrClose (
  VOID
  )
{
  EFI_STATUS  Status;

  if (mPendingReqReady || mRxPosted || (mClientTcp == NULL)) {
    return;
  }

  Status = PostReceive ();
  if (EFI_ERROR (Status) && (Status != EFI_NOT_READY)) {
    CloseClient ();
    if (EFI_ERROR (PostAccept ())) {
      CloseListener ();
    }
  }
}

STATIC
EFI_STATUS
PostNextTxChunk (
  VOID
  )
{
  UINTN       Remain;
  UINT32      Chunk;
  EFI_STATUS  Status;

  if ((mClientTcp == NULL) || (mTxOffset >= mTxBuf.Length)) {
    return EFI_SUCCESS;
  }

  Remain = mTxBuf.Length - mTxOffset;
  Chunk  = (Remain > MCP_TX_CHUNK_BYTES) ? MCP_TX_CHUNK_BYTES : (UINT32)Remain;

  ZeroMem (&mTxToken, sizeof (mTxToken));
  ZeroMem (&mTxData, sizeof (mTxData));
  mTxDone                                  = FALSE;
  mTxData.Push                             = (mTxOffset + Chunk >= mTxBuf.Length);
  mTxData.Urgent                           = FALSE;
  mTxData.DataLength                       = Chunk;
  mTxData.FragmentCount                    = 1;
  mTxData.FragmentTable[0].FragmentLength  = Chunk;
  mTxData.FragmentTable[0].FragmentBuffer  = mTxBuf.Data + mTxOffset;
  mTxToken.CompletionToken.Event           = mTxEvent;
  mTxToken.CompletionToken.Status          = EFI_NOT_READY;
  mTxToken.Packet.TxData                   = &mTxData;

  Status = mClientTcp->Transmit (mClientTcp, &mTxToken);
  if (!EFI_ERROR (Status)) {
    mTxPosted = TRUE;
    mState    = MCP_TCP_TX_BUSY;
  }

  return Status;
}

STATIC
EFI_STATUS
TryStartListener (
  VOID
  )
{
  EFI_HANDLE            *Handles = NULL;
  UINTN                 Count    = 0;
  UINTN                 I;
  EFI_STATUS            Status;
  EFI_TCP4_CONFIG_DATA  TcpCfg;

  TryKickDhcpOnce ();
  UpdateBoundIpv4 ();

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiTcp4ServiceBindingProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL) || (Count == 0)) {
    return EFI_NOT_READY;
  }

  for (I = 0; I < Count; I++) {
    EFI_SERVICE_BINDING_PROTOCOL  *Sb    = NULL;
    EFI_HANDLE                    Child  = NULL;
    EFI_TCP4_PROTOCOL             *Tcp   = NULL;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiTcp4ServiceBindingProtocolGuid, (VOID **)&Sb)) || (Sb == NULL)) {
      continue;
    }

    Status = Sb->CreateChild (Sb, &Child);
    if (EFI_ERROR (Status) || (Child == NULL)) {
      continue;
    }

    Status = gBS->HandleProtocol (Child, &gEfiTcp4ProtocolGuid, (VOID **)&Tcp);
    if (EFI_ERROR (Status) || (Tcp == NULL)) {
      Sb->DestroyChild (Sb, Child);
      continue;
    }

    ZeroMem (&TcpCfg, sizeof (TcpCfg));
    TcpCfg.TypeOfService                = 0;
    TcpCfg.TimeToLive                   = 64;
    TcpCfg.AccessPoint.UseDefaultAddress = TRUE;
    TcpCfg.AccessPoint.StationPort      = mCfg.Port;
    TcpCfg.AccessPoint.ActiveFlag       = FALSE;
    TcpCfg.ControlOption                = NULL;

    Status = Tcp->Configure (Tcp, &TcpCfg);
    if (EFI_ERROR (Status)) {
      Tcp->Configure (Tcp, NULL);
      Sb->DestroyChild (Sb, Child);
      continue;
    }

    mSbHandle     = Handles[I];
    mTcpSb        = Sb;
    mListenHandle = Child;
    mListenTcp    = Tcp;
    mState        = MCP_TCP_LISTENING;
    UpdateBoundIpv4 ();
    PostAccept ();
    FreePool (Handles);
    return EFI_SUCCESS;
  }

  FreePool (Handles);
  return EFI_NO_MAPPING;
}

STATIC
VOID
TryExtractPendingLine (
  VOID
  )
{
  UINTN  I;

  if (mPendingReqReady || (mRxBuf.Data == NULL) || (mRxBuf.Length == 0)) {
    return;
  }

  for (I = 0; I < mRxBuf.Length; I++) {
    if (mRxBuf.Data[I] == '\n') {
      UINTN  LineLen = I;
      UINTN  Remain;

      while ((LineLen > 0) && (mRxBuf.Data[LineLen - 1] == '\r')) {
        LineLen--;
      }

      if (LineLen > 0) {
        mPendingLine = AllocateZeroPool (LineLen + 1U);
        if (mPendingLine != NULL) {
          CopyMem (mPendingLine, mRxBuf.Data, LineLen);
          mPendingLine[LineLen] = '\0';
          mPendingReqReady      = TRUE;
        }
      }

      Remain = mRxBuf.Length - (I + 1U);
      if (Remain > 0) {
        CopyMem (mRxBuf.Data, mRxBuf.Data + I + 1U, Remain);
      }

      mRxBuf.Length         = Remain;
      mRxBuf.Data[Remain]   = '\0';
      if (mPendingReqReady && (mWakeAppEvent != NULL)) {
        gBS->SignalEvent (mWakeAppEvent);
      }

      return;
    }
  }
}

STATIC
CONST CHAR8 *
SafetyName (
  IN AGENT_TOOL_SAFETY  Safety
  )
{
  switch (Safety) {
    case TOOL_SAFE_READONLY: return "read_only";
    case TOOL_MUTATING:      return "mutating";
    case TOOL_HIGH_RISK:     return "high_risk";
    default:                 return "unknown";
  }
}

STATIC
VOID
AppendJsonRpcId (
  IN OUT AGENT_STRBUF      *Out,
  IN     CONST JSON_VALUE  *IdVal
  )
{
  if (IdVal == NULL) {
    AgentStrBufAppend (Out, "null");
  } else {
    JsonSerialize (IdVal, Out);
  }
}

STATIC
VOID
AppendJsonRpcError (
  IN OUT AGENT_STRBUF      *Out,
  IN     CONST JSON_VALUE  *IdVal,
  IN     INT32             Code,
  IN     CONST CHAR8       *Msg
  )
{
  AgentStrBufAppend (Out, "{\"jsonrpc\":\"2.0\",\"id\":");
  AppendJsonRpcId (Out, IdVal);
  AgentStrBufAppendFmt (Out, ",\"error\":{\"code\":%d,\"message\":", Code);
  JsonEscapeAppend (Out, (Msg != NULL) ? Msg : "error");
  AgentStrBufAppend (Out, "}}\n");
}

STATIC
VOID
HandleListTools (
  IN OUT AGENT_STRBUF      *Out,
  IN     CONST JSON_VALUE  *IdVal
  )
{
  UINTN  TotalAgent = AgentToolsCount ();
  UINTN  TotalDiag  = McpDiagToolsCount ();
  UINTN  I;
  UINTN  Emitted    = 0;

  AgentStrBufAppend (Out, "{\"jsonrpc\":\"2.0\",\"id\":");
  AppendJsonRpcId (Out, IdVal);
  AgentStrBufAppend (Out, ",\"result\":{\"tools\":[");

  for (I = 0; I < TotalAgent; I++) {
    CONST AGENT_TOOL_DEF  *T = AgentToolsGet (I);
    if (T == NULL) {
      continue;
    }

    if (Emitted++ > 0) {
      AgentStrBufAppendChar (Out, ',');
    }

    AgentStrBufAppend (Out, "{\"name\":");
    JsonEscapeAppend (Out, T->Name);
    AgentStrBufAppend (Out, ",\"description\":");
    JsonEscapeAppend (Out, (T->Description != NULL) ? T->Description : "");
    AgentStrBufAppendFmt (Out, ",\"safety\":\"%a\",\"inputSchema\":", SafetyName (T->Safety));
    AgentStrBufAppend (Out, (T->ParametersSchemaJson != NULL) ? T->ParametersSchemaJson : "{\"type\":\"object\",\"properties\":{}}");
    AgentStrBufAppendChar (Out, '}');
  }

  for (I = 0; I < TotalDiag; I++) {
    CONST AGENT_TOOL_DEF  *T = McpDiagToolsGet (I);
    if (T == NULL) {
      continue;
    }

    if (Emitted++ > 0) {
      AgentStrBufAppendChar (Out, ',');
    }

    AgentStrBufAppend (Out, "{\"name\":");
    JsonEscapeAppend (Out, T->Name);
    AgentStrBufAppend (Out, ",\"description\":");
    JsonEscapeAppend (Out, (T->Description != NULL) ? T->Description : "");
    AgentStrBufAppendFmt (Out, ",\"safety\":\"%a\",\"inputSchema\":", SafetyName (T->Safety));
    AgentStrBufAppend (Out, (T->ParametersSchemaJson != NULL) ? T->ParametersSchemaJson : "{\"type\":\"object\",\"properties\":{}}");
    AgentStrBufAppendChar (Out, '}');
  }

  AgentStrBufAppend (Out, "]}}\n");
}

STATIC
VOID
HandlePing (
  IN OUT AGENT_STRBUF      *Out,
  IN     CONST JSON_VALUE  *IdVal
  )
{
  UpdateBoundIpv4 ();
  AgentStrBufAppend (Out, "{\"jsonrpc\":\"2.0\",\"id\":");
  AppendJsonRpcId (Out, IdVal);
  AgentStrBufAppendFmt (
    Out,
    ",\"result\":{\"status\":\"ok\",\"version\":\"%a\",\"tools\":%u,\"read_only\":%a,\"port\":%u,\"ip\":\"%a\",\"uefi_version\":\"%u.%u\"}}\n",
    MCP_VERSION_STR,
    (UINT32)(AgentToolsCount () + McpDiagToolsCount ()),
    mCfg.ReadOnlyMode ? "true" : "false",
    (UINT32)mCfg.Port,
    (mBoundIp[0] != '\0') ? mBoundIp : "0.0.0.0",
    (UINT32)(gST->Hdr.Revision >> 16),
    (UINT32)(gST->Hdr.Revision & 0xFFFFU)
    );
}

STATIC
VOID
HandleToolCall (
  IN OUT AGENT_STRBUF      *Out,
  IN     CONST JSON_VALUE  *IdVal,
  IN     CONST JSON_VALUE  *Params
  )
{
  CONST CHAR8           *Name = JsonGetString (JsonGetObjectField (Params, "name"));
  CONST JSON_VALUE      *Args = JsonGetObjectField (Params, "arguments");
  CONST AGENT_TOOL_DEF  *Def  = NULL;
  JSON_VALUE            *EmptyArgs = NULL;
  AGENT_STRBUF          ResBuf;
  EFI_STATUS            Status;
  JSON_VALUE            *ParsedRes = NULL;

  if ((Name == NULL) || (*Name == '\0')) {
    AppendJsonRpcError (Out, IdVal, -32602, "Missing tool name");
    return;
  }

  Def = McpDiagToolsFind (Name);
  if (Def == NULL) {
    Def = AgentToolsFind (Name);
  }

  if (Def == NULL) {
    AppendJsonRpcError (Out, IdVal, -32602, "Unknown tool");
    return;
  }

  if ((mCfg.ReadOnlyMode || AgentPolicyGetReadOnlyMode ()) && (Def->Safety != TOOL_SAFE_READONLY)) {
    AppendJsonRpcError (Out, IdVal, -32001, "Tool blocked by read_only policy");
    return;
  }

  if (Args == NULL) {
    JsonParse ("{}", 2, &EmptyArgs);
    Args = EmptyArgs;
  }

  if (EFI_ERROR (AgentStrBufInit (&ResBuf, 1024))) {
    if (EmptyArgs != NULL) JsonFree (EmptyArgs);
    AppendJsonRpcError (Out, IdVal, -32000, "Out of memory");
    return;
  }

  Status = Def->Execute (Args, &ResBuf);
  if (EmptyArgs != NULL) {
    JsonFree (EmptyArgs);
  }

  AgentStrBufAppend (Out, "{\"jsonrpc\":\"2.0\",\"id\":");
  AppendJsonRpcId (Out, IdVal);
  AgentStrBufAppendFmt (
    Out,
    ",\"result\":{\"ok\":%a,\"status\":\"%r\",\"tool\":",
    EFI_ERROR (Status) ? "false" : "true",
    Status
    );
  JsonEscapeAppend (Out, Def->Name);
  AgentStrBufAppendFmt (Out, ",\"safety\":\"%a\",\"result\":", SafetyName (Def->Safety));

  if ((ResBuf.Data != NULL) && (ResBuf.Length > 0) &&
      !EFI_ERROR (JsonParse (ResBuf.Data, ResBuf.Length, &ParsedRes)) &&
      (ParsedRes != NULL))
  {
    AgentStrBufAppendLen (Out, ResBuf.Data, ResBuf.Length);
    JsonFree (ParsedRes);
  } else {
    JsonEscapeAppend (Out, (ResBuf.Data != NULL) ? ResBuf.Data : "");
  }

  AgentStrBufAppend (Out, "}}\n");
  AgentStrBufFree (&ResBuf);
}

STATIC
VOID
DispatchJsonRpcLine (
  IN CONST CHAR8  *Line
  )
{
  JSON_VALUE        *Root   = NULL;
  CONST JSON_VALUE  *IdVal  = NULL;
  CONST CHAR8       *Method = NULL;
  CONST JSON_VALUE  *Params = NULL;

  AgentStrBufClear (&mTxBuf);
  mTxOffset = 0;

  if (EFI_ERROR (JsonParse (Line, AsciiStrLen (Line), &Root)) || (Root == NULL)) {
    AppendJsonRpcError (&mTxBuf, NULL, -32700, "Parse error");
    return;
  }

  IdVal  = JsonGetObjectField (Root, "id");
  Method = JsonGetString (JsonGetObjectField (Root, "method"));
  Params = JsonGetObjectField (Root, "params");

  if (mCfg.AuthToken[0] != '\0') {
    CONST CHAR8  *Tok = JsonGetString (JsonGetObjectField (Params, "token"));
    if (Tok == NULL) {
      Tok = JsonGetString (JsonGetObjectField (Root, "token"));
    }

    if ((Tok == NULL) || (AsciiStrCmp (Tok, mCfg.AuthToken) != 0)) {
      AppendJsonRpcError (&mTxBuf, IdVal, -32002, "Unauthorized: invalid or missing token");
      JsonFree (Root);
      return;
    }
  }

  if (Method == NULL) {
    AppendJsonRpcError (&mTxBuf, IdVal, -32600, "Invalid request: missing method");
  } else if (AgentAsciiStriCmp (Method, "ping") == 0) {
    HandlePing (&mTxBuf, IdVal);
  } else if (AgentAsciiStriCmp (Method, "tools/list") == 0) {
    HandleListTools (&mTxBuf, IdVal);
  } else if (AgentAsciiStriCmp (Method, "tools/call") == 0) {
    HandleToolCall (&mTxBuf, IdVal, Params);
  } else {
    AppendJsonRpcError (&mTxBuf, IdVal, -32601, "Method not found");
  }

  JsonFree (Root);
}

EFI_STATUS
McpTcpInit (
  IN CONST MCP_CONFIG  *Config,
  IN EFI_EVENT         WakeAppEvent
  )
{
  if (Config == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (&mCfg, Config, sizeof (MCP_CONFIG));
  mWakeAppEvent = WakeAppEvent;
  mState        = MCP_TCP_IDLE;
  mRetryTicks   = 0;
  mDhcpKicked   = FALSE;
  mBoundIp[0]   = '\0';

  if (EFI_ERROR (AgentStrBufInit (&mRxBuf, 4096)) ||
      EFI_ERROR (AgentStrBufInit (&mTxBuf, 4096)))
  {
    return EFI_OUT_OF_RESOURCES;
  }

  if (EFI_ERROR (gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnTcpFlagNotify, (VOID *)&mAcceptDone, &mAcceptEvent)) ||
      EFI_ERROR (gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnTcpFlagNotify, (VOID *)&mRxDone, &mRxEvent)) ||
      EFI_ERROR (gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnTcpFlagNotify, (VOID *)&mTxDone, &mTxEvent)))
  {
    McpTcpShutdown ();
    return EFI_OUT_OF_RESOURCES;
  }

  TryStartListener ();
  return EFI_SUCCESS;
}

VOID
McpTcpShutdown (
  VOID
  )
{
  CloseListener ();
  CloseEventSafe (&mAcceptEvent);
  CloseEventSafe (&mRxEvent);
  CloseEventSafe (&mTxEvent);
  AgentStrBufFree (&mRxBuf);
  AgentStrBufFree (&mTxBuf);
  if (mPendingLine != NULL) {
    FreePool (mPendingLine);
    mPendingLine = NULL;
  }

  mPendingReqReady = FALSE;
}

VOID
McpTcpPollCallback (
  VOID
  )
{
  if (mState == MCP_TCP_IDLE) {
    mRetryTicks++;
    if (mRetryTicks >= 50U) { // ~1s at 20ms tick
      mRetryTicks = 0;
      TryStartListener ();
    }

    return;
  }

  if (mListenTcp != NULL) {
    mListenTcp->Poll (mListenTcp);
  }

  if (mClientTcp != NULL) {
    mClientTcp->Poll (mClientTcp);
  }

  if (mState == MCP_TCP_LISTENING) {
    if (!mAcceptPosted) {
      PostAccept ();
    } else if (mAcceptDone) {
      mAcceptDone   = FALSE;
      mAcceptPosted = FALSE;
      if (!EFI_ERROR (mAcceptToken.CompletionToken.Status) && (mAcceptToken.NewChildHandle != NULL)) {
        EFI_TCP4_PROTOCOL  *Client = NULL;
        mClientHandle              = mAcceptToken.NewChildHandle;
        if (!EFI_ERROR (gBS->HandleProtocol (mClientHandle, &gEfiTcp4ProtocolGuid, (VOID **)&Client)) && (Client != NULL)) {
          mClientTcp = Client;
          mState     = MCP_TCP_CONNECTED;
          EnsureReceiveOrClose ();
        } else {
          if (mTcpSb != NULL) {
            mTcpSb->DestroyChild (mTcpSb, mClientHandle);
          }

          mClientHandle = NULL;
          PostAccept ();
        }
      } else {
        PostAccept ();
      }
    }

    return;
  }

  if (mState == MCP_TCP_CONNECTED) {
    if (mRxDone) {
      mRxDone   = FALSE;
      mRxPosted = FALSE;
      if (EFI_ERROR (mRxToken.CompletionToken.Status) || (mRxData.DataLength == 0)) {
        CloseClient ();
        if (EFI_ERROR (PostAccept ())) {
          CloseListener ();
        }
        return;
      }

      if (mRxBuf.Length + mRxData.DataLength <= MCP_RX_MAX_BYTES) {
        AgentStrBufAppendLen (&mRxBuf, (CONST CHAR8 *)mRxChunk, mRxData.DataLength);
      } else {
        CloseClient ();
        if (EFI_ERROR (PostAccept ())) {
          CloseListener ();
        }
        return;
      }

      TryExtractPendingLine ();
      EnsureReceiveOrClose ();
    } else if (!mRxPosted && !mPendingReqReady) {
      EnsureReceiveOrClose ();
    }

    if (mPendingReqReady && (mWakeAppEvent != NULL)) {
      gBS->SignalEvent (mWakeAppEvent);
    }

    return;
  }

  if (mState == MCP_TCP_TX_BUSY) {
    if (mTxDone) {
      mTxDone   = FALSE;
      mTxPosted = FALSE;
      if (EFI_ERROR (mTxToken.CompletionToken.Status)) {
        CloseClient ();
        PostAccept ();
        return;
      }

      mTxOffset += mTxData.DataLength;
      if (mTxOffset < mTxBuf.Length) {
        if (EFI_ERROR (PostNextTxChunk ())) {
          CloseClient ();
          PostAccept ();
        }
      } else {
        AgentStrBufClear (&mTxBuf);
        mTxOffset = 0;
        mState    = MCP_TCP_CONNECTED;
        TryExtractPendingLine ();
        EnsureReceiveOrClose ();
      }
    }
  }
}

BOOLEAN
McpTcpHasPendingRequest (
  VOID
  )
{
  return mPendingReqReady;
}

VOID
McpTcpProcessPendingAtAppTpl (
  VOID
  )
{
  CHAR8  *Line;

  if (!mPendingReqReady || (mPendingLine == NULL) || (mState != MCP_TCP_CONNECTED)) {
    return;
  }

  Line             = mPendingLine;
  mPendingLine     = NULL;
  mPendingReqReady = FALSE;

  DispatchJsonRpcLine (Line);
  FreePool (Line);

  if (mTxBuf.Length > 0) {
    if (EFI_ERROR (PostNextTxChunk ())) {
      CloseClient ();
      PostAccept ();
    }
  } else {
    TryExtractPendingLine ();
    EnsureReceiveOrClose ();
  }
}

BOOLEAN
McpTcpGetListenInfo (
  OUT CHAR8    *IpOut,
  IN  UINTN    IpOutSize,
  OUT BOOLEAN  *Listening
  )
{
  if ((IpOut != NULL) && (IpOutSize > 0)) {
    AsciiSPrint (IpOut, IpOutSize, "%a", (mBoundIp[0] != '\0') ? mBoundIp : "0.0.0.0");
  }

  if (Listening != NULL) {
    *Listening = (mState != MCP_TCP_IDLE);
  }

  return (mState != MCP_TCP_IDLE);
}
