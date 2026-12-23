#pragma once

#include <Base.h>
#include <Library/BaseLib.h>

typedef BASE_LIBRARY_JUMP_BUFFER  jmp_buf;

/* Must invoke SetJump directly as a macro so the caller stack frame is preserved. */
#define setjmp(buf)     ((int)SetJump (&(buf)))
#define longjmp(buf, v) LongJump (&(buf), (UINTN)((v) ? (v) : 1))
