/** @file
  EDK II HII String Package loader and UTF-8 cache for UefiAiAgentStrings.uni.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentStrings.h"
#include <Library/HiiLib.h>
#include <Library/UefiHiiServicesLib.h>
#include <Library/UefiLib.h>
#include <Guid/GlobalVariable.h>

extern UINT8  UefiAiAgentStrings[];

#define AGENT_STR_MAX_LANGS      16
#define AGENT_STR_LANG_TAG_MAX   16
#define AGENT_STR_INIT_CACHE_CAP 256

STATIC EFI_HII_HANDLE  mHiiHandle                         = NULL;
STATIC CHAR8           *mSupportedRaw                     = NULL;
STATIC CHAR8           mLangList[AGENT_STR_MAX_LANGS][AGENT_STR_LANG_TAG_MAX];
STATIC CHAR8           *mLangNames[AGENT_STR_MAX_LANGS];
STATIC UINTN           mLangCount                         = 0;
STATIC UINTN           mActiveLangIdx                     = 0;
STATIC CHAR8           mActiveLang[AGENT_STR_LANG_TAG_MAX] = "zh-CN";
STATIC CHAR8           **mUtf8Cache                       = NULL;
STATIC UINTN           mUtf8CacheCap                      = 0;

STATIC
VOID
ClearUtf8Cache (
  VOID
  )
{
  UINTN  Idx;

  if (mUtf8Cache == NULL) {
    return;
  }

  for (Idx = 0; Idx < mUtf8CacheCap; Idx++) {
    if (mUtf8Cache[Idx] != NULL) {
      FreePool (mUtf8Cache[Idx]);
      mUtf8Cache[Idx] = NULL;
    }
  }
}

STATIC
BOOLEAN
EnsureUtf8CacheCapacity (
  IN UINTN  NeededIndex
  )
{
  UINTN  NewCap;
  CHAR8  **NewBuf;

  if (NeededIndex < mUtf8CacheCap) {
    return (mUtf8Cache != NULL);
  }

  NewCap = (mUtf8CacheCap > 0) ? mUtf8CacheCap : AGENT_STR_INIT_CACHE_CAP;
  while (NewCap <= NeededIndex) {
    NewCap *= 2U;
  }

  NewBuf = AllocateZeroPool (NewCap * sizeof (CHAR8 *));
  if (NewBuf == NULL) {
    return FALSE;
  }

  if ((mUtf8Cache != NULL) && (mUtf8CacheCap > 0)) {
    CopyMem (NewBuf, mUtf8Cache, mUtf8CacheCap * sizeof (CHAR8 *));
    FreePool (mUtf8Cache);
  }

  mUtf8Cache    = NewBuf;
  mUtf8CacheCap = NewCap;
  return TRUE;
}

STATIC
VOID
ParseSupportedLanguages (
  IN CONST CHAR8  *Raw
  )
{
  CONST CHAR8  *P = Raw;

  mLangCount = 0;
  if (P == NULL) {
    return;
  }

  while ((*P != '\0') && (mLangCount < AGENT_STR_MAX_LANGS)) {
    UINTN  Len = 0;

    while ((*P == ' ') || (*P == '\t') || (*P == ';')) {
      P++;
    }

    if (*P == '\0') {
      break;
    }

    while ((*P != '\0') && (*P != ';') && (Len + 1 < AGENT_STR_LANG_TAG_MAX)) {
      mLangList[mLangCount][Len++] = *P++;
    }

    mLangList[mLangCount][Len] = '\0';
    while ((*P != '\0') && (*P != ';')) {
      P++;
    }

    if (Len > 0) {
      mLangCount++;
    }
  }
}

STATIC
INTN
FindLanguageIndex (
  IN CONST CHAR8  *Tag
  )
{
  UINTN        Idx;
  UINTN        TagLen;
  CONST CHAR8  *Target;

  if ((Tag == NULL) || (*Tag == '\0') || (mLangCount == 0)) {
    return -1;
  }

  while ((*Tag == ' ') || (*Tag == '\t')) {
    Tag++;
  }

  Target = Tag;
  if ((AgentAsciiStriCmp (Tag, "zh") == 0) ||
      (AgentAsciiStriCmp (Tag, "cn") == 0) ||
      (AgentAsciiStriCmp (Tag, "chinese") == 0) ||
      (AgentAsciiStriCmp (Tag, "zh_cn") == 0))
  {
    Target = "zh-CN";
  } else if ((AgentAsciiStriCmp (Tag, "en") == 0) ||
             (AgentAsciiStriCmp (Tag, "english") == 0) ||
             (AgentAsciiStriCmp (Tag, "en_us") == 0))
  {
    Target = "en-US";
  }

  // Exact match (case-insensitive)
  for (Idx = 0; Idx < mLangCount; Idx++) {
    if (AgentAsciiStriCmp (mLangList[Idx], Target) == 0) {
      return (INTN)Idx;
    }
  }

  // Prefix match (e.g. "ja" -> "ja-JP", "zh-Hans" -> "zh-CN" fallback only if exact prefix matches)
  TagLen = AsciiStrLen (Target);
  if (TagLen >= 2) {
    for (Idx = 0; Idx < mLangCount; Idx++) {
      if ((AgentAsciiStrniCmp (mLangList[Idx], Target, TagLen) == 0) &&
          ((mLangList[Idx][TagLen] == '\0') || (mLangList[Idx][TagLen] == '-')))
      {
        return (INTN)Idx;
      }
    }
  }

  return -1;
}

STATIC
INTN
ResolvePlatformLanguageIndex (
  VOID
  )
{
  CHAR8  *PlatformLang = NULL;
  UINTN  DataSize      = 0;
  CHAR8  *Best;
  INTN   Idx           = -1;

  if (mSupportedRaw == NULL) {
    return 0;
  }

  GetEfiGlobalVariable2 (L"PlatformLang", (VOID **)&PlatformLang, &DataSize);
  Best = GetBestLanguage (
           mSupportedRaw,
           FALSE,
           (PlatformLang != NULL) ? PlatformLang : "",
           "zh-CN",
           NULL
           );
  if (PlatformLang != NULL) {
    FreePool (PlatformLang);
  }

  if (Best != NULL) {
    Idx = FindLanguageIndex (Best);
    FreePool (Best);
  }

  return (Idx >= 0) ? Idx : 0;
}

STATIC
VOID
ApplyLanguageIndex (
  IN UINTN  NewIdx
  )
{
  if ((mLangCount == 0) || (NewIdx >= mLangCount)) {
    return;
  }

  if ((mActiveLangIdx != NewIdx) || (AsciiStrCmp (mActiveLang, mLangList[NewIdx]) != 0)) {
    ClearUtf8Cache ();
  }

  mActiveLangIdx = NewIdx;
  AsciiSPrint (mActiveLang, sizeof (mActiveLang), "%a", mLangList[NewIdx]);
}

EFI_STATUS
AgentStrInit (
  IN CONST CHAR8  *PreferredLang OPTIONAL
  )
{
  INTN  Idx;

  if (mHiiHandle != NULL) {
    return EFI_SUCCESS;
  }

  if (gHiiDatabase == NULL) {
    return EFI_NOT_FOUND;
  }

  mHiiHandle = HiiAddPackages (
                 &gEfiCallerIdGuid,
                 NULL,
                 UefiAiAgentStrings,
                 NULL
                 );
  if (mHiiHandle == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  mSupportedRaw = HiiGetSupportedLanguages (mHiiHandle);
  ParseSupportedLanguages (mSupportedRaw);
  EnsureUtf8CacheCapacity (AGENT_STR_INIT_CACHE_CAP - 1U);

  for (Idx = 0; Idx < (INTN)mLangCount; Idx++) {
    EFI_STRING  SelfWide = HiiGetString (mHiiHandle, STRING_TOKEN (STR_LANG_SELF_NAME), mLangList[Idx]);
    CHAR8       *SelfUtf8 = NULL;
    mLangNames[Idx] = NULL;
    if (SelfWide != NULL) {
      if (!EFI_ERROR (AgentUcs2ToUtf8 (SelfWide, &SelfUtf8)) && (SelfUtf8 != NULL)) {
        mLangNames[Idx] = SelfUtf8;
      }

      FreePool (SelfWide);
    }
  }

  if (mLangCount > 0) {
    if ((PreferredLang == NULL) || (*PreferredLang == '\0') ||
        (AgentAsciiStriCmp (PreferredLang, "auto") == 0))
    {
      Idx = ResolvePlatformLanguageIndex ();
    } else {
      Idx = FindLanguageIndex (PreferredLang);
      if (Idx < 0) {
        Idx = ResolvePlatformLanguageIndex ();
      }
    }

    ApplyLanguageIndex ((Idx >= 0) ? (UINTN)Idx : 0U);
  }

  return EFI_SUCCESS;
}

VOID
AgentStrShutdown (
  VOID
  )
{
  ClearUtf8Cache ();
  if (mUtf8Cache != NULL) {
    FreePool (mUtf8Cache);
    mUtf8Cache    = NULL;
    mUtf8CacheCap = 0;
  }

  if (mSupportedRaw != NULL) {
    FreePool (mSupportedRaw);
    mSupportedRaw = NULL;
  }

  {
    UINTN  Idx;
    for (Idx = 0; Idx < AGENT_STR_MAX_LANGS; Idx++) {
      if (mLangNames[Idx] != NULL) {
        FreePool (mLangNames[Idx]);
        mLangNames[Idx] = NULL;
      }
    }
  }

  if (mHiiHandle != NULL) {
    HiiRemovePackages (mHiiHandle);
    mHiiHandle = NULL;
  }

  mLangCount     = 0;
  mActiveLangIdx = 0;
}

BOOLEAN
AgentStrSetLanguage (
  IN CONST CHAR8  *LangCode
  )
{
  INTN  Idx;

  if ((LangCode == NULL) || (*LangCode == '\0') || (mLangCount == 0)) {
    return FALSE;
  }

  while ((*LangCode == ' ') || (*LangCode == '\t')) {
    LangCode++;
  }

  if (AgentAsciiStriCmp (LangCode, "auto") == 0) {
    Idx = ResolvePlatformLanguageIndex ();
  } else {
    Idx = FindLanguageIndex (LangCode);
  }

  if (Idx < 0) {
    return FALSE;
  }

  ApplyLanguageIndex ((UINTN)Idx);
  return TRUE;
}

VOID
AgentStrCycleLanguage (
  VOID
  )
{
  if (mLangCount == 0) {
    return;
  }

  ApplyLanguageIndex ((mActiveLangIdx + 1U) % mLangCount);
}

CONST CHAR8 *
AgentStrGetLanguage (
  VOID
  )
{
  return mActiveLang;
}

CONST CHAR8 *
AgentStrGetSupportedLanguages (
  VOID
  )
{
  return (mSupportedRaw != NULL) ? mSupportedRaw : mActiveLang;
}

UINTN
AgentStrGetLanguageCount (
  VOID
  )
{
  return mLangCount;
}

UINTN
AgentStrGetActiveLanguageIndex (
  VOID
  )
{
  return mActiveLangIdx;
}

CONST CHAR8 *
AgentStrGetLanguageTag (
  IN UINTN  Index
  )
{
  if (Index >= mLangCount) {
    return mActiveLang;
  }

  return mLangList[Index];
}

CONST CHAR8 *
AgentStrGetLanguageDisplayName (
  IN UINTN  Index
  )
{
  if (Index >= mLangCount) {
    return mActiveLang;
  }

  if ((mLangNames[Index] != NULL) && (mLangNames[Index][0] != '\0')) {
    return mLangNames[Index];
  }

  return mLangList[Index];
}

CONST CHAR8 *
AgentStr (
  IN EFI_STRING_ID  StringId
  )
{
  EFI_STRING  WideStr;
  CHAR8       *Utf8Str = NULL;

  if ((mHiiHandle == NULL) || (StringId == 0)) {
    return "";
  }

  if (EnsureUtf8CacheCapacity ((UINTN)StringId) && (mUtf8Cache[StringId] != NULL)) {
    return mUtf8Cache[StringId];
  }

  WideStr = HiiGetString (mHiiHandle, StringId, mActiveLang);
  if (WideStr == NULL) {
    WideStr = HiiGetString (mHiiHandle, StringId, NULL);
    if (WideStr == NULL) {
      return "";
    }
  }

  if (EFI_ERROR (AgentUcs2ToUtf8 (WideStr, &Utf8Str)) || (Utf8Str == NULL)) {
    FreePool (WideStr);
    return "";
  }

  FreePool (WideStr);
  if ((mUtf8Cache != NULL) && ((UINTN)StringId < mUtf8CacheCap)) {
    mUtf8Cache[StringId] = Utf8Str;
    return mUtf8Cache[StringId];
  }

  return Utf8Str;
}
