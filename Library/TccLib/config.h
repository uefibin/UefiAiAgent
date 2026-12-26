/* Embedded TinyCC configuration for UEFI X86_64 PE32+ target */
#ifndef _TCC_UEFI_CONFIG_H
#define _TCC_UEFI_CONFIG_H

#define TCC_VERSION              "0.9.28-uefi"
#define TCC_TARGET_X86_64        1
#define TCC_TARGET_PE            1
#define TCC_UEFI_TARGET          1

#define CONFIG_TCC_STATIC        1
#define CONFIG_TCC_SEMLOCK       0
#define CONFIG_TCC_BACKTRACE     0
#define CONFIG_TCC_BCHECK        0
#define CONFIG_TCC_PREDEFS       1

#define CONFIG_TCCDIR            "/uefi"
#define CONFIG_TCC_SYSINCLUDEPATHS "/uefi/include"
#define CONFIG_TCC_LIBPATHS      "/uefi/lib"
#define CONFIG_TCC_CRTPREFIX     "/uefi/lib"
#define CONFIG_SYSROOT           ""
#define ONE_SOURCE               1

#ifndef TCC_LIBTCC1
#define TCC_LIBTCC1              ""
#endif

#ifndef CONFIG_TCC_SWITCHES
#define CONFIG_TCC_SWITCHES      ""
#endif

#endif /* _TCC_UEFI_CONFIG_H */
