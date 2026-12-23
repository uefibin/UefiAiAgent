/** @file
  Zero-dependency UTF-8 JSON parser and serializer for UEFI and host tests.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#ifndef AGENT_HOST_UNIT_TEST
#include "AgentCommon.h"
#else
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef int64_t   INT64;
typedef size_t    UINTN;
typedef char      CHAR8;
typedef bool      BOOLEAN;
typedef int       EFI_STATUS;
typedef void      VOID;
#define CONST     const
#define IN
#define OUT
#define OPTIONAL
#define STATIC    static
#define TRUE   true
#define FALSE  false
#define EFI_SUCCESS            0
#define EFI_INVALID_PARAMETER  (-1)
#define EFI_OUT_OF_RESOURCES   (-2)
#define EFI_NOT_FOUND          (-3)
#define EFI_ERROR(x)           ((x) != 0)
typedef struct {
  CHAR8  *Data;
  UINTN  Length;
  UINTN  Capacity;
} AGENT_STRBUF;
EFI_STATUS AgentStrBufInit (AGENT_STRBUF *Buf, UINTN InitialCapacity);
VOID AgentStrBufFree (AGENT_STRBUF *Buf);
EFI_STATUS AgentStrBufAppendLen (AGENT_STRBUF *Buf, const CHAR8 *Str, UINTN Len);
EFI_STATUS AgentStrBufAppend (AGENT_STRBUF *Buf, const CHAR8 *Str);
EFI_STATUS AgentStrBufAppendChar (AGENT_STRBUF *Buf, CHAR8 Ch);
#endif

typedef enum {
  JSON_NULL = 0,
  JSON_BOOL,
  JSON_NUMBER,
  JSON_STRING,
  JSON_ARRAY,
  JSON_OBJECT
} JSON_TYPE;

typedef struct _JSON_VALUE JSON_VALUE;

typedef struct {
  CHAR8       *Key;
  JSON_VALUE  *Value;
} JSON_KV;

struct _JSON_VALUE {
  JSON_TYPE    Type;
  union {
    BOOLEAN    BoolVal;
    struct {
      INT64    IntVal;
      CHAR8    *Raw;
    } NumVal;
    CHAR8      *StrVal;
    struct {
      JSON_VALUE  **Items;
      UINTN       Count;
      UINTN       Capacity;
    } ArrayVal;
    struct {
      JSON_KV  *Entries;
      UINTN    Count;
      UINTN    Capacity;
    } ObjectVal;
  } U;
};

EFI_STATUS
JsonParse (
  IN  CONST CHAR8  *Text,
  IN  UINTN        Length,
  OUT JSON_VALUE   **OutRoot
  );

VOID
JsonFree (
  IN JSON_VALUE  *Value
  );

CONST JSON_VALUE *
JsonGetObjectField (
  IN CONST JSON_VALUE  *Obj,
  IN CONST CHAR8       *Key
  );

CONST CHAR8 *
JsonGetString (
  IN CONST JSON_VALUE  *Val
  );

BOOLEAN
JsonGetInt (
  IN  CONST JSON_VALUE  *Val,
  OUT INT64             *OutInt
  );

BOOLEAN
JsonGetBool (
  IN  CONST JSON_VALUE  *Val,
  OUT BOOLEAN           *OutBool
  );

UINTN
JsonArrayLen (
  IN CONST JSON_VALUE  *Arr
  );

CONST JSON_VALUE *
JsonArrayGet (
  IN CONST JSON_VALUE  *Arr,
  IN UINTN             Index
  );

EFI_STATUS
JsonEscapeAppend (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CONST CHAR8   *Str
  );

EFI_STATUS
JsonSerialize (
  IN     CONST JSON_VALUE  *Val,
  IN OUT AGENT_STRBUF      *Buf
  );
