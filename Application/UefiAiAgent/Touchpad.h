#ifndef LVZ_TOUCHPAD_H
#define LVZ_TOUCHPAD_H
#include "PointerAcpi.h"
typedef struct {
    BOOLEAN right, suppress;
    INT32 wheel;
    INT32 dx, dy;
    BOOLEAN left;
} PAD_EVENT;
void PadStart(const PAD_CONFIG *config);
PAD_EVENT PadPoll(UINT32 now);
BOOLEAN PadActive(void);
BOOLEAN PadIsDirect(void);
BOOLEAN PadOwnsHandle(EFI_HANDLE Handle);
BOOLEAN PadBindingsChanged(void);
void PadStop(void);
#endif
