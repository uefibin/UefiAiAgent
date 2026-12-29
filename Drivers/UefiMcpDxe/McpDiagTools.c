/** @file
  Setup/Shell diagnostic tools (console_capture, key_inject, screen_capture)
  and ConOut / ConIn / ConInEx hooks for UefiMcpDxe.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "McpInternal.h"
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleTextOut.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>

// --- Console output ring buffer (ConOut->OutputString hook) ---
STATIC UINT8                          *mConRing       = NULL;
STATIC UINTN                          mConWritePos    = 0;
STATIC UINTN                          mConCount       = 0;
STATIC UINT64                         mConTotalBytes  = 0;
STATIC BOOLEAN                        mInConOutHook   = FALSE;
STATIC EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *mHookedConOut = NULL;
STATIC EFI_TEXT_STRING                mOrigOutputString = NULL;

// --- Keyboard injection ring buffer (ConIn & ConInEx hooks) ---
STATIC EFI_KEY_DATA                   mKeyQueue[MCP_KEY_QUEUE_MAX];
STATIC UINTN                          mKeyHead        = 0;
STATIC UINTN                          mKeyTail        = 0;
STATIC UINTN                          mKeyCount       = 0;
STATIC EFI_SIMPLE_TEXT_INPUT_PROTOCOL *mHookedConIn   = NULL;
STATIC EFI_INPUT_READ_KEY             mOrigReadKey    = NULL;
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *mHookedConInEx = NULL;
STATIC EFI_INPUT_READ_KEY_EX          mOrigReadKeyEx  = NULL;

STATIC
VOID
ConsoleRingPushByte (
  IN UINT8  Byte
  )
{
  if (mConRing == NULL) {
    return;
  }

  mConRing[mConWritePos] = Byte;
  mConWritePos           = (mConWritePos + 1U) % MCP_CONSOLE_RING_BYTES;
  if (mConCount < MCP_CONSOLE_RING_BYTES) {
    mConCount++;
  }

  mConTotalBytes++;
}

STATIC
VOID
ConsoleRingPushChar16 (
  IN CHAR16  Ch
  )
{
  if (Ch < 0x80U) {
    ConsoleRingPushByte ((UINT8)Ch);
  } else if (Ch < 0x800U) {
    ConsoleRingPushByte ((UINT8)(0xC0U | (Ch >> 6)));
    ConsoleRingPushByte ((UINT8)(0x80U | (Ch & 0x3FU)));
  } else {
    ConsoleRingPushByte ((UINT8)(0xE0U | (Ch >> 12)));
    ConsoleRingPushByte ((UINT8)(0x80U | ((Ch >> 6) & 0x3FU)));
    ConsoleRingPushByte ((UINT8)(0x80U | (Ch & 0x3FU)));
  }
}

STATIC
EFI_STATUS
EFIAPI
HookedOutputString (
  IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *This,
  IN CHAR16                           *String
  )
{
  EFI_STATUS  Status;

  if ((String != NULL) && !mInConOutHook && (mConRing != NULL)) {
    CONST CHAR16  *P = String;
    mInConOutHook    = TRUE;
    while (*P != L'\0') {
      ConsoleRingPushChar16 (*P++);
    }

    mInConOutHook = FALSE;
  }

  Status = (mOrigOutputString != NULL) ? mOrigOutputString (This, String) : EFI_UNSUPPORTED;
  return Status;
}

STATIC
BOOLEAN
EnqueueKey (
  IN UINT16  ScanCode,
  IN CHAR16  UnicodeChar,
  IN UINT32  ShiftState
  )
{
  EFI_TPL  OldTpl;

  if (mKeyCount >= MCP_KEY_QUEUE_MAX) {
    return FALSE;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (mKeyCount >= MCP_KEY_QUEUE_MAX) {
    gBS->RestoreTPL (OldTpl);
    return FALSE;
  }

  ZeroMem (&mKeyQueue[mKeyTail], sizeof (EFI_KEY_DATA));
  mKeyQueue[mKeyTail].Key.ScanCode         = ScanCode;
  mKeyQueue[mKeyTail].Key.UnicodeChar      = UnicodeChar;
  mKeyQueue[mKeyTail].KeyState.KeyShiftState = ShiftState;
  mKeyTail = (mKeyTail + 1U) % MCP_KEY_QUEUE_MAX;
  mKeyCount++;
  gBS->RestoreTPL (OldTpl);
  return TRUE;
}

STATIC
BOOLEAN
DequeueKey (
  OUT EFI_KEY_DATA  *OutData
  )
{
  EFI_TPL  OldTpl;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (mKeyCount == 0) {
    gBS->RestoreTPL (OldTpl);
    return FALSE;
  }

  if (OutData != NULL) {
    CopyMem (OutData, &mKeyQueue[mKeyHead], sizeof (EFI_KEY_DATA));
  }

  mKeyHead = (mKeyHead + 1U) % MCP_KEY_QUEUE_MAX;
  mKeyCount--;
  gBS->RestoreTPL (OldTpl);
  return TRUE;
}

BOOLEAN
McpHasInjectedKeys (
  VOID
  )
{
  return (mKeyCount > 0);
}

EFI_EVENT
McpGetConInExWaitEvent (
  VOID
  )
{
  return (mHookedConInEx != NULL) ? mHookedConInEx->WaitForKeyEx : NULL;
}

STATIC
EFI_STATUS
EFIAPI
HookedReadKeyStroke (
  IN  EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  OUT EFI_INPUT_KEY                   *Key
  )
{
  EFI_KEY_DATA  Data;

  if ((Key != NULL) && DequeueKey (&Data)) {
    CopyMem (Key, &Data.Key, sizeof (EFI_INPUT_KEY));
    return EFI_SUCCESS;
  }

  return (mOrigReadKey != NULL) ? mOrigReadKey (This, Key) : EFI_NOT_READY;
}

STATIC
EFI_STATUS
EFIAPI
HookedReadKeyStrokeEx (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  OUT EFI_KEY_DATA                       *KeyData
  )
{
  if ((KeyData != NULL) && DequeueKey (KeyData)) {
    return EFI_SUCCESS;
  }

  return (mOrigReadKeyEx != NULL) ? mOrigReadKeyEx (This, KeyData) : EFI_NOT_READY;
}

VOID
McpHooksInstall (
  VOID
  )
{
  if (mConRing == NULL) {
    mConRing = AllocateZeroPool (MCP_CONSOLE_RING_BYTES);
  }

  if ((gST->ConOut != NULL) && (gST->ConOut->OutputString != NULL) && (mOrigOutputString == NULL)) {
    mHookedConOut               = gST->ConOut;
    mOrigOutputString           = gST->ConOut->OutputString;
    gST->ConOut->OutputString   = HookedOutputString;
  }

  if ((gST->ConIn != NULL) && (gST->ConIn->ReadKeyStroke != NULL) && (mOrigReadKey == NULL)) {
    mHookedConIn                = gST->ConIn;
    mOrigReadKey                = gST->ConIn->ReadKeyStroke;
    gST->ConIn->ReadKeyStroke   = HookedReadKeyStroke;
  }

  if (mOrigReadKeyEx == NULL) {
    EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *ConInEx = NULL;
    if ((gST->ConsoleInHandle != NULL) &&
        !EFI_ERROR (gBS->HandleProtocol (gST->ConsoleInHandle, &gEfiSimpleTextInputExProtocolGuid, (VOID **)&ConInEx)) &&
        (ConInEx != NULL) &&
        (ConInEx->ReadKeyStrokeEx != NULL))
    {
      mHookedConInEx           = ConInEx;
      mOrigReadKeyEx           = ConInEx->ReadKeyStrokeEx;
      ConInEx->ReadKeyStrokeEx = HookedReadKeyStrokeEx;
    } else if (!EFI_ERROR (gBS->LocateProtocol (&gEfiSimpleTextInputExProtocolGuid, NULL, (VOID **)&ConInEx)) &&
               (ConInEx != NULL) &&
               (ConInEx->ReadKeyStrokeEx != NULL))
    {
      mHookedConInEx           = ConInEx;
      mOrigReadKeyEx           = ConInEx->ReadKeyStrokeEx;
      ConInEx->ReadKeyStrokeEx = HookedReadKeyStrokeEx;
    }
  }
}

VOID
McpHooksUninstall (
  VOID
  )
{
  if ((mHookedConOut != NULL) && (mOrigOutputString != NULL)) {
    mHookedConOut->OutputString = mOrigOutputString;
  }

  if ((mHookedConIn != NULL) && (mOrigReadKey != NULL)) {
    mHookedConIn->ReadKeyStroke = mOrigReadKey;
  }

  if ((mHookedConInEx != NULL) && (mOrigReadKeyEx != NULL)) {
    mHookedConInEx->ReadKeyStrokeEx = mOrigReadKeyEx;
  }

  mHookedConOut     = NULL;
  mOrigOutputString = NULL;
  mHookedConIn      = NULL;
  mOrigReadKey      = NULL;
  mHookedConInEx    = NULL;
  mOrigReadKeyEx    = NULL;

  if (mConRing != NULL) {
    FreePool (mConRing);
    mConRing = NULL;
  }

  mConWritePos = 0;
  mConCount    = 0;
  mKeyHead     = 0;
  mKeyTail     = 0;
  mKeyCount    = 0;
}

// --- Tool: console_capture ---
STATIC
EFI_STATUS
EFIAPI
ToolExecConsoleCapture (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  BOOLEAN  ClearAfter = FALSE;
  INT64    TailArg    = 8192;
  UINTN    Want;
  UINTN    Start;
  CHAR8    *Tmp;
  UINTN    I;

  JsonGetBool (JsonGetObjectField (Args, "clear"), &ClearAfter);
  if (JsonGetInt (JsonGetObjectField (Args, "tail_bytes"), &TailArg)) {
    if (TailArg < 64) {
      TailArg = 64;
    } else if (TailArg > (INT64)MCP_CONSOLE_RING_BYTES) {
      TailArg = (INT64)MCP_CONSOLE_RING_BYTES;
    }
  }

  Want = (mConCount < (UINTN)TailArg) ? mConCount : (UINTN)TailArg;
  Tmp  = (Want > 0) ? AllocateZeroPool (Want + 1U) : NULL;
  if ((Want > 0) && (Tmp != NULL) && (mConRing != NULL)) {
    Start = (mConWritePos + MCP_CONSOLE_RING_BYTES - Want) % MCP_CONSOLE_RING_BYTES;
    for (I = 0; I < Want; I++) {
      UINT8  B = mConRing[(Start + I) % MCP_CONSOLE_RING_BYTES];
      Tmp[I]   = (B == 0) ? ' ' : (CHAR8)B;
    }

    Tmp[Want] = '\0';
  }

  AgentStrBufAppendFmt (
    ResultJson,
    "{\"captured_bytes\":%u,\"total_written\":%lu,\"text\":",
    (UINT32)Want,
    mConTotalBytes
    );
  JsonEscapeAppend (ResultJson, (Tmp != NULL) ? Tmp : "");
  AgentStrBufAppendChar (ResultJson, '}');

  if (Tmp != NULL) {
    FreePool (Tmp);
  }

  if (ClearAfter) {
    mConWritePos = 0;
    mConCount    = 0;
  }

  return EFI_SUCCESS;
}

// --- Tool: key_inject ---
STATIC
BOOLEAN
ParseNamedKey (
  IN  CONST CHAR8  *Name,
  OUT UINT16       *OutScan,
  OUT CHAR16       *OutChar
  )
{
  if ((Name == NULL) || (*Name == '\0')) {
    return FALSE;
  }

  *OutScan = SCAN_NULL;
  *OutChar = L'\0';

  if (AgentAsciiStriCmp (Name, "UP") == 0) { *OutScan = SCAN_UP; return TRUE; }
  if (AgentAsciiStriCmp (Name, "DOWN") == 0) { *OutScan = SCAN_DOWN; return TRUE; }
  if (AgentAsciiStriCmp (Name, "LEFT") == 0) { *OutScan = SCAN_LEFT; return TRUE; }
  if (AgentAsciiStriCmp (Name, "RIGHT") == 0) { *OutScan = SCAN_RIGHT; return TRUE; }
  if (AgentAsciiStriCmp (Name, "HOME") == 0) { *OutScan = SCAN_HOME; return TRUE; }
  if (AgentAsciiStriCmp (Name, "END") == 0) { *OutScan = SCAN_END; return TRUE; }
  if (AgentAsciiStriCmp (Name, "PGUP") == 0 || AgentAsciiStriCmp (Name, "PAGE_UP") == 0) { *OutScan = SCAN_PAGE_UP; return TRUE; }
  if (AgentAsciiStriCmp (Name, "PGDN") == 0 || AgentAsciiStriCmp (Name, "PAGE_DOWN") == 0) { *OutScan = SCAN_PAGE_DOWN; return TRUE; }
  if (AgentAsciiStriCmp (Name, "DELETE") == 0 || AgentAsciiStriCmp (Name, "DEL") == 0) { *OutScan = SCAN_DELETE; return TRUE; }
  if (AgentAsciiStriCmp (Name, "INSERT") == 0 || AgentAsciiStriCmp (Name, "INS") == 0) { *OutScan = SCAN_INSERT; return TRUE; }
  if (AgentAsciiStriCmp (Name, "ESC") == 0 || AgentAsciiStriCmp (Name, "ESCAPE") == 0) { *OutScan = SCAN_ESC; return TRUE; }
  if (AgentAsciiStriCmp (Name, "ENTER") == 0 || AgentAsciiStriCmp (Name, "RETURN") == 0) { *OutChar = CHAR_CARRIAGE_RETURN; return TRUE; }
  if (AgentAsciiStriCmp (Name, "TAB") == 0) { *OutChar = CHAR_TAB; return TRUE; }
  if (AgentAsciiStriCmp (Name, "BACKSPACE") == 0 || AgentAsciiStriCmp (Name, "BS") == 0) { *OutChar = CHAR_BACKSPACE; return TRUE; }
  if (AgentAsciiStriCmp (Name, "SPACE") == 0) { *OutChar = L' '; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F1") == 0) { *OutScan = SCAN_F1; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F2") == 0) { *OutScan = SCAN_F2; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F3") == 0) { *OutScan = SCAN_F3; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F4") == 0) { *OutScan = SCAN_F4; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F5") == 0) { *OutScan = SCAN_F5; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F6") == 0) { *OutScan = SCAN_F6; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F7") == 0) { *OutScan = SCAN_F7; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F8") == 0) { *OutScan = SCAN_F8; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F9") == 0) { *OutScan = SCAN_F9; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F10") == 0) { *OutScan = SCAN_F10; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F11") == 0) { *OutScan = SCAN_F11; return TRUE; }
  if (AgentAsciiStriCmp (Name, "F12") == 0) { *OutScan = SCAN_F12; return TRUE; }

  if (AsciiStrLen (Name) == 1) {
    *OutChar = (CHAR16)(UINT8)Name[0];
    return TRUE;
  }

  return FALSE;
}

STATIC
EFI_STATUS
EFIAPI
ToolExecKeyInject (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  CONST CHAR8       *Text   = JsonGetString (JsonGetObjectField (Args, "text"));
  CONST JSON_VALUE  *Keys   = JsonGetObjectField (Args, "keys");
  UINTN             Queued  = 0;

  if (Text != NULL) {
    CONST CHAR8  *P = Text;
    while (*P != '\0') {
      CHAR8  Ch = *P++;
      if (Ch == '\n') {
        Ch = '\r';
      }

      if (EnqueueKey (SCAN_NULL, (CHAR16)(UINT8)Ch, EFI_SHIFT_STATE_VALID)) {
        Queued++;
      } else {
        break;
      }
    }
  }

  if (Keys != NULL) {
    UINTN  Count = JsonArrayLen (Keys);
    UINTN  I;
    for (I = 0; I < Count; I++) {
      CONST CHAR8  *KName = JsonGetString (JsonArrayGet (Keys, I));
      UINT16       Scan   = SCAN_NULL;
      CHAR16       Ch     = L'\0';
      if (ParseNamedKey (KName, &Scan, &Ch)) {
        if (EnqueueKey (Scan, Ch, EFI_SHIFT_STATE_VALID)) {
          Queued++;
        } else {
          break;
        }
      }
    }
  }

  return AgentStrBufAppendFmt (
           ResultJson,
           "{\"status\":\"ok\",\"queued\":%u,\"pending\":%u}",
           (UINT32)Queued,
           (UINT32)mKeyCount
           );
}

// --- Tool: screen_capture (RGB565 + PackBits RLE + Base64) ---
STATIC CONST CHAR8  mB64Table[] =
  "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

STATIC
VOID
Base64Append (
  IN OUT AGENT_STRBUF  *Buf,
  IN     CONST UINT8   *Src,
  IN     UINTN         Len
  )
{
  UINTN  I = 0;
  CHAR8  Quad[4];

  while (I < Len) {
    UINT32  A = Src[I++];
    UINT32  B = (I < Len) ? Src[I++] : 0;
    UINT32  C = (I < Len) ? Src[I++] : 0;
    UINTN   Rem = (Len + 2U - I) % 3U; // unused
    UINT32  Triple = (A << 16) | (B << 8) | C;

    (VOID)Rem;
    Quad[0] = mB64Table[(Triple >> 18) & 0x3FU];
    Quad[1] = mB64Table[(Triple >> 12) & 0x3FU];
    Quad[2] = mB64Table[(Triple >> 6) & 0x3FU];
    Quad[3] = mB64Table[Triple & 0x3FU];
    AgentStrBufAppendLen (Buf, Quad, 4);
  }

  // Fix trailing padding based on original Len % 3
  if ((Len % 3U) == 1U) {
    Buf->Data[Buf->Length - 2] = '=';
    Buf->Data[Buf->Length - 1] = '=';
  } else if ((Len % 3U) == 2U) {
    Buf->Data[Buf->Length - 1] = '=';
  }
}

STATIC
UINT16
PixelToRgb565 (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Px
  )
{
  return (UINT16)((((UINT16)Px.Red & 0xF8U) << 8) |
                  (((UINT16)Px.Green & 0xFCU) << 3) |
                  (((UINT16)Px.Blue & 0xF8U) >> 3));
}

STATIC
UINTN
PackBitsRle16 (
  IN  CONST UINT16  *Pixels,
  IN  UINTN         Count,
  OUT UINT8         *OutBuf,
  IN  UINTN         OutCap
  )
{
  UINTN  I   = 0;
  UINTN  Pos = 0;

  while (I < Count) {
    // Check for run of identical 16-bit pixels (>= 2)
    UINTN  Run = 1;
    while ((I + Run < Count) && (Run < 128U) && (Pixels[I + Run] == Pixels[I])) {
      Run++;
    }

    if (Run >= 2U) {
      if (Pos + 3U > OutCap) {
        break;
      }

      OutBuf[Pos++] = (UINT8)(0x80U | (Run - 1U));
      OutBuf[Pos++] = (UINT8)(Pixels[I] & 0xFFU);
      OutBuf[Pos++] = (UINT8)((Pixels[I] >> 8) & 0xFFU);
      I += Run;
    } else {
      // Literal run until a repeated pair or 128 pixels
      UINTN  Lit = 1;
      UINTN  K;
      while ((I + Lit < Count) && (Lit < 128U)) {
        if ((I + Lit + 1U < Count) && (Pixels[I + Lit] == Pixels[I + Lit + 1U])) {
          break;
        }

        Lit++;
      }

      if (Pos + 1U + (Lit * 2U) > OutCap) {
        break;
      }

      OutBuf[Pos++] = (UINT8)(Lit - 1U);
      for (K = 0; K < Lit; K++) {
        UINT16  V = Pixels[I + K];
        OutBuf[Pos++] = (UINT8)(V & 0xFFU);
        OutBuf[Pos++] = (UINT8)((V >> 8) & 0xFFU);
      }

      I += Lit;
    }
  }

  return Pos;
}

STATIC
EFI_STATUS
EFIAPI
ToolExecScreenCapture (
  IN  CONST JSON_VALUE  *Args,
  OUT AGENT_STRBUF      *ResultJson
  )
{
  EFI_STATUS                    Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop = NULL;
  INT64                         MaxWidthArg = 640;
  UINT32                        PhysW;
  UINT32                        PhysH;
  UINT32                        OutW;
  UINT32                        OutH;
  UINTN                         TotalOut;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Scanline = NULL;
  UINT16                        *Rgb565   = NULL;
  UINT8                         *RleBuf   = NULL;
  UINTN                         RleCap;
  UINTN                         RleLen;
  UINT32                        Y;
  UINT32                        X;
  BOOLEAN                       UsedFb = FALSE;

  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
  if (EFI_ERROR (Status) || (Gop == NULL) || (Gop->Mode == NULL) || (Gop->Mode->Info == NULL)) {
    return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"GOP protocol unavailable: %r\"}", Status);
  }

  PhysW = Gop->Mode->Info->HorizontalResolution;
  PhysH = Gop->Mode->Info->VerticalResolution;
  if ((PhysW == 0) || (PhysH == 0)) {
    return AgentStrBufAppend (ResultJson, "{\"error\":\"GOP resolution is zero\"}");
  }

  if (JsonGetInt (JsonGetObjectField (Args, "max_width"), &MaxWidthArg)) {
    if (MaxWidthArg < 160) {
      MaxWidthArg = 160;
    } else if (MaxWidthArg > 1280) {
      MaxWidthArg = 1280;
    }
  }

  if (PhysW > (UINT32)MaxWidthArg) {
    OutW = (UINT32)MaxWidthArg;
    OutH = (UINT32)(((UINT64)PhysH * (UINT64)OutW) / (UINT64)PhysW);
    if (OutH == 0) {
      OutH = 1;
    }
  } else {
    OutW = PhysW;
    OutH = PhysH;
  }

  TotalOut = (UINTN)OutW * (UINTN)OutH;
  Scanline = AllocatePool ((UINTN)PhysW * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  Rgb565   = AllocatePool (TotalOut * sizeof (UINT16));
  RleCap   = TotalOut * 2U + (TotalOut / 64U) + 128U;
  RleBuf   = AllocatePool (RleCap);
  if ((Scanline == NULL) || (Rgb565 == NULL) || (RleBuf == NULL)) {
    if (Scanline != NULL) FreePool (Scanline);
    if (Rgb565 != NULL) FreePool (Rgb565);
    if (RleBuf != NULL) FreePool (RleBuf);
    return EFI_OUT_OF_RESOURCES;
  }

  for (Y = 0; Y < OutH; Y++) {
    UINT32  SrcY = (UINT32)(((UINT64)Y * (UINT64)PhysH) / (UINT64)OutH);
    Status = Gop->Blt (
                    Gop,
                    Scanline,
                    EfiBltVideoToBltBuffer,
                    0,
                    SrcY,
                    0,
                    0,
                    PhysW,
                    1,
                    0
                    );
    if (EFI_ERROR (Status)) {
      if ((Gop->Mode->FrameBufferBase != 0) &&
          (Gop->Mode->Info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor ||
           Gop->Mode->Info->PixelFormat == PixelRedGreenBlueReserved8BitPerColor))
      {
        UINT32  Stride = Gop->Mode->Info->PixelsPerScanLine;
        UINT32  *Fb    = (UINT32 *)(UINTN)Gop->Mode->FrameBufferBase + (UINTN)SrcY * Stride;
        UsedFb = TRUE;
        for (X = 0; X < PhysW; X++) {
          UINT32  P = Fb[X];
          if (Gop->Mode->Info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor) {
            Scanline[X].Blue  = (UINT8)(P & 0xFFU);
            Scanline[X].Green = (UINT8)((P >> 8) & 0xFFU);
            Scanline[X].Red   = (UINT8)((P >> 16) & 0xFFU);
          } else {
            Scanline[X].Red   = (UINT8)(P & 0xFFU);
            Scanline[X].Green = (UINT8)((P >> 8) & 0xFFU);
            Scanline[X].Blue  = (UINT8)((P >> 16) & 0xFFU);
          }
        }
      } else {
        FreePool (Scanline);
        FreePool (Rgb565);
        FreePool (RleBuf);
        return AgentStrBufAppendFmt (ResultJson, "{\"error\":\"GOP Blt read failed: %r\"}", Status);
      }
    }

    for (X = 0; X < OutW; X++) {
      UINT32  SrcX = (UINT32)(((UINT64)X * (UINT64)PhysW) / (UINT64)OutW);
      Rgb565[(UINTN)Y * OutW + X] = PixelToRgb565 (Scanline[SrcX]);
    }
  }

  RleLen = PackBitsRle16 (Rgb565, TotalOut, RleBuf, RleCap);
  FreePool (Scanline);
  FreePool (Rgb565);

  AgentStrBufAppendFmt (
    ResultJson,
    "{\"format\":\"rle_rgb565_b64\",\"width\":%u,\"height\":%u,\"phys_width\":%u,\"phys_height\":%u,\"rle_bytes\":%u,\"used_fb\":%a,\"data\":\"",
    OutW,
    OutH,
    PhysW,
    PhysH,
    (UINT32)RleLen,
    UsedFb ? "true" : "false"
    );
  Base64Append (ResultJson, RleBuf, RleLen);
  AgentStrBufAppend (ResultJson, "\"}");
  FreePool (RleBuf);
  return EFI_SUCCESS;
}

STATIC CONST AGENT_TOOL_DEF  mDiagToolTable[] = {
  {
    "screen_capture",
    "Capture the live GOP screen (BIOS Setup / UEFI Shell) downscaled to RGB565 PackBits-RLE base64.",
    "{\"type\":\"object\",\"properties\":{\"max_width\":{\"type\":\"integer\",\"description\":\"Max width 160..1280 (default 640)\"}},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecScreenCapture
  },
  {
    "key_inject",
    "Inject text and/or named keys (UP/DOWN/LEFT/RIGHT/ENTER/ESC/TAB/BACKSPACE/F1..F12) into UEFI ConIn/ConInEx.",
    "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"ASCII text to type (\\n mapped to Enter)\"},\"keys\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"Special keys e.g. [\\\"DOWN\\\",\\\"ENTER\\\",\\\"ESC\\\"]\"}},\"required\":[]}",
    TOOL_MUTATING,
    ToolExecKeyInject
  },
  {
    "console_capture",
    "Read captured UTF-8 text output from UEFI ConOut->OutputString ring buffer.",
    "{\"type\":\"object\",\"properties\":{\"tail_bytes\":{\"type\":\"integer\",\"description\":\"Max trailing bytes (64..32768, default 8192)\"},\"clear\":{\"type\":\"boolean\",\"description\":\"Clear ring buffer after reading\"}},\"required\":[]}",
    TOOL_SAFE_READONLY,
    ToolExecConsoleCapture
  }
};

UINTN
McpDiagToolsCount (
  VOID
  )
{
  return ARRAY_SIZE (mDiagToolTable);
}

CONST AGENT_TOOL_DEF *
McpDiagToolsGet (
  IN UINTN  Index
  )
{
  if (Index >= ARRAY_SIZE (mDiagToolTable)) {
    return NULL;
  }

  return &mDiagToolTable[Index];
}

CONST AGENT_TOOL_DEF *
McpDiagToolsFind (
  IN CONST CHAR8  *Name
  )
{
  UINTN  I;

  if ((Name == NULL) || (*Name == '\0')) {
    return NULL;
  }

  for (I = 0; I < ARRAY_SIZE (mDiagToolTable); I++) {
    if (AgentAsciiStriCmp (mDiagToolTable[I].Name, Name) == 0) {
      return &mDiagToolTable[I];
    }
  }

  return NULL;
}
