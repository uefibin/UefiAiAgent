## @file
#  OVMF X64 wrapper DSC with OpenSSL Security Level 2 for public HTTPS LLM APIs.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
##

[Defines]
  PLATFORM_NAME                  = Ovmf
  PLATFORM_GUID                  = 5a9e7754-d81b-49ea-85ad-69eaa7b1539b
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/OvmfX64
  SUPPORTED_ARCHITECTURES        = X64
  BUILD_TARGETS                  = NOOPT|DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = UefiAiAgentPkg/OvmfAiAgentX64.fdf

!include OvmfPkg/OvmfPkgX64.dsc

[LibraryClasses]
!if $(NETWORK_TLS_ENABLE) == TRUE
  TlsLib|UefiAiAgentPkg/Library/TlsLibSecLevel2/TlsLibSecLevel2.inf
!endif

[PcdsFixedAtBuild]
  # Default NetworkPkg PcdHttpIoTimeout is 5000ms (5s), too short for long LLM inference.
  gEfiNetworkPkgTokenSpaceGuid.PcdHttpIoTimeout|120000

[Components]
  MdeModulePkg/Bus/Isa/Ps2MouseDxe/Ps2MouseDxe.inf
  MdeModulePkg/Bus/Usb/UsbMouseDxe/UsbMouseDxe.inf
