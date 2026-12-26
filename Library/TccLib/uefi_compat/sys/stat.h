#pragma once

int tcc_uefi_chmod (const char *path, int mode);
#define chmod tcc_uefi_chmod
