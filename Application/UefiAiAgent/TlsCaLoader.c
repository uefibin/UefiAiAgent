/** @file
  Root CA bundle loader (.esl / .pem) and UEFI TlsCaCertificate injector.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentHttp.h"
#include <Guid/TlsAuthentication.h>
#include <Guid/ImageAuthentication.h>
#include <Protocol/Tls.h>
#include <Protocol/TlsConfig.h>
#include <IndustryStandard/PeImage.h>

// Default owner GUID for generated EFI_SIGNATURE_DATA entries.
STATIC EFI_GUID  mAiAgentCertOwnerGuid = {
  0x4b7e91c2, 0x3a8f, 0x4d1e, { 0x89, 0x2c, 0x1a, 0x6f, 0x7b, 0x8c, 0x9d, 0x0e }
};

STATIC UINT8   *mLoadedEslData   = NULL;
STATIC UINTN   mLoadedEslSize    = 0;
STATIC UINTN   mLoadedCertCount  = 0;

STATIC
INTN
Base64Val (
  IN CHAR8  C
  )
{
  if ((C >= 'A') && (C <= 'Z')) {
    return C - 'A';
  }

  if ((C >= 'a') && (C <= 'z')) {
    return C - 'a' + 26;
  }

  if ((C >= '0') && (C <= '9')) {
    return C - '0' + 52;
  }

  if (C == '+') {
    return 62;
  }

  if (C == '/') {
    return 63;
  }

  return -1;
}

STATIC
EFI_STATUS
DecodeBase64Block (
  IN  CONST CHAR8  *Begin,
  IN  CONST CHAR8  *End,
  OUT UINT8        **OutDer,
  OUT UINTN        *OutLen
  )
{
  UINTN        MaxLen;
  UINT8        *Der;
  UINTN        OutIdx;
  UINT32       Accum;
  UINTN        Bits;
  CONST CHAR8  *P;
  INTN         V;

  MaxLen = (UINTN)(End - Begin);
  Der    = AllocateZeroPool (MaxLen + 4);
  if (Der == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  OutIdx = 0;
  Accum  = 0;
  Bits   = 0;

  for (P = Begin; P < End; P++) {
    if ((*P == ' ') || (*P == '\t') || (*P == '\r') || (*P == '\n')) {
      continue;
    }

    if (*P == '=') {
      break;
    }

    V = Base64Val (*P);
    if (V < 0) {
      FreePool (Der);
      return EFI_INVALID_PARAMETER;
    }

    Accum  = (Accum << 6) | (UINT32)V;
    Bits  += 6;
    if (Bits >= 8) {
      Bits         -= 8;
      Der[OutIdx++] = (UINT8)((Accum >> Bits) & 0xFF);
    }
  }

  if (OutIdx == 0) {
    FreePool (Der);
    return EFI_INVALID_PARAMETER;
  }

  *OutDer = Der;
  *OutLen = OutIdx;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ValidateEslBuffer (
  IN  CONST UINT8  *Buf,
  IN  UINTN        Size,
  OUT UINTN        *OutCertCount
  )
{
  UINTN               Remaining;
  CONST UINT8         *Ptr;
  EFI_SIGNATURE_LIST  *List;
  UINTN               CertCount;
  UINTN               ArrayBytes;

  if ((Buf == NULL) || (Size < sizeof (EFI_SIGNATURE_LIST))) {
    return EFI_INVALID_PARAMETER;
  }

  Remaining = Size;
  Ptr       = Buf;
  CertCount = 0;

  while (Remaining > 0) {
    if (Remaining < sizeof (EFI_SIGNATURE_LIST)) {
      return EFI_INVALID_PARAMETER;
    }

    List = (EFI_SIGNATURE_LIST *)Ptr;
    if ((List->SignatureListSize < sizeof (EFI_SIGNATURE_LIST)) ||
        (List->SignatureListSize > Remaining))
    {
      return EFI_INVALID_PARAMETER;
    }

    if (!CompareGuid (&List->SignatureType, &gEfiCertX509Guid)) {
      return EFI_UNSUPPORTED;
    }

    if ((List->SignatureHeaderSize != 0) ||
        (List->SignatureSize <= sizeof (EFI_GUID)))
    {
      return EFI_INVALID_PARAMETER;
    }

    ArrayBytes = List->SignatureListSize - sizeof (EFI_SIGNATURE_LIST);
    if ((ArrayBytes == 0) || ((ArrayBytes % List->SignatureSize) != 0)) {
      return EFI_INVALID_PARAMETER;
    }

    CertCount += ArrayBytes / List->SignatureSize;
    Remaining -= List->SignatureListSize;
    Ptr       += List->SignatureListSize;
  }

  if (CertCount == 0) {
    return EFI_NOT_FOUND;
  }

  *OutCertCount = CertCount;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ConvertPemToEsl (
  IN  CONST CHAR8  *PemText,
  IN  UINTN        PemLen,
  OUT UINT8        **OutEsl,
  OUT UINTN        *OutEslSize,
  OUT UINTN        *OutCertCount
  )
{
  AGENT_STRBUF        EslBuf;
  EFI_STATUS          Status;
  CONST CHAR8         *Cursor;
  CONST CHAR8         *BeginTag;
  CONST CHAR8         *EndTag;
  CONST CHAR8         *BodyStart;
  UINT8               *Der;
  UINTN               DerLen;
  EFI_SIGNATURE_LIST  ListHdr;
  UINTN               CertCount;

  CONST CHAR8  *HdrMarker = "-----BEGIN CERTIFICATE-----";
  CONST CHAR8  *FtrMarker = "-----END CERTIFICATE-----";

  (VOID)PemLen;
  Status = AgentStrBufInit (&EslBuf, 4096);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Cursor    = PemText;
  CertCount = 0;

  while ((BeginTag = AgentAsciiStrStr (Cursor, HdrMarker)) != NULL) {
    BodyStart = BeginTag + AsciiStrLen (HdrMarker);
    EndTag    = AgentAsciiStrStr (BodyStart, FtrMarker);
    if (EndTag == NULL) {
      break;
    }

    Der    = NULL;
    DerLen = 0;
    Status = DecodeBase64Block (BodyStart, EndTag, &Der, &DerLen);
    if (!EFI_ERROR (Status) && (Der != NULL) && (DerLen > 0)) {
      ZeroMem (&ListHdr, sizeof (ListHdr));
      CopyGuid (&ListHdr.SignatureType, &gEfiCertX509Guid);
      ListHdr.SignatureHeaderSize = 0;
      ListHdr.SignatureSize       = (UINT32)(sizeof (EFI_GUID) + DerLen);
      ListHdr.SignatureListSize   = (UINT32)(sizeof (EFI_SIGNATURE_LIST) + ListHdr.SignatureSize);

      Status = AgentStrBufAppendLen (&EslBuf, (CONST CHAR8 *)&ListHdr, sizeof (ListHdr));
      if (!EFI_ERROR (Status)) {
        Status = AgentStrBufAppendLen (&EslBuf, (CONST CHAR8 *)&mAiAgentCertOwnerGuid, sizeof (EFI_GUID));
      }

      if (!EFI_ERROR (Status)) {
        Status = AgentStrBufAppendLen (&EslBuf, (CONST CHAR8 *)Der, DerLen);
      }

      FreePool (Der);
      if (EFI_ERROR (Status)) {
        AgentStrBufFree (&EslBuf);
        return Status;
      }

      CertCount++;
    }

    Cursor = EndTag + AsciiStrLen (FtrMarker);
  }

  if (CertCount == 0) {
    AgentStrBufFree (&EslBuf);
    return EFI_NOT_FOUND;
  }

  *OutEsl       = (UINT8 *)EslBuf.Data;
  *OutEslSize   = EslBuf.Length;
  *OutCertCount = CertCount;
  return EFI_SUCCESS;
}

EFI_STATUS
AgentTlsLoadCaBundle (
  IN  CONST AGENT_CONFIG  *Config,
  OUT AGENT_TLS_CA_STATE  *State
  )
{
  EFI_STATUS  Status;
  VOID        *RawBuf;
  UINTN       RawSize;
  UINT8       *EslData;
  UINTN       EslSize;
  UINTN       CertCount;
  UINTN       VarSize;
  UINT32      Attr;

  if ((Config == NULL) || (State == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (State, sizeof (AGENT_TLS_CA_STATE));
  AgentTlsFreeCaBundle ();

  RawBuf  = NULL;
  RawSize = 0;
  Status  = AgentReadFileFromEsp (Config->CaCertPath, 240 * 1024, &RawBuf, &RawSize);
  if (!EFI_ERROR (Status) && (RawBuf != NULL) && (RawSize > 0)) {
    EslData   = NULL;
    EslSize   = 0;
    CertCount = 0;

    if (AgentAsciiStrStr ((CONST CHAR8 *)RawBuf, "-----BEGIN CERTIFICATE-----") != NULL) {
      Status = ConvertPemToEsl ((CONST CHAR8 *)RawBuf, RawSize, &EslData, &EslSize, &CertCount);
      FreePool (RawBuf);
    } else {
      Status = ValidateEslBuffer ((CONST UINT8 *)RawBuf, RawSize, &CertCount);
      if (!EFI_ERROR (Status)) {
        EslData = (UINT8 *)RawBuf;
        EslSize = RawSize;
      } else {
        FreePool (RawBuf);
      }
    }

    if (!EFI_ERROR (Status) && (EslData != NULL) && (EslSize > 0)) {
      mLoadedEslData  = EslData;
      mLoadedEslSize  = EslSize;
      mLoadedCertCount = CertCount;

      // Publish TlsCaCertificate variable so HttpDxe/TlsConfigureSession picks it up automatically.
      VarSize = 0;
      Attr    = 0;
      Status  = gRT->GetVariable (
                       EFI_TLS_CA_CERTIFICATE_VARIABLE,
                       &gEfiTlsCaCertificateGuid,
                       &Attr,
                       &VarSize,
                       NULL
                       );
      if (Status == EFI_BUFFER_TOO_SMALL) {
        if ((Attr & EFI_VARIABLE_NON_VOLATILE) != 0) {
          // Clear pre-existing NV variable before writing volatile or overwrite with NV.
          gRT->SetVariable (
                 EFI_TLS_CA_CERTIFICATE_VARIABLE,
                 &gEfiTlsCaCertificateGuid,
                 Attr,
                 0,
                 NULL
                 );
        }
      }

      Status = gRT->SetVariable (
                      EFI_TLS_CA_CERTIFICATE_VARIABLE,
                      &gEfiTlsCaCertificateGuid,
                      EFI_VARIABLE_BOOTSERVICE_ACCESS,
                      EslSize,
                      EslData
                      );
      DEBUG ((DEBUG_ERROR, "[AiAgent] SetVariable(TlsCaCertificate volatile, %u bytes) -> %r\n", (UINT32)EslSize, Status));
      if (Status == EFI_INVALID_PARAMETER) {
        Status = gRT->SetVariable (
                        EFI_TLS_CA_CERTIFICATE_VARIABLE,
                        &gEfiTlsCaCertificateGuid,
                        EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_NON_VOLATILE,
                        EslSize,
                        EslData
                        );
        DEBUG ((DEBUG_ERROR, "[AiAgent] SetVariable(TlsCaCertificate NV, %u bytes) -> %r\n", (UINT32)EslSize, Status));
      }

      State->CaLoaded           = TRUE;
      State->CertCount          = CertCount;
      State->SignatureListBytes = EslSize;
      AsciiSPrint (
        State->Summary,
        sizeof (State->Summary),
        "%u CAs (%uKB)",
        (UINT32)CertCount,
        (UINT32)((EslSize + 1023) / 1024)
        );
      return EFI_SUCCESS;
    }
  }

  // Check if firmware already has TlsCaCertificate enrolled in NVRAM.
  VarSize = 0;
  Status  = gRT->GetVariable (
                   EFI_TLS_CA_CERTIFICATE_VARIABLE,
                   &gEfiTlsCaCertificateGuid,
                   NULL,
                   &VarSize,
                   NULL
                   );
  if ((Status == EFI_BUFFER_TOO_SMALL) && (VarSize > 0)) {
    State->CaLoaded           = TRUE;
    State->SignatureListBytes = VarSize;
    AsciiSPrint (State->Summary, sizeof (State->Summary), "Firmware NVRAM CA (%u KB)", (UINT32)((VarSize + 1023) / 1024));
    return EFI_SUCCESS;
  }

  State->CaLoaded = FALSE;
  AsciiSPrint (
    State->Summary,
    sizeof (State->Summary),
    Config->TlsVerify ? "No CA bundle (add cacerts.esl)" : "TLS Verify OFF (insecure)"
    );
  return EFI_NOT_FOUND;
}

VOID
AgentTlsFreeCaBundle (
  VOID
  )
{
  if (mLoadedEslData != NULL) {
    FreePool (mLoadedEslData);
    mLoadedEslData = NULL;
  }

  mLoadedEslSize   = 0;
  mLoadedCertCount = 0;
}

EFI_STATUS
AgentTlsInjectMemoryBundle (
  IN EFI_HANDLE  HttpChildHandle,
  IN BOOLEAN     TlsVerify
  )
{
  EFI_STATUS                      Status;
  EFI_TLS_PROTOCOL                *Tls;
  EFI_TLS_CONFIGURATION_PROTOCOL  *TlsCfg;
  EFI_TLS_VERIFY                  VerifyMethod;
  UINTN                           Remaining;
  CONST UINT8                     *Ptr;
  EFI_SIGNATURE_LIST              *List;
  EFI_SIGNATURE_DATA              *CertData;
  UINTN                           Count;
  UINTN                           Idx;

  if (HttpChildHandle == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (!TlsVerify) {
    Status = gBS->HandleProtocol (HttpChildHandle, &gEfiTlsProtocolGuid, (VOID **)&Tls);
    if (!EFI_ERROR (Status) && (Tls != NULL)) {
      VerifyMethod = EFI_TLS_VERIFY_NONE;
      Tls->SetSessionData (Tls, EfiTlsVerifyMethod, &VerifyMethod, sizeof (VerifyMethod));
    }

    return EFI_SUCCESS;
  }

  if ((mLoadedEslData == NULL) || (mLoadedEslSize == 0)) {
    return EFI_SUCCESS;
  }

  Status = gBS->HandleProtocol (HttpChildHandle, &gEfiTlsConfigurationProtocolGuid, (VOID **)&TlsCfg);
  if (EFI_ERROR (Status) || (TlsCfg == NULL)) {
    DEBUG ((DEBUG_ERROR, "[AiAgent] HandleProtocol(TlsConfiguration) -> %r\n", Status));
    return Status;
  }

  {
    UINTN  InjectOk = 0;
    UINTN  InjectFail = 0;
    EFI_STATUS  SetSt;

    Remaining = mLoadedEslSize;
    Ptr       = mLoadedEslData;
    while (Remaining >= sizeof (EFI_SIGNATURE_LIST)) {
      List = (EFI_SIGNATURE_LIST *)Ptr;
      if ((List->SignatureListSize < sizeof (EFI_SIGNATURE_LIST)) || (List->SignatureListSize > Remaining)) {
        break;
      }

      CertData = (EFI_SIGNATURE_DATA *)(Ptr + sizeof (EFI_SIGNATURE_LIST) + List->SignatureHeaderSize);
      Count    = (List->SignatureListSize - sizeof (EFI_SIGNATURE_LIST) - List->SignatureHeaderSize) / List->SignatureSize;
      for (Idx = 0; Idx < Count; Idx++) {
        SetSt = TlsCfg->SetData (
                          TlsCfg,
                          EfiTlsConfigDataTypeCACertificate,
                          CertData->SignatureData,
                          List->SignatureSize - sizeof (CertData->SignatureOwner)
                          );
        if (EFI_ERROR (SetSt)) {
          InjectFail++;
        } else {
          InjectOk++;
        }

        CertData = (EFI_SIGNATURE_DATA *)((UINT8 *)CertData + List->SignatureSize);
      }

      Remaining -= List->SignatureListSize;
      Ptr       += List->SignatureListSize;
    }

    DEBUG ((DEBUG_ERROR, "[AiAgent] TlsCfg CA inject ok=%u fail=%u\n", (UINT32)InjectOk, (UINT32)InjectFail));
  }

  return EFI_SUCCESS;
}
