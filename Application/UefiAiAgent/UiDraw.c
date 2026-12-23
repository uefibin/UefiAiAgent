/** @file
  Pure-integer anti-aliased 2D primitives, 8-bit font engine, and UartStudio Light/Dark themes.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "UiDraw.h"
#include "Font8x16.h"

STATIC
EFI_GRAPHICS_OUTPUT_BLT_PIXEL
MakePx (
  IN UINT8  R,
  IN UINT8  G,
  IN UINT8  B
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P;

  P.Blue     = B;
  P.Green    = G;
  P.Red      = R;
  P.Reserved = 0;
  return P;
}

STATIC UI_THEME  mLightTheme;
STATIC UI_THEME  mDarkTheme;
STATIC BOOLEAN   mThemesInitialized = FALSE;

STATIC
VOID
InitThemes (
  VOID
  )
{
  if (mThemesInitialized) {
    return;
  }

  // Light theme (Minimalist neutral palette)
  mLightTheme.IsDark        = FALSE;
  mLightTheme.BgCanvas      = MakePx (244, 245, 247);  // #F4F5F7
  mLightTheme.BgSidebar     = MakePx (247, 248, 250);  // #F7F8FA
  mLightTheme.BgMain        = MakePx (255, 255, 255);  // #FFFFFF
  mLightTheme.BgToolbar     = MakePx (255, 255, 255);  // #FFFFFF
  mLightTheme.BgCardAi      = MakePx (255, 255, 255);  // #FFFFFF
  mLightTheme.BgCardUser    = MakePx (238, 243, 254);  // #EEF3FE
  mLightTheme.BgCardTool    = MakePx (249, 250, 251);  // #F9FAFB
  mLightTheme.BgCardCall    = MakePx (249, 250, 251);  // #F9FAFB
  mLightTheme.BgCardErr     = MakePx (254, 245, 245);  // #FEF5F5
  mLightTheme.BgCardSys     = MakePx (248, 249, 251);  // #F8F9FB
  mLightTheme.BgInput       = MakePx (255, 255, 255);  // #FFFFFF
  mLightTheme.BgCode        = MakePx (246, 247, 249);  // #F6F7F9
  mLightTheme.BgPill        = MakePx (241, 243, 246);  // #F1F3F6
  mLightTheme.BgHover       = MakePx (236, 239, 244);  // #ECEFF4
  mLightTheme.BgTblHdr      = MakePx (247, 248, 250);  // #F7F8FA
  mLightTheme.BgTblAlt      = MakePx (251, 252, 253);  // #FBFCFD
  mLightTheme.Border        = MakePx (232, 235, 240);  // #E8EBF0
  mLightTheme.BorderStrong  = MakePx (210, 215, 224);  // #D2D7E0
  mLightTheme.Primary       = MakePx (77, 107, 254);   // #4D6BFE
  mLightTheme.PrimaryHover  = MakePx (59, 89, 238);    // #3B59EE
  mLightTheme.PrimaryText   = MakePx (255, 255, 255);  // #FFFFFF
  mLightTheme.TextPrimary   = MakePx (26, 30, 38);     // #1A1E26
  mLightTheme.TextSecondary = MakePx (82, 91, 106);    // #525B6A
  mLightTheme.TextMuted     = MakePx (140, 149, 164);  // #8C95A4
  mLightTheme.AccentGreen   = MakePx (22, 163, 74);    // #16A34A
  mLightTheme.AccentAmber   = MakePx (217, 119, 6);    // #D97706
  mLightTheme.AccentRed     = MakePx (220, 38, 38);    // #DC2626
  mLightTheme.AccentCyan    = MakePx (71, 85, 105);    // #475569
  mLightTheme.CodeText      = MakePx (45, 55, 72);     // #2D3748
  mLightTheme.ToggleOff     = MakePx (203, 210, 220);  // #CBD2DC

  // Dark theme (Minimalist neutral dark palette)
  mDarkTheme.IsDark         = TRUE;
  mDarkTheme.BgCanvas       = MakePx (31, 35, 43);     // #1F232B
  mDarkTheme.BgSidebar      = MakePx (25, 28, 34);     // #191C22
  mDarkTheme.BgMain         = MakePx (19, 21, 26);     // #13151A
  mDarkTheme.BgToolbar      = MakePx (19, 21, 26);     // #13151A
  mDarkTheme.BgCardAi       = MakePx (19, 21, 26);     // #13151A
  mDarkTheme.BgCardUser     = MakePx (34, 46, 72);     // #222E48
  mDarkTheme.BgCardTool     = MakePx (26, 29, 36);     // #1A1D24
  mDarkTheme.BgCardCall     = MakePx (26, 29, 36);     // #1A1D24
  mDarkTheme.BgCardErr      = MakePx (45, 25, 28);     // #2D191C
  mDarkTheme.BgCardSys      = MakePx (26, 29, 36);     // #1A1D24
  mDarkTheme.BgInput        = MakePx (27, 30, 37);     // #1B1E25
  mDarkTheme.BgCode         = MakePx (26, 29, 36);     // #1A1D24
  mDarkTheme.BgPill         = MakePx (36, 40, 49);     // #242831
  mDarkTheme.BgHover        = MakePx (38, 43, 53);     // #262B35
  mDarkTheme.BgTblHdr       = MakePx (28, 32, 40);     // #1C2028
  mDarkTheme.BgTblAlt       = MakePx (23, 26, 32);     // #171A20
  mDarkTheme.Border         = MakePx (42, 47, 57);     // #2A2F39
  mDarkTheme.BorderStrong   = MakePx (62, 69, 82);     // #3E4552
  mDarkTheme.Primary        = MakePx (99, 127, 255);   // #637FFF
  mDarkTheme.PrimaryHover   = MakePx (77, 107, 254);   // #4D6BFE
  mDarkTheme.PrimaryText    = MakePx (255, 255, 255);  // #FFFFFF
  mDarkTheme.TextPrimary    = MakePx (232, 236, 242);  // #E8ECF2
  mDarkTheme.TextSecondary  = MakePx (168, 176, 190);  // #A8B0BE
  mDarkTheme.TextMuted      = MakePx (112, 121, 136);  // #707988
  mDarkTheme.AccentGreen    = MakePx (34, 197, 94);    // #22C55E
  mDarkTheme.AccentAmber    = MakePx (234, 179, 8);    // #EAB308
  mDarkTheme.AccentRed      = MakePx (239, 68, 68);    // #EF4444
  mDarkTheme.AccentCyan     = MakePx (148, 163, 184);  // #94A3B8
  mDarkTheme.CodeText       = MakePx (203, 213, 225);  // #CBD5E1
  mDarkTheme.ToggleOff      = MakePx (71, 80, 96);     // #475060

  mThemesInitialized = TRUE;
}

CONST UI_THEME *
UiGetTheme (
  IN BOOLEAN  DarkMode
  )
{
  InitThemes ();
  return DarkMode ? &mDarkTheme : &mLightTheme;
}

STATIC
VOID
BlendPixel (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fg,
  IN     UINT8                          Alpha
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Dst;
  UINT32                         A;
  UINT32                         Inv;

  if ((Canvas == NULL) || (Canvas->Pixels == NULL) || (Alpha == 0)) {
    return;
  }

  if ((X < 0) || (Y < 0) || (X >= (INT32)Canvas->Width) || (Y >= (INT32)Canvas->Height)) {
    return;
  }

  Dst = &Canvas->Pixels[(UINTN)Y * Canvas->Width + (UINTN)X];
  if (Alpha == 255) {
    *Dst = Fg;
    return;
  }

  A        = (UINT32)Alpha;
  Inv      = 255U - A;
  Dst->Red   = (UINT8)(((UINT32)Fg.Red * A + (UINT32)Dst->Red * Inv + 127U) / 255U);
  Dst->Green = (UINT8)(((UINT32)Fg.Green * A + (UINT32)Dst->Green * Inv + 127U) / 255U);
  Dst->Blue  = (UINT8)(((UINT32)Fg.Blue * A + (UINT32)Dst->Blue * Inv + 127U) / 255U);
}

VOID
UiFillRect (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     INT32                          W,
  IN     INT32                          H,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  INT32  X0;
  INT32  Y0;
  INT32  X1;
  INT32  Y1;
  INT32  Row;
  INT32  Col;

  if ((Canvas == NULL) || (Canvas->Pixels == NULL) || (W <= 0) || (H <= 0)) {
    return;
  }

  X0 = (X < 0) ? 0 : X;
  Y0 = (Y < 0) ? 0 : Y;
  X1 = (X + W > (INT32)Canvas->Width) ? (INT32)Canvas->Width : (X + W);
  Y1 = (Y + H > (INT32)Canvas->Height) ? (INT32)Canvas->Height : (Y + H);

  for (Row = Y0; Row < Y1; Row++) {
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Line = Canvas->Pixels + (UINTN)Row * Canvas->Width;
    for (Col = X0; Col < X1; Col++) {
      Line[Col] = Color;
    }
  }
}

VOID
UiDrawRectBorder (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     INT32                          W,
  IN     INT32                          H,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  if ((W <= 0) || (H <= 0)) {
    return;
  }

  UiFillRect (Canvas, X, Y, W, 1, Color);
  UiFillRect (Canvas, X, Y + H - 1, W, 1, Color);
  UiFillRect (Canvas, X, Y, 1, H, Color);
  UiFillRect (Canvas, X + W - 1, Y, 1, H, Color);
}

// 4x4 subpixel coverage in [0..255] for a corner square [0..R) x [0..R).
STATIC
UINT8
CornerFillCoverage (
  IN INT32  Dx,
  IN INT32  Dy,
  IN INT32  R
  )
{
  INT32  R2_16 = R * R * 16;
  INT32  Hits  = 0;
  INT32  Sy;
  INT32  Sx;

  for (Sy = 0; Sy < 4; Sy++) {
    INT32  Cy = Dx * 4 + Sy * 0; // unused
    INT32  Py = (2 * Dy * 4 + 2 * Sy + 1) - 2 * 4 * 0;
    (VOID)Cy;
    (VOID)Py;
  }

  // Exact integer coordinates scaled by 8: pixel center grid in [0..8R].
  // Point (x, y) is relative to circle center (R, R) from outside inward:
  // dx = (R - 1 - col) >= 0, dy = (R - 1 - row) >= 0.
  for (Sy = 0; Sy < 4; Sy++) {
    INT32  Py = Dx * 0;
    INT32  SubY = Dy * 8 + Sy * 2 + 1; // 1..8R-1, radius scaled by 8 => dist^2 <= (8R)^2
    (VOID)Py;
    for (Sx = 0; Sx < 4; Sx++) {
      INT32  SubX = Dx * 8 + Sx * 2 + 1;
      if (SubX * SubX + SubY * SubY <= R2_16 * 4) {
        Hits++;
      }
    }
  }

  return (UINT8)((Hits * 255 + 8) / 16);
}

STATIC
UINT8
CornerRingCoverage (
  IN INT32  Dx,
  IN INT32  Dy,
  IN INT32  R
  )
{
  INT32  ROuterSq = (R * 8) * (R * 8);
  INT32  RInner   = (R > 1) ? (R - 1) : 0;
  INT32  RInnerSq = (RInner * 8) * (RInner * 8);
  INT32  Hits     = 0;
  INT32  Sy;
  INT32  Sx;

  for (Sy = 0; Sy < 4; Sy++) {
    INT32  SubY = Dy * 8 + Sy * 2 + 1;
    for (Sx = 0; Sx < 4; Sx++) {
      INT32  SubX = Dx * 8 + Sx * 2 + 1;
      INT32  DistSq = SubX * SubX + SubY * SubY;
      if ((DistSq <= ROuterSq) && (DistSq >= RInnerSq)) {
        Hits++;
      }
    }
  }

  return (UINT8)((Hits * 255 + 8) / 16);
}

VOID
UiFillRoundedRectAA (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     INT32                          W,
  IN     INT32                          H,
  IN     INT32                          Radius,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  INT32  R;
  INT32  Row;
  INT32  Col;

  if ((Canvas == NULL) || (Canvas->Pixels == NULL) || (W <= 0) || (H <= 0)) {
    return;
  }

  R = Radius;
  if (R * 2 > W) {
    R = W / 2;
  }

  if (R * 2 > H) {
    R = H / 2;
  }

  if (R <= 1) {
    UiFillRect (Canvas, X, Y, W, H, Color);
    return;
  }

  // Solid center bands (zero blending overhead).
  UiFillRect (Canvas, X + R, Y, W - 2 * R, H, Color);
  UiFillRect (Canvas, X, Y + R, R, H - 2 * R, Color);
  UiFillRect (Canvas, X + W - R, Y + R, R, H - 2 * R, Color);

  // 4 rounded corners with 4x4 integer AA.
  for (Row = 0; Row < R; Row++) {
    INT32  Dy = R - 1 - Row;
    for (Col = 0; Col < R; Col++) {
      INT32  Dx  = R - 1 - Col;
      UINT8  Cov = CornerFillCoverage (Dx, Dy, R);
      if (Cov > 0) {
        BlendPixel (Canvas, X + Col, Y + Row, Color, Cov);
        BlendPixel (Canvas, X + W - 1 - Col, Y + Row, Color, Cov);
        BlendPixel (Canvas, X + Col, Y + H - 1 - Row, Color, Cov);
        BlendPixel (Canvas, X + W - 1 - Col, Y + H - 1 - Row, Color, Cov);
      }
    }
  }
}

VOID
UiDrawRoundedBorderAA (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     INT32                          W,
  IN     INT32                          H,
  IN     INT32                          Radius,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  INT32  R;
  INT32  Row;
  INT32  Col;

  if ((Canvas == NULL) || (Canvas->Pixels == NULL) || (W <= 0) || (H <= 0)) {
    return;
  }

  R = Radius;
  if (R * 2 > W) {
    R = W / 2;
  }

  if (R * 2 > H) {
    R = H / 2;
  }

  if (R <= 1) {
    UiDrawRectBorder (Canvas, X, Y, W, H, Color);
    return;
  }

  UiFillRect (Canvas, X + R, Y, W - 2 * R, 1, Color);
  UiFillRect (Canvas, X + R, Y + H - 1, W - 2 * R, 1, Color);
  UiFillRect (Canvas, X, Y + R, 1, H - 2 * R, Color);
  UiFillRect (Canvas, X + W - 1, Y + R, 1, H - 2 * R, Color);

  for (Row = 0; Row < R; Row++) {
    INT32  Dy = R - 1 - Row;
    for (Col = 0; Col < R; Col++) {
      INT32  Dx  = R - 1 - Col;
      UINT8  Cov = CornerRingCoverage (Dx, Dy, R);
      if (Cov > 0) {
        BlendPixel (Canvas, X + Col, Y + Row, Color, Cov);
        BlendPixel (Canvas, X + W - 1 - Col, Y + Row, Color, Cov);
        BlendPixel (Canvas, X + Col, Y + H - 1 - Row, Color, Cov);
        BlendPixel (Canvas, X + W - 1 - Col, Y + H - 1 - Row, Color, Cov);
      }
    }
  }
}

VOID
UiFillCircleAA (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          Cx,
  IN     INT32                          Cy,
  IN     INT32                          Radius,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  INT32  Dy;
  INT32  Dx;
  INT32  R2_64;

  if ((Canvas == NULL) || (Canvas->Pixels == NULL) || (Radius <= 0)) {
    return;
  }

  R2_64 = (Radius * 8) * (Radius * 8);
  for (Dy = -Radius; Dy <= Radius; Dy++) {
    for (Dx = -Radius; Dx <= Radius; Dx++) {
      INT32  Hits = 0;
      INT32  Sy;
      INT32  Sx;
      for (Sy = 0; Sy < 4; Sy++) {
        INT32  Py = Dy * 8 + (Sy * 2 - 3);
        for (Sx = 0; Sx < 4; Sx++) {
          INT32  Px = Dx * 8 + (Sx * 2 - 3);
          if (Px * Px + Py * Py <= R2_64) {
            Hits++;
          }
        }
      }

      if (Hits > 0) {
        BlendPixel (Canvas, Cx + Dx, Cy + Dy, Color, (UINT8)((Hits * 255 + 8) / 16));
      }
    }
  }
}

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
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  TrackCol;
  INT32                          KnobR;
  INT32                          KnobCx;
  INT32                          KnobCy;

  if ((Canvas == NULL) || (Theme == NULL) || (W < 24) || (H < 14)) {
    return;
  }

  TrackCol = IsOn ? (Hovered ? Theme->PrimaryHover : Theme->Primary) : (Hovered ? Theme->BorderStrong : Theme->ToggleOff);
  UiFillRoundedRectAA (Canvas, X, Y, W, H, H / 2, TrackCol);

  KnobR  = (H - 6) / 2;
  if (KnobR < 4) {
    KnobR = 4;
  }

  KnobCy = Y + H / 2;
  KnobCx = IsOn ? (X + W - 3 - KnobR) : (X + 3 + KnobR);
  UiFillCircleAA (Canvas, KnobCx, KnobCy, KnobR, Theme->PrimaryText);
}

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
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Bg;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Border;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fg;
  INT32                          TextW;
  INT32                          TextX;
  INT32                          TextY;
  UI_FONT_FACE_ID                Face;

  if ((Canvas == NULL) || (Theme == NULL) || (W <= 0) || (H <= 0)) {
    return;
  }

  if (Primary) {
    Bg     = Hovered ? Theme->PrimaryHover : Theme->Primary;
    Border = Bg;
    Fg     = Theme->PrimaryText;
    Face   = UI_FONT_BOLD;
  } else if (Active) {
    Bg     = Theme->BgHover;
    Border = Theme->Primary;
    Fg     = Theme->Primary;
    Face   = UI_FONT_BOLD;
  } else {
    Bg     = Hovered ? Theme->BgHover : Theme->BgToolbar;
    Border = Hovered ? Theme->BorderStrong : Theme->Border;
    Fg     = Theme->TextSecondary;
    Face   = UI_FONT_REGULAR;
  }

  UiFillRoundedRectAA (Canvas, X, Y, W, H, 6, Bg);
  if (!Primary) {
    UiDrawRoundedBorderAA (Canvas, X, Y, W, H, 6, Border);
  }

  if ((Label != NULL) && (*Label != '\0')) {
    TextW = UiMeasureTextRangePx (Pack, Face, Label, AsciiStrLen (Label));
    TextX = X + (W - TextW) / 2;
    if (TextX < X + 4) {
      TextX = X + 4;
    }

    TextY = Y + (H - 16) / 2;
    UiDrawText (Canvas, Pack, Face, TextX, TextY, Label, W - 8, Fg);
  }
}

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
  )
{
  INT32  HalfW;
  INT32  LW;
  INT32  RW;
  INT32  TextY;

  if ((Canvas == NULL) || (Theme == NULL) || (W < 40) || (H < 18)) {
    return;
  }

  HalfW = W / 2;
  UiFillRoundedRectAA (Canvas, X, Y, W, H, 6, Theme->BgCode);
  UiDrawRoundedBorderAA (Canvas, X, Y, W, H, 6, Theme->Border);

  if (!RightActive) {
    UiFillRoundedRectAA (Canvas, X + 2, Y + 2, HalfW - 2, H - 4, 5, Theme->BgMain);
    UiDrawRoundedBorderAA (Canvas, X + 2, Y + 2, HalfW - 2, H - 4, 5, Theme->BorderStrong);
  } else {
    UiFillRoundedRectAA (Canvas, X + HalfW, Y + 2, W - HalfW - 2, H - 4, 5, Theme->BgMain);
    UiDrawRoundedBorderAA (Canvas, X + HalfW, Y + 2, W - HalfW - 2, H - 4, 5, Theme->BorderStrong);
  }

  TextY = Y + (H - 16) / 2;
  if (LeftLabel != NULL) {
    UI_FONT_FACE_ID  LF = !RightActive ? UI_FONT_BOLD : UI_FONT_REGULAR;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  LCol = !RightActive ? Theme->Primary : ((HoverSide == 0) ? Theme->TextPrimary : Theme->TextMuted);
    LW = UiMeasureTextRangePx (Pack, LF, LeftLabel, AsciiStrLen (LeftLabel));
    UiDrawText (Canvas, Pack, LF, X + (HalfW - LW) / 2, TextY, LeftLabel, HalfW - 4, LCol);
  }

  if (RightLabel != NULL) {
    UI_FONT_FACE_ID  RF = RightActive ? UI_FONT_BOLD : UI_FONT_REGULAR;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  RCol = RightActive ? Theme->Primary : ((HoverSide == 1) ? Theme->TextPrimary : Theme->TextMuted);
    RW = UiMeasureTextRangePx (Pack, RF, RightLabel, AsciiStrLen (RightLabel));
    UiDrawText (Canvas, Pack, RF, X + HalfW + ((W - HalfW) - RW) / 2, TextY, RightLabel, (W - HalfW) - 4, RCol);
  }
}

STATIC CONST CHAR8 *mCursorMask[18] = {
  "X...........",
  "XX..........",
  "XOX.........",
  "XOOX........",
  "XOOOX.......",
  "XOOOOX......",
  "XOOOOOX.....",
  "XOOOOOOX....",
  "XOOOOOOOX...",
  "XOOOOOOOOX..",
  "XOOOOOXXXXX.",
  "XOOOXOX.....",
  "XOX.XOOX....",
  "XX...XOOX...",
  "X....XOOX...",
  "......XOOX..",
  "......XXXX..",
  "............"
};

VOID
UiDrawCursorArrow (
  IN OUT UI_CANVAS  *Canvas,
  IN     INT32      X,
  IN     INT32      Y
  )
{
  INT32                          Row;
  INT32                          Col;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Outline = MakePx (15, 23, 42);
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fill    = MakePx (255, 255, 255);

  if ((Canvas == NULL) || (Canvas->Pixels == NULL)) {
    return;
  }

  for (Row = 0; Row < 18; Row++) {
    INT32  Py = Y + Row;
    if ((Py < 0) || (Py >= (INT32)Canvas->Height)) {
      continue;
    }

    for (Col = 0; Col < 12; Col++) {
      CHAR8  C  = mCursorMask[Row][Col];
      INT32  Px = X + Col;
      if ((Px < 0) || (Px >= (INT32)Canvas->Width)) {
        continue;
      }

      if (C == 'X') {
        Canvas->Pixels[(UINTN)Py * Canvas->Width + (UINTN)Px] = Outline;
      } else if (C == 'O') {
        Canvas->Pixels[(UINTN)Py * Canvas->Width + (UINTN)Px] = Fill;
      }
    }
  }
}

EFI_STATUS
UiFontLoad (
  IN  CONST CHAR16  *Path,
  OUT UI_FONT_PACK  *Pack
  )
{
  EFI_STATUS             Status;
  VOID                   *Buf;
  UINTN                  Size;
  CONST UI_FONT_HEADER   *Hdr;
  UINTN                  FaceTblOff;
  UINTN                  GlyphTblOff;

  if ((Path == NULL) || (Pack == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Pack, sizeof (UI_FONT_PACK));
  Buf    = NULL;
  Size   = 0;
  Status = AgentReadFileFromEsp (Path, 8 * 1024 * 1024, &Buf, &Size);
  if (EFI_ERROR (Status) || (Buf == NULL) || (Size < sizeof (UI_FONT_HEADER))) {
    if (Buf != NULL) {
      FreePool (Buf);
    }

    return EFI_NOT_FOUND;
  }

  Hdr         = (CONST UI_FONT_HEADER *)Buf;
  FaceTblOff  = sizeof (UI_FONT_HEADER);
  GlyphTblOff = FaceTblOff + (UINTN)Hdr->FaceCount * sizeof (UI_FONT_FACE);

  if ((Hdr->Magic != UI_FONT_MAGIC) ||
      (Hdr->Version != 1) ||
      (Hdr->FaceCount == 0) ||
      (Hdr->FaceCount > 8) ||
      (Hdr->BitmapDataOff < GlyphTblOff) ||
      ((UINTN)Hdr->BitmapDataOff > Size) ||
      (GlyphTblOff + (UINTN)Hdr->GlyphCount * sizeof (UI_FONT_GLYPH) > Hdr->BitmapDataOff))
  {
    FreePool (Buf);
    return EFI_VOLUME_CORRUPTED;
  }

  Pack->RawData    = (UINT8 *)Buf;
  Pack->RawSize    = Size;
  Pack->Faces      = (CONST UI_FONT_FACE *)(Pack->RawData + FaceTblOff);
  Pack->FaceCount  = Hdr->FaceCount;
  Pack->Glyphs     = (CONST UI_FONT_GLYPH *)(Pack->RawData + GlyphTblOff);
  Pack->GlyphCount = Hdr->GlyphCount;
  Pack->BitmapData = Pack->RawData + Hdr->BitmapDataOff;
  Pack->BitmapSize = Size - Hdr->BitmapDataOff;
  Pack->Loaded     = TRUE;
  return EFI_SUCCESS;
}

VOID
UiFontFree (
  IN OUT UI_FONT_PACK  *Pack
  )
{
  if (Pack == NULL) {
    return;
  }

  if (Pack->RawData != NULL) {
    FreePool (Pack->RawData);
  }

  ZeroMem (Pack, sizeof (UI_FONT_PACK));
}

STATIC
CONST UI_FONT_GLYPH *
BinarySearchFace (
  IN CONST UI_FONT_PACK  *Pack,
  IN UINT16              FaceIdx,
  IN UINT32              Codepoint
  )
{
  CONST UI_FONT_FACE   *Face;
  UINT32               Lo;
  UINT32               Hi;
  UINT32               Base;

  if ((Pack == NULL) || !Pack->Loaded || (FaceIdx >= Pack->FaceCount)) {
    return NULL;
  }

  Face = &Pack->Faces[FaceIdx];
  if ((Face->GlyphCount == 0) || (Face->FirstGlyphIdx + Face->GlyphCount > Pack->GlyphCount)) {
    return NULL;
  }

  Base = Face->FirstGlyphIdx;
  Lo   = 0;
  Hi   = Face->GlyphCount;
  while (Lo < Hi) {
    UINT32               Mid = Lo + (Hi - Lo) / 2;
    CONST UI_FONT_GLYPH  *G  = &Pack->Glyphs[Base + Mid];
    if (G->Codepoint == Codepoint) {
      return G;
    }

    if (G->Codepoint < Codepoint) {
      Lo = Mid + 1;
    } else {
      Hi = Mid;
    }
  }

  return NULL;
}

STATIC
UINT32
NormalizeDisplayCodepoint (
  IN UINT32  Cp
  )
{
  // Zero-width formatters, variation selectors & combining marks (e.g. U+FE0F, U+20E3 in '1️⃣')
  if (((Cp >= 0xFE00) && (Cp <= 0xFE0F)) ||
      ((Cp >= 0x20D0) && (Cp <= 0x20FF)) ||
      ((Cp >= 0x0300) && (Cp <= 0x036F)) ||
      (Cp == 0x200B) || (Cp == 0x200C) || (Cp == 0x200D) ||
      (Cp == 0x2060) || (Cp == 0x00AD) || (Cp == 0xFEFF))
  {
    return 0;
  }

  if ((Cp == 0x00A0) ||
      ((Cp >= 0x2000) && (Cp <= 0x200A)) ||
      (Cp == 0x202F) ||
      (Cp == 0x205F) ||
      (Cp == 0x3000))
  {
    return ' ';
  }

  if (Cp == 0x2705) {
    return 0x2713; // ✅ -> ✓
  }

  if ((Cp == 0x274C) || (Cp == 0x274E)) {
    return 0x2715; // ❌ -> ✕
  }

  if (Cp == 0x2139) {
    return 'i'; // ℹ -> i
  }

  return Cp;
}

STATIC
CONST UI_FONT_GLYPH *
LookupGlyphWithFallback (
  IN  CONST UI_FONT_PACK  *Pack,
  IN  UI_FONT_FACE_ID     FaceId,
  IN  UINT32              Codepoint,
  OUT UINT16              *OutFaceIdx
  )
{
  CONST UI_FONT_GLYPH  *G;
  UINT16               F = (UINT16)FaceId;

  if ((Pack == NULL) || !Pack->Loaded) {
    return NULL;
  }

  if (F >= Pack->FaceCount) {
    F = 0;
  }

  G = BinarySearchFace (Pack, F, Codepoint);
  if (G != NULL) {
    *OutFaceIdx = F;
    return G;
  }

  if (F != UI_FONT_REGULAR) {
    G = BinarySearchFace (Pack, UI_FONT_REGULAR, Codepoint);
    if (G != NULL) {
      *OutFaceIdx = UI_FONT_REGULAR;
      return G;
    }
  }

  if ((F != UI_FONT_MONO) && (Pack->FaceCount > UI_FONT_MONO)) {
    G = BinarySearchFace (Pack, UI_FONT_MONO, Codepoint);
    if (G != NULL) {
      *OutFaceIdx = UI_FONT_MONO;
      return G;
    }
  }

  if ((Codepoint >= 0x2500) && (Codepoint <= 0x257F)) {
    UINT32  AsciiBox = '+';
    if ((Codepoint == 0x2500) || (Codepoint == 0x2501) || (Codepoint == 0x2550)) {
      AsciiBox = '-';
    } else if ((Codepoint == 0x2502) || (Codepoint == 0x2503) || (Codepoint == 0x2551)) {
      AsciiBox = '|';
    }

    G = BinarySearchFace (Pack, F, AsciiBox);
    if (G != NULL) {
      *OutFaceIdx = F;
      return G;
    }
  }

  if (((Codepoint >= 0x2010) && (Codepoint <= 0x2015)) || (Codepoint == 0x2212)) {
    G = BinarySearchFace (Pack, F, '-');
    if (G != NULL) {
      *OutFaceIdx = F;
      return G;
    }
  }

  // Fallback missing circled / parenthesized / period digits (①..⑨, ⑴..⑼, ⒈..⒐, ❶..❾, ➀..➈, ➊..➒) to ASCII '1'..'9'
  {
    UINT32  DigitChar = 0;
    if ((Codepoint >= 0x2460) && (Codepoint <= 0x2468)) {
      DigitChar = '1' + (Codepoint - 0x2460);
    } else if ((Codepoint >= 0x2474) && (Codepoint <= 0x247C)) {
      DigitChar = '1' + (Codepoint - 0x2474);
    } else if ((Codepoint >= 0x2488) && (Codepoint <= 0x2490)) {
      DigitChar = '1' + (Codepoint - 0x2488);
    } else if ((Codepoint >= 0x2776) && (Codepoint <= 0x277E)) {
      DigitChar = '1' + (Codepoint - 0x2776);
    } else if ((Codepoint >= 0x2780) && (Codepoint <= 0x2788)) {
      DigitChar = '1' + (Codepoint - 0x2780);
    } else if ((Codepoint >= 0x278A) && (Codepoint <= 0x2792)) {
      DigitChar = '1' + (Codepoint - 0x278A);
    }

    if (DigitChar != 0) {
      G = BinarySearchFace (Pack, F, DigitChar);
      if (G != NULL) {
        *OutFaceIdx = F;
        return G;
      }
    }
  }

  if ((Codepoint >= 0x1F000) || ((Codepoint >= 0x2600) && (Codepoint <= 0x27BF))) {
    G = BinarySearchFace (Pack, UI_FONT_REGULAR, 0x2022);
    if (G != NULL) {
      *OutFaceIdx = UI_FONT_REGULAR;
      return G;
    }
  }

  G = BinarySearchFace (Pack, UI_FONT_REGULAR, '?');
  if (G != NULL) {
    *OutFaceIdx = UI_FONT_REGULAR;
    return G;
  }

  return NULL;
}

UINT32
UiNextUtf8Codepoint (
  IN OUT CONST CHAR8  **Str,
  IN     CONST CHAR8  *End OPTIONAL
  )
{
  CONST UINT8  *S;
  UINTN        Avail;
  UINT32       Cp;

  if ((Str == NULL) || (*Str == NULL)) {
    return 0;
  }

  S     = (CONST UINT8 *)(*Str);
  Avail = (End != NULL) ? (UINTN)(End - *Str) : 4;
  if (Avail == 0) {
    return 0;
  }

  if (S[0] < 0x80) {
    Cp    = S[0];
    *Str += 1;
  } else if ((Avail >= 2) && ((S[0] & 0xE0) == 0xC0) && ((S[1] & 0xC0) == 0x80)) {
    Cp    = ((UINT32)(S[0] & 0x1F) << 6) | (UINT32)(S[1] & 0x3F);
    *Str += 2;
  } else if ((Avail >= 3) && ((S[0] & 0xF0) == 0xE0) && ((S[1] & 0xC0) == 0x80) && ((S[2] & 0xC0) == 0x80)) {
    Cp    = ((UINT32)(S[0] & 0x0F) << 12) | ((UINT32)(S[1] & 0x3F) << 6) | (UINT32)(S[2] & 0x3F);
    *Str += 3;
  } else if ((Avail >= 4) && ((S[0] & 0xF8) == 0xF0) && ((S[1] & 0xC0) == 0x80) && ((S[2] & 0xC0) == 0x80) && ((S[3] & 0xC0) == 0x80)) {
    Cp    = ((UINT32)(S[0] & 0x07) << 18) | ((UINT32)(S[1] & 0x3F) << 12) | ((UINT32)(S[2] & 0x3F) << 6) | (UINT32)(S[3] & 0x3F);
    *Str += 4;
  } else {
    Cp    = '?';
    *Str += 1;
  }

  return Cp;
}

STATIC
VOID
DrawFallbackGlyph8x16 (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     CHAR8                          Ch,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fg,
  IN     BOOLEAN                        Bold
  )
{
  UINT8        Idx;
  CONST UINT8  *Bits;
  INT32        Row;
  INT32        Col;

  if (((UINT8)Ch < AGENT_FONT8X16_FIRST) || ((UINT8)Ch > AGENT_FONT8X16_LAST)) {
    Ch = '?';
  }

  Idx  = (UINT8)Ch - AGENT_FONT8X16_FIRST;
  Bits = mFont8x16[Idx];
  for (Row = 0; Row < 16; Row++) {
    INT32  Py = Y + Row;
    if ((Py < 0) || (Py >= (INT32)Canvas->Height)) {
      continue;
    }

    for (Col = 0; Col < 8; Col++) {
      if ((Bits[Row] & (0x80 >> Col)) != 0) {
        INT32  Px = X + Col;
        if ((Px >= 0) && (Px < (INT32)Canvas->Width)) {
          Canvas->Pixels[(UINTN)Py * Canvas->Width + (UINTN)Px] = Fg;
        }

        if (Bold && (Px + 1 >= 0) && (Px + 1 < (INT32)Canvas->Width)) {
          Canvas->Pixels[(UINTN)Py * Canvas->Width + (UINTN)(Px + 1)] = Fg;
        }
      }
    }
  }
}

INT32
UiMeasureTextRangePx (
  IN CONST UI_FONT_PACK  *Pack,
  IN UI_FONT_FACE_ID     FaceId,
  IN CONST CHAR8         *Text,
  IN UINTN               Len
  )
{
  CONST CHAR8  *P;
  CONST CHAR8  *End;
  INT32        Width;

  if ((Text == NULL) || (Len == 0)) {
    return 0;
  }

  P     = Text;
  End   = Text + Len;
  Width = 0;
  while (P < End) {
    UINT32  Cp = NormalizeDisplayCodepoint (UiNextUtf8Codepoint (&P, End));
    if (Cp == 0) {
      continue;
    }

    if (Cp == '\t') {
      Width += 16;
      continue;
    }

    if ((Pack != NULL) && Pack->Loaded) {
      UINT16               UsedFace = 0;
      CONST UI_FONT_GLYPH  *G = LookupGlyphWithFallback (Pack, FaceId, Cp, &UsedFace);
      if (G != NULL) {
        Width += (INT32)G->AdvanceX;
        continue;
      }
    }

    Width += (Cp <= 0x7E) ? 8 : 14;
  }

  return Width;
}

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
  )
{
  CONST CHAR8  *P;
  CONST CHAR8  *End;
  INT32        CurX;
  INT32        TargetAscent;

  if ((Canvas == NULL) || (Canvas->Pixels == NULL) || (Text == NULL) || (Len == 0)) {
    return X;
  }

  TargetAscent = 14;
  if ((Pack != NULL) && Pack->Loaded && (Pack->FaceCount > 0)) {
    TargetAscent = (INT32)Pack->Faces[0].Ascent - 4;
    if (TargetAscent < 12) {
      TargetAscent = 12;
    }
  }

  P    = Text;
  End  = Text + Len;
  CurX = X;

  while (P < End) {
    UINT32  Cp = NormalizeDisplayCodepoint (UiNextUtf8Codepoint (&P, End));
    if (Cp == 0) {
      continue;
    }

    if (Cp == '\t') {
      if ((MaxWidthPx > 0) && (CurX + 16 - X > MaxWidthPx)) {
        break;
      }

      CurX += 16;
      continue;
    }

    if ((Pack != NULL) && Pack->Loaded) {
      UINT16               UsedFace = 0;
      CONST UI_FONT_GLYPH  *G = LookupGlyphWithFallback (Pack, FaceId, Cp, &UsedFace);
      if (G != NULL) {
        INT32  Adv = (INT32)G->AdvanceX;
        if ((MaxWidthPx > 0) && (CurX + Adv - X > MaxWidthPx)) {
          break;
        }

        if ((G->Width > 0) && (G->Height > 0) &&
            ((UINTN)G->BitmapOffset + (UINTN)G->Width * G->Height <= Pack->BitmapSize))
        {
          CONST UINT8  *Bmp     = Pack->BitmapData + G->BitmapOffset;
          INT32        FaceAsc  = (INT32)Pack->Faces[UsedFace].Ascent;
          INT32        BaseOffY = TargetAscent - FaceAsc + (INT32)G->OffsetY - ((UsedFace == UI_FONT_MONO) ? 1 : 0);
          INT32        Gx       = CurX + (INT32)G->OffsetX;
          INT32        Gy       = Y + BaseOffY;
          UINT16       Row;
          UINT16       Col;

          for (Row = 0; Row < G->Height; Row++) {
            for (Col = 0; Col < G->Width; Col++) {
              UINT8  Alpha = Bmp[(UINTN)Row * G->Width + Col];
              if (Alpha > 0) {
                BlendPixel (Canvas, Gx + (INT32)Col, Gy + (INT32)Row, Fg, Alpha);
              }
            }
          }
        }

        CurX += Adv;
        continue;
      }
    }

    if ((MaxWidthPx > 0) && (CurX + 8 - X > MaxWidthPx)) {
      break;
    }

    DrawFallbackGlyph8x16 (
      Canvas,
      CurX,
      Y + 1,
      (Cp >= 0x20 && Cp <= 0x7E) ? (CHAR8)Cp : '?',
      Fg,
      (FaceId == UI_FONT_BOLD)
      );
    CurX += 8;
  }

  return CurX;
}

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
  )
{
  if (Text == NULL) {
    return X;
  }

  return UiDrawTextRange (Canvas, Pack, FaceId, X, Y, Text, AsciiStrLen (Text), MaxWidthPx, Fg);
}
