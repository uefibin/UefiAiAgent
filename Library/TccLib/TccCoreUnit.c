/** @file
  Unity compilation unit for embedded TinyCC (X86_64 PE32+/UEFI).
  Includes EDK II + Lua54Lib libc headers under native CLANGPDB macros first,
  then undefines Windows host macros before including src/libtcc.c.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Base.h>
#include <Library/BaseLib.h>

/* Pull in freestanding standard headers BEFORE undefining CLANGPDB host macros */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <limits.h>
#include <float.h>
#include <errno.h>
#include <ctype.h>
#include <math.h>
#include <setjmp.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>

/* Strip Windows host target macros so TinyCC uses our UEFI compat layer, not <windows.h> */
#undef _WIN32
#undef __WIN32
#undef __WIN32__
#undef _MSC_VER
#undef WIN32

/* Redirect FILE/IO/qsort/strtold/exit/abort to TccUefiShim.c */
#include "tcc_uefi_compat.h"

/* Build TinyCC core as a single X86_64 PE32+ unit */
#include "src/libtcc.c"

/**
  Query whether a symbol is defined (non-UNDEF) in the current TCCState symbol table.
**/
int
tcc_uefi_has_defined_sym (
  TCCState    *s,
  const char  *name
  )
{
  int     sym_index;
  ElfSym  *sym;

  if ((s == NULL) || (s->symtab == NULL) || (name == NULL)) {
    return 0;
  }

  sym_index = find_elf_sym (s->symtab, name);
  if (sym_index == 0) {
    return 0;
  }

  sym = &((ElfSym *)s->symtab->data)[sym_index];
  return (sym->st_shndx != SHN_UNDEF) ? 1 : 0;
}
