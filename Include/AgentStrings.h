/** @file
  EDK II HII String Package helper backed by UefiAiAgentStrings.uni.
  Supports RFC 4646 language tags, automatic PlatformLang detection,
  dynamic language cycling, and UTF-8 caching.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"
#include <Uefi/UefiInternalFormRepresentation.h>

/**
  Register UefiAiAgentStrings.uni in the UEFI HII database and select the
  preferred RFC 4646 language (or "auto" to follow UEFI PlatformLang).
**/
EFI_STATUS
AgentStrInit (
  IN CONST CHAR8  *PreferredLang OPTIONAL
  );

/**
  Free cached UTF-8 strings and remove the registered HII package list.
**/
VOID
AgentStrShutdown (
  VOID
  );

/**
  Fetch and cache a localized string from the HII string package as UTF-8.
  Returned pointer remains valid until the next AgentStrSetLanguage /
  AgentStrCycleLanguage / AgentStrShutdown call.
**/
CONST CHAR8 *
AgentStr (
  IN EFI_STRING_ID  StringId
  );

/**
  Switch the active HII language by RFC 4646 tag, short alias ("zh"/"en"),
  or "auto" (follow UEFI PlatformLang). Clears the UTF-8 string cache.
**/
BOOLEAN
AgentStrSetLanguage (
  IN CONST CHAR8  *LangCode
  );

/**
  Cycle to the next language defined in UefiAiAgentStrings.uni.
**/
VOID
AgentStrCycleLanguage (
  VOID
  );

/**
  Return the active RFC 4646 language code (e.g. "zh-CN" or "en-US").
**/
CONST CHAR8 *
AgentStrGetLanguage (
  VOID
  );

/**
  Return the semicolon-separated list of supported languages from HII.
**/
CONST CHAR8 *
AgentStrGetSupportedLanguages (
  VOID
  );

/**
  Return the number of languages defined in UefiAiAgentStrings.uni.
**/
UINTN
AgentStrGetLanguageCount (
  VOID
  );

/**
  Return the active language index (0..AgentStrGetLanguageCount()-1).
**/
UINTN
AgentStrGetActiveLanguageIndex (
  VOID
  );

/**
  Return the RFC 4646 tag for the given language index (e.g. "zh-CN").
**/
CONST CHAR8 *
AgentStrGetLanguageTag (
  IN UINTN  Index
  );

/**
  Return the localized self-name (STR_LANG_SELF_NAME) for the given index.
**/
CONST CHAR8 *
AgentStrGetLanguageDisplayName (
  IN UINTN  Index
  );
