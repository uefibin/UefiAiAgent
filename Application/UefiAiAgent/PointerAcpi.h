#ifndef LVZ_POINTER_ACPI_H
#define LVZ_POINTER_ACPI_H
#include <Uefi.h>
typedef struct {
    UINT16 address, descriptor;
    BOOLEAN valid;
    UINT32 pci;
} PAD_CONFIG;
void PointerAcpiDetect(PAD_CONFIG *pad);
#endif
