/** @file
  Pure-integer anti-aliased 2D drawing primitives, UI font loader, and UartStudio Light/Dark themes.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#pragma once

#include "AgentCommon.h"
#include <Protocol/GraphicsOutput.h>

#define UI_FONT_MAGIC  0x31464155U  // "UAF1"
#define UI_FONT_FACES  3

typedef enum {
  UI_FONT_REGULAR = 0,
  UI_FONT_BOLD    = 1,
  UI_FONT_MONO    = 2
} UI_FONT_FACE_ID;

#pragma pack(1)
typedef struct {
  UINT32  Magic;
  UINT16  Version;
  UINT16  FaceCount;
  UINT32  GlyphCount;
  UINT32  BitmapDataOff;
} UI_FONT_HEADER;

typedef struct {
  UINT16  LineHeight;
  UINT16  Ascent;
  UINT32  FirstGlyphIdx;
  UINT32  GlyphCount;
} UI_FONT_FACE;

typedef struct {
  UINT32  Codepoint;
  INT16   OffsetX;
  INT16   OffsetY;
  UINT16  Width;
  UINT16  Height;
  UINT16  AdvanceX;
  UINT16  Reserved;
  UINT32  BitmapOffset;
} UI_FONT_GLYPH;
#pragma pack()

typedef struct {
  BOOLEAN              Loaded;
  UINT8                *RawData;
  UINTN                RawSize;
  CONST UI_FONT_FACE   *Faces;
  UINT16               FaceCount;
  CONST UI_FONT_GLYPH  *Glyphs;
  UINT32               GlyphCount;
  CONST UINT8          *BitmapData;
  UINTN                BitmapSize;
} UI_FONT_PACK;

typedef struct {
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Pixels;
  UINT32                         Width;
  UINT32                         Height;
} UI_CANVAS;

typedef struct {
  BOOLEAN                        IsDark;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgCanvas;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgSidebar;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgMain;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgToolbar;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgCardAi;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgCardUser;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgCardTool;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgCardCall;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgCardErr;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgCardSys;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgInput;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgCode;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgPill;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgHover;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgTblHdr;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgTblAlt;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Border;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BorderStrong;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Primary;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  PrimaryHover;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  PrimaryText;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  TextPrimary;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  TextSecondary;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  TextMuted;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  AccentGreen;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  AccentAmber;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  AccentRed;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  AccentCyan;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  CodeText;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  ToggleOff;
} UI_THEME;

CONST UI_THEME *
UiGetTheme (
  IN BOOLEAN  DarkMode
  );

EFI_STATUS
UiFontLoad (
  IN  CONST CHAR16  *Path,
  OUT UI_FONT_PACK  *Pack
  );

VOID
UiFontFree (
  IN OUT UI_FONT_PACK  *Pack
  );

UINT32
UiNextUtf8Codepoint (
  IN OUT CONST CHAR8  **Str,
  IN     CONST CHAR8  *End OPTIONAL
  );

VOID
UiFillRect (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     INT32                          W,
  IN     INT32                          H,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  );

VOID
UiDrawRectBorder (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     INT32                          W,
  IN     INT32                          H,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  );

VOID
UiFillRoundedRectAA (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     INT32                          W,
  IN     INT32                          H,
  IN     INT32                          Radius,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  );

VOID
UiDrawRoundedBorderAA (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     INT32                          W,
  IN     INT32                          H,
  IN     INT32                          Radius,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  );

VOID
UiFillCircleAA (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          Cx,
  IN     INT32                          Cy,
  IN     INT32                          Radius,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  );

VOID
UiDrawToggleSwitch (
  IN OUT UI_CANVAS       *Canvas,
  IN     INT32           X,
  IN     INT32           Y,
  IN     INT32           W,
  IN     INT32           H,
  IN     BOOLEAN         IsOn,
  IN     BOOLEAN         Hovered,
  IN     CONST UI_THEME  *Theme
  );

VOID
UiDrawButton (
  IN OUT UI_CANVAS           *Canvas,
  IN     CONST UI_FONT_PACK  *Pack,
  IN     INT32               X,
  IN     INT32               Y,
  IN     INT32               W,
  IN     INT32               H,
  IN     CONST CHAR8         *Label,
  IN     BOOLEAN             Primary,
  IN     BOOLEAN             Active,
  IN     BOOLEAN             Hovered,
  IN     CONST UI_THEME      *Theme
  );

VOID
UiDrawSegmented (
  IN OUT UI_CANVAS           *Canvas,
  IN     CONST UI_FONT_PACK  *Pack,
  IN     INT32               X,
  IN     INT32               Y,
  IN     INT32               W,
  IN     INT32               H,
  IN     CONST CHAR8         *LeftLabel,
  IN     CONST CHAR8         *RightLabel,
  IN     BOOLEAN             RightActive,
  IN     INT32               HoverSide,
  IN     CONST UI_THEME      *Theme
  );

VOID
UiDrawCursorArrow (
  IN OUT UI_CANVAS  *Canvas,
  IN     INT32      X,
  IN     INT32      Y
  );

INT32
UiMeasureTextRangePx (
  IN CONST UI_FONT_PACK  *Pack,
  IN UI_FONT_FACE_ID     FaceId,
  IN CONST CHAR8         *Text,
  IN UINTN               Len
  );

INT32
UiDrawTextRange (
  IN OUT UI_CANVAS                      *Canvas,
  IN     CONST UI_FONT_PACK             *Pack,
  IN     UI_FONT_FACE_ID                FaceId,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     CONST CHAR8                    *Text,
  IN     UINTN                          Len,
  IN     INT32                          MaxWidthPx,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fg
  );

INT32
UiDrawText (
  IN OUT UI_CANVAS                      *Canvas,
  IN     CONST UI_FONT_PACK             *Pack,
  IN     UI_FONT_FACE_ID                FaceId,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     CONST CHAR8                    *Text,
  IN     INT32                          MaxWidthPx,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fg
  );
