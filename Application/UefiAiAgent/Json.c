/** @file
  Zero-dependency UTF-8 JSON parser and serializer for UEFI & host tests.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentJson.h"

#ifdef AGENT_HOST_UNIT_TEST
#ifdef AGENT_NO_LIBC
void *host_calloc(size_t n, size_t sz);
void  host_free(void *p);
void *host_memcpy(void *dst, const void *src, size_t n);
size_t host_strlen(const char *s);
int   host_strcmp(const char *a, const char *b);
#define AllocateZeroPool(sz)    host_calloc (1, (sz))
#define FreePool(p)             host_free (p)
#define CopyMem(dst, src, sz)   host_memcpy ((dst), (src), (sz))
#define AsciiStrLen(s)          host_strlen (s)
#define AsciiStrCmp(a, b)       host_strcmp ((a), (b))
#else
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#define AllocateZeroPool(sz)    calloc (1, (sz))
#define FreePool(p)             free (p)
#define CopyMem(dst, src, sz)   memcpy ((dst), (src), (sz))
#define AsciiStrLen(s)          strlen (s)
#define AsciiStrCmp(a, b)       strcmp ((a), (b))
#endif
#endif

#define JSON_MAX_DEPTH  32

#ifdef AGENT_HOST_UNIT_TEST
EFI_STATUS
AgentStrBufInit (
  AGENT_STRBUF  *Buf,
  UINTN         InitialCapacity
  )
{
  UINTN  Cap = (InitialCapacity < 64) ? 64 : InitialCapacity;
  Buf->Data = AllocateZeroPool (Cap);
  if (Buf->Data == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Buf->Length   = 0;
  Buf->Capacity = Cap;
  return EFI_SUCCESS;
}

VOID
AgentStrBufFree (
  AGENT_STRBUF  *Buf
  )
{
  if (Buf && Buf->Data) {
    FreePool (Buf->Data);
    Buf->Data = NULL;
  }
  if (Buf) {
    Buf->Length   = 0;
    Buf->Capacity = 0;
  }
}

EFI_STATUS
AgentStrBufAppendLen (
  AGENT_STRBUF  *Buf,
  const CHAR8   *Str,
  UINTN         Len
  )
{
  UINTN  Needed;
  UINTN  NewCap;
  CHAR8  *NewData;

  if (Buf == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (Buf->Data == NULL) {
    if (EFI_ERROR (AgentStrBufInit (Buf, Len + 64))) {
      return EFI_OUT_OF_RESOURCES;
    }
  }
  Needed = Buf->Length + Len + 1;
  if (Needed > Buf->Capacity) {
    NewCap = Buf->Capacity;
    while (NewCap < Needed) {
      NewCap *= 2;
    }
    NewData = AllocateZeroPool (NewCap);
    if (NewData == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
    CopyMem (NewData, Buf->Data, Buf->Length);
    FreePool (Buf->Data);
    Buf->Data     = NewData;
    Buf->Capacity = NewCap;
  }
  if (Len > 0) {
    CopyMem (Buf->Data + Buf->Length, Str, Len);
    Buf->Length += Len;
  }
  Buf->Data[Buf->Length] = '\0';
  return EFI_SUCCESS;
}

EFI_STATUS
AgentStrBufAppend (
  AGENT_STRBUF  *Buf,
  const CHAR8   *Str
  )
{
  if (Str == NULL) {
    return EFI_SUCCESS;
  }
  return AgentStrBufAppendLen (Buf, Str, AsciiStrLen (Str));
}

EFI_STATUS
AgentStrBufAppendChar (
  AGENT_STRBUF  *Buf,
  CHAR8         Ch
  )
{
  return AgentStrBufAppendLen (Buf, &Ch, 1);
}
#endif

typedef struct {
  CONST CHAR8  *Text;
  UINTN        Length;
  UINTN        Pos;
} JSON_PARSER;

static VOID
SkipWs (
  IN OUT JSON_PARSER  *P
  )
{
  CHAR8  C;

  while (P->Pos < P->Length) {
    C = P->Text[P->Pos];
    if ((C == ' ') || (C == '\t') || (C == '\r') || (C == '\n')) {
      P->Pos++;
    } else {
      break;
    }
  }
}

static EFI_STATUS
ParseValue (
  IN OUT JSON_PARSER  *P,
  IN     UINTN        Depth,
  OUT    JSON_VALUE   **OutVal
  );

static BOOLEAN
ParseHex4 (
  IN  CONST CHAR8  *S,
  OUT UINT32       *OutVal
  )
{
  UINTN   Idx;
  UINT32  Val;
  CHAR8   C;

  Val = 0;
  for (Idx = 0; Idx < 4; Idx++) {
    C = S[Idx];
    Val <<= 4;
    if ((C >= '0') && (C <= '9')) {
      Val |= (UINT32)(C - '0');
    } else if ((C >= 'a') && (C <= 'f')) {
      Val |= (UINT32)(C - 'a' + 10);
    } else if ((C >= 'A') && (C <= 'F')) {
      Val |= (UINT32)(C - 'A' + 10);
    } else {
      return FALSE;
    }
  }

  *OutVal = Val;
  return TRUE;
}

static EFI_STATUS
AppendCodepointUtf8 (
  IN OUT AGENT_STRBUF  *Buf,
  IN     UINT32        Cp
  )
{
  CHAR8  Tmp[4];

  if (Cp < 0x80) {
    Tmp[0] = (CHAR8)Cp;
    return AgentStrBufAppendLen (Buf, Tmp, 1);
  } else if (Cp < 0x800) {
    Tmp[0] = (CHAR8)(0xC0 | (Cp >> 6));
    Tmp[1] = (CHAR8)(0x80 | (Cp & 0x3F));
    return AgentStrBufAppendLen (Buf, Tmp, 2);
  } else if (Cp <= 0xFFFF) {
    Tmp[0] = (CHAR8)(0xE0 | (Cp >> 12));
    Tmp[1] = (CHAR8)(0x80 | ((Cp >> 6) & 0x3F));
    Tmp[2] = (CHAR8)(0x80 | (Cp & 0x3F));
    return AgentStrBufAppendLen (Buf, Tmp, 3);
  } else {
    Tmp[0] = (CHAR8)(0xF0 | (Cp >> 18));
    Tmp[1] = (CHAR8)(0x80 | ((Cp >> 12) & 0x3F));
    Tmp[2] = (CHAR8)(0x80 | ((Cp >> 6) & 0x3F));
    Tmp[3] = (CHAR8)(0x80 | (Cp & 0x3F));
    return AgentStrBufAppendLen (Buf, Tmp, 4);
  }
}

static EFI_STATUS
ParseRawString (
  IN OUT JSON_PARSER  *P,
  OUT    CHAR8        **OutStr
  )
{
  AGENT_STRBUF  Buf;
  EFI_STATUS    Status;
  CHAR8         C;
  UINT32        Cp;
  UINT32        LowSurr;

  if ((P->Pos >= P->Length) || (P->Text[P->Pos] != '"')) {
    return EFI_INVALID_PARAMETER;
  }

  P->Pos++;
  Status = AgentStrBufInit (&Buf, 64);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  while (P->Pos < P->Length) {
    C = P->Text[P->Pos++];
    if (C == '"') {
      *OutStr = Buf.Data;
      return EFI_SUCCESS;
    }

    if ((UINT8)C < 0x20) {
      AgentStrBufFree (&Buf);
      return EFI_INVALID_PARAMETER;
    }

    if (C == '\\') {
      if (P->Pos >= P->Length) {
        AgentStrBufFree (&Buf);
        return EFI_INVALID_PARAMETER;
      }

      C = P->Text[P->Pos++];
      switch (C) {
        case '"':
        case '\\':
        case '/':
          Status = AgentStrBufAppendChar (&Buf, C);
          break;
        case 'b':
          Status = AgentStrBufAppendChar (&Buf, '\b');
          break;
        case 'f':
          Status = AgentStrBufAppendChar (&Buf, '\f');
          break;
        case 'n':
          Status = AgentStrBufAppendChar (&Buf, '\n');
          break;
        case 'r':
          Status = AgentStrBufAppendChar (&Buf, '\r');
          break;
        case 't':
          Status = AgentStrBufAppendChar (&Buf, '\t');
          break;
        case 'u':
          if (P->Pos + 4 > P->Length) {
            AgentStrBufFree (&Buf);
            return EFI_INVALID_PARAMETER;
          }

          if (!ParseHex4 (P->Text + P->Pos, &Cp)) {
            AgentStrBufFree (&Buf);
            return EFI_INVALID_PARAMETER;
          }

          P->Pos += 4;
          if ((Cp >= 0xD800) && (Cp <= 0xDBFF)) {
            if ((P->Pos + 6 <= P->Length) && (P->Text[P->Pos] == '\\') && (P->Text[P->Pos + 1] == 'u') &&
                ParseHex4 (P->Text + P->Pos + 2, &LowSurr) &&
                (LowSurr >= 0xDC00) && (LowSurr <= 0xDFFF))
            {
              Cp      = 0x10000 + (((Cp - 0xD800) << 10) | (LowSurr - 0xDC00));
              P->Pos += 6;
            }
          }

          Status = AppendCodepointUtf8 (&Buf, Cp);
          break;
        default:
          AgentStrBufFree (&Buf);
          return EFI_INVALID_PARAMETER;
      }

      if (EFI_ERROR (Status)) {
        AgentStrBufFree (&Buf);
        return Status;
      }
    } else {
      Status = AgentStrBufAppendChar (&Buf, C);
      if (EFI_ERROR (Status)) {
        AgentStrBufFree (&Buf);
        return Status;
      }
    }
  }

  AgentStrBufFree (&Buf);
  return EFI_INVALID_PARAMETER;
}

static EFI_STATUS
ParseNumber (
  IN OUT JSON_PARSER  *P,
  OUT    JSON_VALUE   **OutVal
  )
{
  UINTN       Start;
  UINTN       End;
  UINTN       RawLen;
  JSON_VALUE  *Val;
  INT64       Sign;
  INT64       Acc;
  UINTN       Idx;
  BOOLEAN     IsInt;

  Start = P->Pos;
  if ((P->Pos < P->Length) && (P->Text[P->Pos] == '-')) {
    P->Pos++;
  }

  if ((P->Pos >= P->Length) || (P->Text[P->Pos] < '0') || (P->Text[P->Pos] > '9')) {
    return EFI_INVALID_PARAMETER;
  }

  if (P->Text[P->Pos] == '0') {
    P->Pos++;
  } else {
    while ((P->Pos < P->Length) && (P->Text[P->Pos] >= '0') && (P->Text[P->Pos] <= '9')) {
      P->Pos++;
    }
  }

  IsInt = TRUE;
  if ((P->Pos < P->Length) && (P->Text[P->Pos] == '.')) {
    IsInt = FALSE;
    P->Pos++;
    if ((P->Pos >= P->Length) || (P->Text[P->Pos] < '0') || (P->Text[P->Pos] > '9')) {
      return EFI_INVALID_PARAMETER;
    }

    while ((P->Pos < P->Length) && (P->Text[P->Pos] >= '0') && (P->Text[P->Pos] <= '9')) {
      P->Pos++;
    }
  }

  if ((P->Pos < P->Length) && ((P->Text[P->Pos] == 'e') || (P->Text[P->Pos] == 'E'))) {
    IsInt = FALSE;
    P->Pos++;
    if ((P->Pos < P->Length) && ((P->Text[P->Pos] == '+') || (P->Text[P->Pos] == '-'))) {
      P->Pos++;
    }

    if ((P->Pos >= P->Length) || (P->Text[P->Pos] < '0') || (P->Text[P->Pos] > '9')) {
      return EFI_INVALID_PARAMETER;
    }

    while ((P->Pos < P->Length) && (P->Text[P->Pos] >= '0') && (P->Text[P->Pos] <= '9')) {
      P->Pos++;
    }
  }

  End    = P->Pos;
  RawLen = End - Start;
  Val    = AllocateZeroPool (sizeof (JSON_VALUE));
  if (Val == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Val->Type          = JSON_NUMBER;
  Val->U.NumVal.Raw  = AllocateZeroPool (RawLen + 1);
  if (Val->U.NumVal.Raw == NULL) {
    FreePool (Val);
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (Val->U.NumVal.Raw, P->Text + Start, RawLen);
  Val->U.NumVal.Raw[RawLen] = '\0';

  Sign = 1;
  Idx  = 0;
  if (Val->U.NumVal.Raw[0] == '-') {
    Sign = -1;
    Idx  = 1;
  }

  Acc = 0;
  if (IsInt) {
    while (Idx < RawLen) {
      Acc = Acc * 10 + (INT64)(Val->U.NumVal.Raw[Idx] - '0');
      Idx++;
    }

    Val->U.NumVal.IntVal = Acc * Sign;
  } else {
    while ((Idx < RawLen) && (Val->U.NumVal.Raw[Idx] >= '0') && (Val->U.NumVal.Raw[Idx] <= '9')) {
      Acc = Acc * 10 + (INT64)(Val->U.NumVal.Raw[Idx] - '0');
      Idx++;
    }

    Val->U.NumVal.IntVal = Acc * Sign;
  }

  *OutVal = Val;
  return EFI_SUCCESS;
}

static EFI_STATUS
ArrayAppend (
  IN OUT JSON_VALUE  *Arr,
  IN     JSON_VALUE  *Item
  )
{
  UINTN       NewCap;
  JSON_VALUE  **NewItems;

  if (Arr->U.ArrayVal.Count == Arr->U.ArrayVal.Capacity) {
    NewCap   = (Arr->U.ArrayVal.Capacity == 0) ? 8 : (Arr->U.ArrayVal.Capacity * 2);
    NewItems = AllocateZeroPool (NewCap * sizeof (JSON_VALUE *));
    if (NewItems == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    if (Arr->U.ArrayVal.Count > 0) {
      CopyMem (NewItems, Arr->U.ArrayVal.Items, Arr->U.ArrayVal.Count * sizeof (JSON_VALUE *));
      FreePool (Arr->U.ArrayVal.Items);
    }

    Arr->U.ArrayVal.Items    = NewItems;
    Arr->U.ArrayVal.Capacity = NewCap;
  }

  Arr->U.ArrayVal.Items[Arr->U.ArrayVal.Count++] = Item;
  return EFI_SUCCESS;
}

static EFI_STATUS
ObjectAppend (
  IN OUT JSON_VALUE  *Obj,
  IN     CHAR8       *Key,
  IN     JSON_VALUE  *Val
  )
{
  UINTN    NewCap;
  JSON_KV  *NewEntries;

  if (Obj->U.ObjectVal.Count == Obj->U.ObjectVal.Capacity) {
    NewCap     = (Obj->U.ObjectVal.Capacity == 0) ? 8 : (Obj->U.ObjectVal.Capacity * 2);
    NewEntries = AllocateZeroPool (NewCap * sizeof (JSON_KV));
    if (NewEntries == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    if (Obj->U.ObjectVal.Count > 0) {
      CopyMem (NewEntries, Obj->U.ObjectVal.Entries, Obj->U.ObjectVal.Count * sizeof (JSON_KV));
      FreePool (Obj->U.ObjectVal.Entries);
    }

    Obj->U.ObjectVal.Entries  = NewEntries;
    Obj->U.ObjectVal.Capacity = NewCap;
  }

  Obj->U.ObjectVal.Entries[Obj->U.ObjectVal.Count].Key   = Key;
  Obj->U.ObjectVal.Entries[Obj->U.ObjectVal.Count].Value = Val;
  Obj->U.ObjectVal.Count++;
  return EFI_SUCCESS;
}

static EFI_STATUS
ParseArray (
  IN OUT JSON_PARSER  *P,
  IN     UINTN        Depth,
  OUT    JSON_VALUE   **OutVal
  )
{
  JSON_VALUE  *Arr;
  JSON_VALUE  *Item;
  EFI_STATUS  Status;

  P->Pos++;
  Arr = AllocateZeroPool (sizeof (JSON_VALUE));
  if (Arr == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Arr->Type = JSON_ARRAY;
  SkipWs (P);
  if ((P->Pos < P->Length) && (P->Text[P->Pos] == ']')) {
    P->Pos++;
    *OutVal = Arr;
    return EFI_SUCCESS;
  }

  while (P->Pos < P->Length) {
    Item   = NULL;
    Status = ParseValue (P, Depth + 1, &Item);
    if (EFI_ERROR (Status)) {
      JsonFree (Arr);
      return Status;
    }

    Status = ArrayAppend (Arr, Item);
    if (EFI_ERROR (Status)) {
      JsonFree (Item);
      JsonFree (Arr);
      return Status;
    }

    SkipWs (P);
    if (P->Pos >= P->Length) {
      break;
    }

    if (P->Text[P->Pos] == ',') {
      P->Pos++;
      SkipWs (P);
      continue;
    }

    if (P->Text[P->Pos] == ']') {
      P->Pos++;
      *OutVal = Arr;
      return EFI_SUCCESS;
    }

    break;
  }

  JsonFree (Arr);
  return EFI_INVALID_PARAMETER;
}

static EFI_STATUS
ParseObject (
  IN OUT JSON_PARSER  *P,
  IN     UINTN        Depth,
  OUT    JSON_VALUE   **OutVal
  )
{
  JSON_VALUE  *Obj;
  CHAR8       *Key;
  JSON_VALUE  *Val;
  EFI_STATUS  Status;

  P->Pos++;
  Obj = AllocateZeroPool (sizeof (JSON_VALUE));
  if (Obj == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Obj->Type = JSON_OBJECT;
  SkipWs (P);
  if ((P->Pos < P->Length) && (P->Text[P->Pos] == '}')) {
    P->Pos++;
    *OutVal = Obj;
    return EFI_SUCCESS;
  }

  while (P->Pos < P->Length) {
    SkipWs (P);
    Key    = NULL;
    Status = ParseRawString (P, &Key);
    if (EFI_ERROR (Status)) {
      JsonFree (Obj);
      return Status;
    }

    SkipWs (P);
    if ((P->Pos >= P->Length) || (P->Text[P->Pos] != ':')) {
      FreePool (Key);
      JsonFree (Obj);
      return EFI_INVALID_PARAMETER;
    }

    P->Pos++;
    Val    = NULL;
    Status = ParseValue (P, Depth + 1, &Val);
    if (EFI_ERROR (Status)) {
      FreePool (Key);
      JsonFree (Obj);
      return Status;
    }

    Status = ObjectAppend (Obj, Key, Val);
    if (EFI_ERROR (Status)) {
      FreePool (Key);
      JsonFree (Val);
      JsonFree (Obj);
      return Status;
    }

    SkipWs (P);
    if (P->Pos >= P->Length) {
      break;
    }

    if (P->Text[P->Pos] == ',') {
      P->Pos++;
      continue;
    }

    if (P->Text[P->Pos] == '}') {
      P->Pos++;
      *OutVal = Obj;
      return EFI_SUCCESS;
    }

    break;
  }

  JsonFree (Obj);
  return EFI_INVALID_PARAMETER;
}

static EFI_STATUS
ParseValue (
  IN OUT JSON_PARSER  *P,
  IN     UINTN        Depth,
  OUT    JSON_VALUE   **OutVal
  )
{
  CHAR8       C;
  JSON_VALUE  *Val;
  CHAR8       *Str;
  EFI_STATUS  Status;

  if (Depth > JSON_MAX_DEPTH) {
    return EFI_INVALID_PARAMETER;
  }

  SkipWs (P);
  if (P->Pos >= P->Length) {
    return EFI_INVALID_PARAMETER;
  }

  C = P->Text[P->Pos];
  if (C == '{') {
    return ParseObject (P, Depth, OutVal);
  }

  if (C == '[') {
    return ParseArray (P, Depth, OutVal);
  }

  if (C == '"') {
    Str    = NULL;
    Status = ParseRawString (P, &Str);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Val = AllocateZeroPool (sizeof (JSON_VALUE));
    if (Val == NULL) {
      FreePool (Str);
      return EFI_OUT_OF_RESOURCES;
    }

    Val->Type     = JSON_STRING;
    Val->U.StrVal = Str;
    *OutVal       = Val;
    return EFI_SUCCESS;
  }

  if ((C == '-') || ((C >= '0') && (C <= '9'))) {
    return ParseNumber (P, OutVal);
  }

  if ((P->Pos + 4 <= P->Length) &&
      (P->Text[P->Pos] == 't') && (P->Text[P->Pos + 1] == 'r') &&
      (P->Text[P->Pos + 2] == 'u') && (P->Text[P->Pos + 3] == 'e'))
  {
    P->Pos += 4;
    Val     = AllocateZeroPool (sizeof (JSON_VALUE));
    if (Val == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    Val->Type      = JSON_BOOL;
    Val->U.BoolVal = TRUE;
    *OutVal        = Val;
    return EFI_SUCCESS;
  }

  if ((P->Pos + 5 <= P->Length) &&
      (P->Text[P->Pos] == 'f') && (P->Text[P->Pos + 1] == 'a') &&
      (P->Text[P->Pos + 2] == 'l') && (P->Text[P->Pos + 3] == 's') &&
      (P->Text[P->Pos + 4] == 'e'))
  {
    P->Pos += 5;
    Val     = AllocateZeroPool (sizeof (JSON_VALUE));
    if (Val == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    Val->Type      = JSON_BOOL;
    Val->U.BoolVal = FALSE;
    *OutVal        = Val;
    return EFI_SUCCESS;
  }

  if ((P->Pos + 4 <= P->Length) &&
      (P->Text[P->Pos] == 'n') && (P->Text[P->Pos + 1] == 'u') &&
      (P->Text[P->Pos + 2] == 'l') && (P->Text[P->Pos + 3] == 'l'))
  {
    P->Pos += 4;
    Val     = AllocateZeroPool (sizeof (JSON_VALUE));
    if (Val == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    Val->Type = JSON_NULL;
    *OutVal   = Val;
    return EFI_SUCCESS;
  }

  return EFI_INVALID_PARAMETER;
}

EFI_STATUS
JsonParse (
  IN  CONST CHAR8  *Text,
  IN  UINTN        Length,
  OUT JSON_VALUE   **OutRoot
  )
{
  JSON_PARSER  Parser;
  JSON_VALUE   *Root;
  EFI_STATUS   Status;

  if ((Text == NULL) || (OutRoot == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *OutRoot      = NULL;
  Parser.Text   = Text;
  Parser.Length = Length;
  Parser.Pos    = 0;

  Root   = NULL;
  Status = ParseValue (&Parser, 0, &Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  SkipWs (&Parser);
  if (Parser.Pos != Parser.Length) {
    JsonFree (Root);
    return EFI_INVALID_PARAMETER;
  }

  *OutRoot = Root;
  return EFI_SUCCESS;
}

VOID
JsonFree (
  IN JSON_VALUE  *Value
  )
{
  UINTN  Idx;

  if (Value == NULL) {
    return;
  }

  switch (Value->Type) {
    case JSON_STRING:
      if (Value->U.StrVal != NULL) {
        FreePool (Value->U.StrVal);
      }

      break;

    case JSON_NUMBER:
      if (Value->U.NumVal.Raw != NULL) {
        FreePool (Value->U.NumVal.Raw);
      }

      break;

    case JSON_ARRAY:
      for (Idx = 0; Idx < Value->U.ArrayVal.Count; Idx++) {
        JsonFree (Value->U.ArrayVal.Items[Idx]);
      }

      if (Value->U.ArrayVal.Items != NULL) {
        FreePool (Value->U.ArrayVal.Items);
      }

      break;

    case JSON_OBJECT:
      for (Idx = 0; Idx < Value->U.ObjectVal.Count; Idx++) {
        if (Value->U.ObjectVal.Entries[Idx].Key != NULL) {
          FreePool (Value->U.ObjectVal.Entries[Idx].Key);
        }

        JsonFree (Value->U.ObjectVal.Entries[Idx].Value);
      }

      if (Value->U.ObjectVal.Entries != NULL) {
        FreePool (Value->U.ObjectVal.Entries);
      }

      break;

    default:
      break;
  }

  FreePool (Value);
}

CONST JSON_VALUE *
JsonGetObjectField (
  IN CONST JSON_VALUE  *Obj,
  IN CONST CHAR8       *Key
  )
{
  UINTN  Idx;

  if ((Obj == NULL) || (Key == NULL) || (Obj->Type != JSON_OBJECT)) {
    return NULL;
  }

  for (Idx = 0; Idx < Obj->U.ObjectVal.Count; Idx++) {
    if (AsciiStrCmp (Obj->U.ObjectVal.Entries[Idx].Key, Key) == 0) {
      return Obj->U.ObjectVal.Entries[Idx].Value;
    }
  }

  return NULL;
}

CONST CHAR8 *
JsonGetString (
  IN CONST JSON_VALUE  *Val
  )
{
  if ((Val == NULL) || (Val->Type != JSON_STRING)) {
    return NULL;
  }

  return Val->U.StrVal;
}

BOOLEAN
JsonGetInt (
  IN  CONST JSON_VALUE  *Val,
  OUT INT64             *OutInt
  )
{
  if ((Val == NULL) || (OutInt == NULL) || (Val->Type != JSON_NUMBER)) {
    return FALSE;
  }

  *OutInt = Val->U.NumVal.IntVal;
  return TRUE;
}

BOOLEAN
JsonGetBool (
  IN  CONST JSON_VALUE  *Val,
  OUT BOOLEAN           *OutBool
  )
{
  if ((Val == NULL) || (OutBool == NULL) || (Val->Type != JSON_BOOL)) {
    return FALSE;
  }

  *OutBool = Val->U.BoolVal;
  return TRUE;
}

UINTN
JsonArrayLen (
  IN CONST JSON_VALUE  *Arr
  )
{
  if ((Arr == NULL) || (Arr->Type != JSON_ARRAY)) {
    return 0;
  }

  return Arr->U.ArrayVal.Count;
}

CONST JSON_VALUE *
JsonArrayGet (
  IN CONST JSON_VALUE  *Arr,
  IN UINTN             Index
  )
{
  if ((Arr == NULL) || (Arr->Type != JSON_ARRAY) || (Index >= Arr->U.ArrayVal.Count)) {
    return NULL;
  }

  return Arr->U.ArrayVal.Items[Index];
}

EFI_STATUS
JsonEscapeAppend (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CONST CHAR8   *Str
  )
{
  EFI_STATUS   Status;
  CONST UINT8  *P;
  CHAR8        Esc[7];
  CONST CHAR8  Hex[] = "0123456789abcdef";

  if (Buf == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = AgentStrBufAppendChar (Buf, '"');
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Str != NULL) {
    P = (CONST UINT8 *)Str;
    while (*P != '\0') {
      UINT8  B = *P;

      if (B < 0x80U) {
        switch (B) {
          case '"':
            Status = AgentStrBufAppend (Buf, "\\\"");
            break;
          case '\\':
            Status = AgentStrBufAppend (Buf, "\\\\");
            break;
          case '\b':
            Status = AgentStrBufAppend (Buf, "\\b");
            break;
          case '\f':
            Status = AgentStrBufAppend (Buf, "\\f");
            break;
          case '\n':
            Status = AgentStrBufAppend (Buf, "\\n");
            break;
          case '\r':
            Status = AgentStrBufAppend (Buf, "\\r");
            break;
          case '\t':
            Status = AgentStrBufAppend (Buf, "\\t");
            break;
          default:
            if (B < 0x20U) {
              Esc[0] = '\\';
              Esc[1] = 'u';
              Esc[2] = '0';
              Esc[3] = '0';
              Esc[4] = Hex[(B >> 4) & 0xF];
              Esc[5] = Hex[B & 0xF];
              Esc[6] = '\0';
              Status = AgentStrBufAppend (Buf, Esc);
            } else {
              Status = AgentStrBufAppendChar (Buf, (CHAR8)B);
            }

            break;
        }

        P++;
      } else if ((B >= 0xC2U) && (B <= 0xDFU) &&
                 ((P[1] & 0xC0U) == 0x80U))
      {
        Status = AgentStrBufAppendLen (Buf, (CONST CHAR8 *)P, 2);
        P     += 2;
      } else if ((B >= 0xE0U) && (B <= 0xEFU) &&
                 ((P[1] & 0xC0U) == 0x80U) &&
                 ((P[2] & 0xC0U) == 0x80U) &&
                 !((B == 0xE0U) && (P[1] < 0xA0U)) &&
                 !((B == 0xEDU) && (P[1] >= 0xA0U)))
      {
        Status = AgentStrBufAppendLen (Buf, (CONST CHAR8 *)P, 3);
        P     += 3;
      } else if ((B >= 0xF0U) && (B <= 0xF4U) &&
                 ((P[1] & 0xC0U) == 0x80U) &&
                 ((P[2] & 0xC0U) == 0x80U) &&
                 ((P[3] & 0xC0U) == 0x80U) &&
                 !((B == 0xF0U) && (P[1] < 0x90U)) &&
                 !((B == 0xF4U) && (P[1] > 0x8FU)))
      {
        Status = AgentStrBufAppendLen (Buf, (CONST CHAR8 *)P, 4);
        P     += 4;
      } else {
        Status = AgentStrBufAppendChar (Buf, '?');
        P++;
      }

      if (EFI_ERROR (Status)) {
        return Status;
      }
    }
  }

  return AgentStrBufAppendChar (Buf, '"');
}

EFI_STATUS
JsonSerialize (
  IN     CONST JSON_VALUE  *Val,
  IN OUT AGENT_STRBUF      *Buf
  )
{
  EFI_STATUS  Status;
  UINTN       Idx;

  if ((Val == NULL) || (Buf == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  switch (Val->Type) {
    case JSON_NULL:
      return AgentStrBufAppend (Buf, "null");

    case JSON_BOOL:
      return AgentStrBufAppend (Buf, Val->U.BoolVal ? "true" : "false");

    case JSON_NUMBER:
      return AgentStrBufAppend (Buf, (Val->U.NumVal.Raw != NULL) ? Val->U.NumVal.Raw : "0");

    case JSON_STRING:
      return JsonEscapeAppend (Buf, Val->U.StrVal);

    case JSON_ARRAY:
      Status = AgentStrBufAppendChar (Buf, '[');
      if (EFI_ERROR (Status)) {
        return Status;
      }

      for (Idx = 0; Idx < Val->U.ArrayVal.Count; Idx++) {
        if (Idx > 0) {
          Status = AgentStrBufAppendChar (Buf, ',');
          if (EFI_ERROR (Status)) {
            return Status;
          }
        }

        Status = JsonSerialize (Val->U.ArrayVal.Items[Idx], Buf);
        if (EFI_ERROR (Status)) {
          return Status;
        }
      }

      return AgentStrBufAppendChar (Buf, ']');

    case JSON_OBJECT:
      Status = AgentStrBufAppendChar (Buf, '{');
      if (EFI_ERROR (Status)) {
        return Status;
      }

      for (Idx = 0; Idx < Val->U.ObjectVal.Count; Idx++) {
        if (Idx > 0) {
          Status = AgentStrBufAppendChar (Buf, ',');
          if (EFI_ERROR (Status)) {
            return Status;
          }
        }

        Status = JsonEscapeAppend (Buf, Val->U.ObjectVal.Entries[Idx].Key);
        if (EFI_ERROR (Status)) {
          return Status;
        }

        Status = AgentStrBufAppendChar (Buf, ':');
        if (EFI_ERROR (Status)) {
          return Status;
        }

        Status = JsonSerialize (Val->U.ObjectVal.Entries[Idx].Value, Buf);
        if (EFI_ERROR (Status)) {
          return Status;
        }
      }

      return AgentStrBufAppendChar (Buf, '}');

    default:
      return EFI_INVALID_PARAMETER;
  }
}
