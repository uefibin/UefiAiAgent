/** @file
  Modern UartStudio-style GOP graphical UI (Light default + Dark toggle + AA fonts + UEFI mouse)
  with SimpleTextOut console fallback.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentUi.h"
#include "AgentTools.h"
#include "AgentStrings.h"
#include "UiDraw.h"
#include "UiIme.h"
#include "Touchpad.h"
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleTextInEx.h>
#include <Protocol/SimplePointer.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/UsbIo.h>
#include <Protocol/PciIo.h>
#include <Protocol/EdidActive.h>
#include <Protocol/EdidDiscovered.h>
#include <Library/UefiLib.h>

#define UI_MAX_MESSAGES    256
#define UI_HISTORY_SIZE    16
#define UI_INPUT_MAX       512
#define UI_MAX_HIT_RECTS   256
#define UI_MAX_POINTERS    8

#define UI_HEADER_H        42
#define UI_SIDEBAR_W_OPEN  236
#define UI_COMPOSER_H      104
#define UI_STATUS_H        26
#define UI_CHAT_MAX_W      780

#define UI_ROW_H           26
#define UI_ROW_TEXT_Y      5
#define UI_ROW_GAP_H       14
#define TBL_MAX_COLS       8
#define TBL_MAX_CELL_LINES 16
#define TBL_MAX_TABLES     96
#define UI_MAX_RAW_LINES   1024
#define UI_MAX_WRAP_SEGS   64

typedef struct {
  AGENT_MSG_ROLE  Role;
  CHAR8           Title[64];
  CHAR8           *Text;
  BOOLEAN         Collapsed;
} UI_MESSAGE;

typedef enum {
  HIT_NONE = 0,
  HIT_THEME_TOGGLE,
  HIT_RAW_TOGGLE,
  HIT_CONFIRM_TOGGLE,
  HIT_RO_TOGGLE,
  HIT_SIDEBAR_TOGGLE,
  HIT_BTN_NEW_SESSION,
  HIT_SIDEBAR_TOOLS_TOGGLE,
  HIT_SIDEBAR_SYS_TOGGLE,
  HIT_SESSION_ITEM,
  HIT_BTN_RESUME_MODAL,
  HIT_BTN_EXPORT,
  HIT_BTN_CLEAR,
  HIT_BTN_QUIT,
  HIT_BTN_SEND,
  HIT_BTN_STOP,
  HIT_SCROLL_BOTTOM,
  HIT_TOOL_CHIP,
  HIT_INPUT_BOX,
  HIT_IME_TOGGLE,
  HIT_IME_CANDIDATE,
  HIT_IME_PREV_PAGE,
  HIT_IME_NEXT_PAGE,
  HIT_MODEL_PICKER,
  HIT_MODEL_MENU_MODELS,
  HIT_MODEL_MENU_REASONING,
  HIT_MODEL_BACK,
  HIT_REASONING_ITEM,
  HIT_MODEL_ITEM,
  HIT_MODEL_PREV,
  HIT_MODEL_NEXT,
  HIT_DISPLAY_PICKER,
  HIT_DISPLAY_SCALE_ITEM,
  HIT_DISPLAY_MENU_MODES,
  HIT_DISPLAY_BACK,
  HIT_DISPLAY_MODE_ITEM,
  HIT_DISPLAY_MODE_PREV,
  HIT_DISPLAY_MODE_NEXT,
  HIT_CARD_TOGGLE,
  HIT_CARD_COPY,
  HIT_TOOL_PREV_PAGE,
  HIT_TOOL_NEXT_PAGE,
  HIT_SLASH_ITEM,
  HIT_SLASH_PREV,
  HIT_SLASH_NEXT,
  HIT_BRAND_MENU,
  HIT_BRAND_LANG_MENU,
  HIT_BRAND_BACK,
  HIT_BRAND_LANG_ITEM,
  HIT_BRAND_HELP,
  HIT_BRAND_ABOUT,
  HIT_MODAL_BACKDROP,
  HIT_MODAL_BODY,
  HIT_MODAL_CLOSE,
  HIT_WELCOME_PROMPT,
  HIT_CTX_ITEM,
  HIT_QUEUED_CANCEL
} UI_HIT_ACTION;

typedef enum {
  CTX_TARGET_CHAT = 0,
  CTX_TARGET_INPUT
} UI_CTX_TARGET;

typedef enum {
  CTX_ACT_NONE = 0,
  CTX_ACT_COPY_MSG,
  CTX_ACT_COPY_INPUT,
  CTX_ACT_PASTE,
  CTX_ACT_CLEAR_INPUT,
  CTX_ACT_TOGGLE_IME,
  CTX_ACT_SCROLL_BOTTOM,
  CTX_ACT_NATURAL_SCROLL,
  CTX_ACT_TOGGLE_THEME,
  CTX_ACT_EXPORT,
  CTX_ACT_CLEAR_CHAT
} UI_CTX_ACTION;

typedef struct {
  INT32  YTop;
  INT32  YBot;
  INT32  MsgIdx;
} UI_MSG_HIT;

typedef enum {
  UI_INFO_MODAL_NONE = 0,
  UI_INFO_MODAL_HELP,
  UI_INFO_MODAL_ABOUT
} UI_INFO_MODAL_KIND;

typedef enum {
  MODEL_POPUP_ROOT = 0,
  MODEL_POPUP_MODELS,
  MODEL_POPUP_REASONING
} UI_MODEL_POPUP_VIEW;

typedef enum {
  DISPLAY_POPUP_ROOT = 0,
  DISPLAY_POPUP_MODES
} UI_DISPLAY_POPUP_VIEW;

typedef enum {
  BRAND_MENU_ROOT = 0,
  BRAND_MENU_LANG
} UI_BRAND_MENU_VIEW;

typedef struct {
  BOOLEAN        Active;
  UI_HIT_ACTION  Action;
  INT32          Param;
  CONST CHAR8    *Payload;
} UI_KB_FOCUS;

typedef struct {
  INT32          X;
  INT32          Y;
  INT32          W;
  INT32          H;
  UI_HIT_ACTION  Action;
  CONST CHAR8    *Payload;
  INT32          Param;
} UI_HIT_RECT;

typedef struct {
  EFI_USB_IO_PROTOCOL  *UsbIo;
  UINT8                EndpointAddr;
  UINT16               MaxPacketSize;
  volatile BOOLEAN     StateChanged;
  volatile UINT8       Buttons;
  volatile UINT16      RawX;
  volatile UINT16      RawY;
  volatile INT32       WheelAccum;
} UI_USB_TABLET;

typedef struct {
  BOOLEAN                         Initialized;
  BOOLEAN                         UseGop;
  BOOLEAN                         DarkMode;
  BOOLEAN                         AutoApprove;
  EFI_GRAPHICS_OUTPUT_PROTOCOL    *Gop;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL   *BaseFb;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL   *Fb;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL   *PhysFb;
  UINT32                          Width;
  UINT32                          Height;
  UINT32                          PhysWidth;
  UINT32                          PhysHeight;
  UINT32                          ActiveGopMode;
  UINT32                          OrigGopMode;
  BOOLEAN                         HasOrigGopMode;
  INT32                           OrigConOutMode;
  BOOLEAN                         HasOrigConOutMode;
  UINT16                          *MapX0;
  UINT16                          *MapX1;
  UINT8                           *MapWx;
  BOOLEAN                         EdidValid;
  UINT32                          EdidNativeW;
  UINT32                          EdidNativeH;
  UINT32                          EdidPhysWcm;
  UINT32                          EdidPhysHcm;
  UINT32                          EdidAspect1000;
  UINT32                          PanelAspect1000;
  UINT32                          AspectOverride1000;
  UINT32                          ScaleOverridePct;
  UINT32                          EffectiveScalePct;
  UINT32                          AutoScalePct;
  INT32                           ModeOverride;
  CONST CHAR8                     *PanelArSource;
  UINT32                          ScaleMode;
  UI_FONT_PACK                    FontPack;
  UI_IME_STATE                    Ime;
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *ConInEx;
  AGENT_CONFIG                    Config;
  AGENT_TELEMETRY                 Telemetry;
  CHAR8                           StatusText[96];
  BOOLEAN                         IsBusy;
  EFI_TIME                        BusyStartTime;
  BOOLEAN                         BusyStartValid;
  UINT32                          BusyTickAccumMs;
  UINT32                          BusyElapsedSec;
  UINT32                          BusyLastRenderedSec;
  CHAR8                           ActiveTool[48];
  UI_MESSAGE                      Messages[UI_MAX_MESSAGES];
  UINTN                           MessageCount;
  INTN                            ScrollLinesFromBottom;
  INT32                           ExpandAnchorMsgIdx;
  CHAR8                           *History[UI_HISTORY_SIZE];
  UINTN                           HistoryCount;
  CHAR8                           CurrentInput[UI_INPUT_MAX];
  UINTN                           CurrentInputLen;
  UINTN                           CurrentCursorPos;
  UINTN                           InputViewOffset;
  INT32                           InputTextX;
  CHAR8                           QueuedPrompt[UI_INPUT_MAX];
  BOOLEAN                         HasQueuedPrompt;
  BOOLEAN                         QuitAfterBusy;

  // Native UEFI pointer state (USB Tablet + ConSplitter pointers + I2C Precision Touchpad)
  UI_USB_TABLET                   UsbTablet;
  EFI_SIMPLE_POINTER_PROTOCOL     *Mouse;
  EFI_HANDLE                      UsbWheelMouse;
  EFI_ABSOLUTE_POINTER_PROTOCOL   *AbsMouse;
  BOOLEAN                         HasMouse;
  INT32                           MouseX;
  INT32                           MouseY;
  UINT32                          LastMouseW;
  UINT32                          LastMouseH;
  BOOLEAN                         MixedContact;
  BOOLEAN                         IgnoreTouch;
  BOOLEAN                         UsbBtnDown;
  BOOLEAN                         AbsBtnDown;
  BOOLEAN                         RelBtnDown;
  BOOLEAN                         PadBtnDown;
  BOOLEAN                         PadSuppress;
  BOOLEAN                         UsbRightDown;
  BOOLEAN                         AbsRightDown;
  BOOLEAN                         RelRightDown;
  BOOLEAN                         PadRightPulse;
  BOOLEAN                         MouseDown;
  BOOLEAN                         PrevMouseDown;
  BOOLEAN                         RightDown;
  BOOLEAN                         PrevRightDown;
  BOOLEAN                         TouchpadNaturalScroll;
  BOOLEAN                         PadTriedAfterNet;
  EFI_EVENT                       PadTickTimer;
  volatile UINT32                 PadTickMs;
  INT64                           RelRemX;
  INT64                           RelRemY;
  CHAR8                           Clipboard[1024];
  BOOLEAN                         CtxMenuOpen;
  INT32                           CtxMenuX;
  INT32                           CtxMenuY;
  UINT8                           CtxMenuTarget;
  INT32                           CtxMenuMsgIdx;
  UINTN                           CtxMenuSel;
  INT32                           ImePopX;
  INT32                           ImePopY;
  INT32                           ImePopW;
  INT32                           ImePopH;
  INT32                           CompX;
  INT32                           CompY;
  INT32                           CompW;
  INT32                           CompH;
  UI_MSG_HIT                      MsgHits[64];
  UINTN                           MsgHitCount;

  // Clickable hit-test regions & hover state
  UI_HIT_RECT                     HitRects[UI_MAX_HIT_RECTS];
  UINTN                           HitCount;
  INTN                            HoveredIdx;
  BOOLEAN                         ModelPopupOpen;
  UINT8                           ModelPopupView;
  UINTN                           ModelPopupSel;
  UINTN                           ModelPopupPage;
  BOOLEAN                         DisplayPopupOpen;
  UINT8                           DisplayPopupView;
  UINTN                           DisplayPopupSel;
  UINTN                           DisplayPopupPage;
  INT32                           DispBtnX;
  INT32                           DispBtnW;
  UINTN                           ToolGridPage;
  BOOLEAN                         SidebarCollapsed;
  BOOLEAN                         SidebarToolsOpen;
  BOOLEAN                         SidebarSysOpen;
  BOOLEAN                         BrandMenuOpen;
  UINT8                           BrandMenuView;
  UINTN                           BrandMenuSel;
  UI_INFO_MODAL_KIND              InfoModalKind;
  UI_KB_FOCUS                     KbFocus;
  AGENT_SESSION_SLOT_INFO         Sessions[AGENT_SESSION_MAX_SLOTS];
  UINTN                           SessionCount;
  UINTN                           ActiveSessionSlot;
  CHAR8                           ActiveSessionTitle[80];
  INT32                           ModelBtnX;
  INT32                           ModelBtnY;
  INT32                           ModelBtnW;
  CHAR8                           SearchQuery[64];
  UINTN                           TabCycleIdx;
  CHAR8                           TabOrigPrefix[64];
  CHAR8                           TabLastCompleted[128];
  BOOLEAN                         SlashPopupDismissed;
  BOOLEAN                         SlashPopupNavigated;
  UINTN                           SlashPopupSel;
  UINTN                           SlashPopupScroll;
  EFI_EVENT                       BusyPumpTimer;
  volatile BOOLEAN                InRender;
  volatile BOOLEAN                InBusyTick;
  volatile BOOLEAN                CancelRequested;
} UI_STATE;

STATIC UI_STATE  mUi;

STATIC
INT32
GetSidebarWidth (
  VOID
  )
{
  if (mUi.SidebarCollapsed) {
    return 0;
  }

  return (mUi.Width >= 900U) ? UI_SIDEBAR_W_OPEN : 200;
}

STATIC
VOID
GetMainColumnBounds (
  OUT INT32  *OutColX,
  OUT INT32  *OutColW
  )
{
  INT32  AreaX = GetSidebarWidth ();
  INT32  AreaW = (INT32)mUi.Width - AreaX;
  INT32  ColW  = (AreaW - 48 > UI_CHAT_MAX_W) ? UI_CHAT_MAX_W : (AreaW - 48);

  if (ColW < 280) {
    ColW = 280;
  }

  if (ColW > AreaW - 16) {
    ColW = (AreaW > 16) ? (AreaW - 16) : AreaW;
  }

  *OutColX = AreaX + (AreaW - ColW) / 2;
  *OutColW = ColW;
}

STATIC
VOID
DrawGhostButton (
  IN OUT UI_CANVAS       *Canvas,
  IN     INT32           X,
  IN     INT32           Y,
  IN     INT32           W,
  IN     INT32           H,
  IN     CONST CHAR8     *Label,
  IN     BOOLEAN         Active,
  IN     BOOLEAN         Hovered,
  IN     CONST UI_THEME  *Theme
  )
{
  INT32            Tw;
  INT32            Tx;
  INT32            Ty;
  UI_FONT_FACE_ID  Face = Active ? UI_FONT_BOLD : UI_FONT_REGULAR;

  if (Hovered || Active) {
    UiFillRoundedRectAA (Canvas, X, Y, W, H, 6, Theme->BgHover);
  }

  Tw = UiMeasureTextRangePx (&mUi.FontPack, Face, Label, AsciiStrLen (Label));
  Tx = X + (W - Tw) / 2;
  if (Tx < X + 4) {
    Tx = X + 4;
  }

  Ty = Y + (H - 16) / 2;
  UiDrawText (
    Canvas,
    &mUi.FontPack,
    Face,
    Tx,
    Ty,
    Label,
    W - 6,
    (Hovered || Active) ? Theme->TextPrimary : Theme->TextSecondary
    );
}

typedef enum {
  CHEVRON_RIGHT = 0,
  CHEVRON_LEFT,
  CHEVRON_DOWN,
  CHEVRON_UP
} UI_CHEVRON_DIR;

STATIC
VOID
DrawChevron (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          Cx,
  IN     INT32                          Cy,
  IN     UI_CHEVRON_DIR                 Dir,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  INT32  I;

  if (Dir == CHEVRON_RIGHT) {
    for (I = 0; I <= 3; I++) {
      UiFillRect (Canvas, Cx - 2 + I, Cy - 3 + I, 2, 1, Color);
      UiFillRect (Canvas, Cx - 2 + I, Cy + 3 - I, 2, 1, Color);
    }
  } else if (Dir == CHEVRON_LEFT) {
    for (I = 0; I <= 3; I++) {
      UiFillRect (Canvas, Cx + 1 - I, Cy - 3 + I, 2, 1, Color);
      UiFillRect (Canvas, Cx + 1 - I, Cy + 3 - I, 2, 1, Color);
    }
  } else if (Dir == CHEVRON_DOWN) {
    for (I = 0; I <= 3; I++) {
      UiFillRect (Canvas, Cx - 3 + I, Cy - 2 + I, 1, 2, Color);
      UiFillRect (Canvas, Cx + 3 - I, Cy - 2 + I, 1, 2, Color);
    }
  } else {
    for (I = 0; I <= 3; I++) {
      UiFillRect (Canvas, Cx - 3 + I, Cy + 1 - I, 1, 2, Color);
      UiFillRect (Canvas, Cx + 3 - I, Cy + 1 - I, 1, 2, Color);
    }
  }
}

STATIC
VOID
DrawPromptIcon (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Cy,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  DrawChevron (Canvas, X + 4, Cy - 1, CHEVRON_RIGHT, Color);
  UiFillRect (Canvas, X + 9, Cy + 3, 6, 2, Color);
}

STATIC
VOID
DrawThinkIcon (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Cy,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  // Crisp 4-point AI sparkle (11x11) + small top-right accent (3x3)
  INT32  Cx = X + 6;
  INT32  Sy = Cy;

  // Center core
  UiFillRect (Canvas, Cx - 1, Sy - 1, 3, 3, Color);
  // Vertical rays
  UiFillRect (Canvas, Cx, Sy - 5, 1, 4, Color);
  UiFillRect (Canvas, Cx, Sy + 2, 1, 4, Color);
  // Horizontal rays
  UiFillRect (Canvas, Cx - 5, Sy, 4, 1, Color);
  UiFillRect (Canvas, Cx + 2, Sy, 4, 1, Color);
  // Soft inner diagonals for diamond flare
  UiFillRect (Canvas, Cx - 2, Sy - 2, 1, 1, Color);
  UiFillRect (Canvas, Cx + 2, Sy - 2, 1, 1, Color);
  UiFillRect (Canvas, Cx - 2, Sy + 2, 1, 1, Color);
  UiFillRect (Canvas, Cx + 2, Sy + 2, 1, 1, Color);
  // Secondary tiny sparkle at top-right
  UiFillRect (Canvas, X + 13, Cy - 5, 1, 3, Color);
  UiFillRect (Canvas, X + 12, Cy - 4, 3, 1, Color);
}

STATIC
VOID
DrawChevronButton (
  IN OUT UI_CANVAS       *Canvas,
  IN     INT32           X,
  IN     INT32           Y,
  IN     INT32           W,
  IN     INT32           H,
  IN     UI_CHEVRON_DIR  Dir,
  IN     BOOLEAN         Enabled,
  IN     BOOLEAN         Hovered,
  IN     BOOLEAN         GhostStyle,
  IN     CONST UI_THEME  *Theme
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fg;

  if (GhostStyle) {
    if (Enabled && Hovered) {
      UiFillRoundedRectAA (Canvas, X, Y, W, H, 6, Theme->BgHover);
    }

    Fg = Enabled ? (Hovered ? Theme->TextPrimary : Theme->TextSecondary) : Theme->BorderStrong;
  } else {
    UiFillRoundedRectAA (Canvas, X, Y, W, H, 6, (Enabled && Hovered) ? Theme->BgHover : Theme->BgPill);
    UiDrawRoundedBorderAA (Canvas, X, Y, W, H, 6, Theme->Border);
    Fg = Enabled ? (Hovered ? Theme->TextPrimary : Theme->TextSecondary) : Theme->BorderStrong;
  }

  DrawChevron (Canvas, X + (W / 2), Y + (H / 2), Dir, Fg);
}

STATIC
VOID
DrawCheckmark (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          Cx,
  IN     INT32                          Cy,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  INT32  I;

  for (I = 0; I <= 3; I++) {
    UiFillRect (Canvas, Cx - 4 + I, Cy + I, 2, 1, Color);
  }

  for (I = 1; I <= 6; I++) {
    UiFillRect (Canvas, Cx - 1 + I, Cy + 3 - I, 2, 1, Color);
  }
}

STATIC
BOOLEAN
IsKbFocusTarget (
  IN UI_HIT_ACTION  Action,
  IN INT32          Param,
  IN CONST CHAR8    *Payload OPTIONAL
  )
{
  if (!mUi.KbFocus.Active) {
    return FALSE;
  }

  return (mUi.KbFocus.Action == Action) &&
         (mUi.KbFocus.Param == Param) &&
         (mUi.KbFocus.Payload == Payload);
}

STATIC
BOOLEAN
IsFocusMatchRect (
  IN CONST UI_HIT_RECT  *R
  )
{
  if ((R == NULL) || !mUi.KbFocus.Active) {
    return FALSE;
  }

  return (R->Action == mUi.KbFocus.Action) &&
         (R->Param == mUi.KbFocus.Param) &&
         (R->Payload == mUi.KbFocus.Payload);
}

STATIC
UINT32
FocusSortKey (
  IN CONST UI_HIT_RECT  *R
  )
{
  if ((R == NULL) || (R->W <= 0) || (R->H <= 0)) {
    return 0xFFFFFFFFU;
  }

  switch (R->Action) {
    case HIT_CONFIRM_TOGGLE:
    case HIT_RO_TOGGLE:
    case HIT_MODEL_PICKER:
    case HIT_BTN_SEND:
    case HIT_BTN_STOP:
      return 1000U + (UINT32)((R->X > 0) ? R->X : 0);

    case HIT_WELCOME_PROMPT:
    case HIT_CARD_TOGGLE:
    case HIT_CARD_COPY:
      return 4000U + (UINT32)((R->Y > 0) ? (R->Y * 2) : 0) + (UINT32)((R->X > 0) ? (R->X / 64) : 0);

    case HIT_SIDEBAR_TOGGLE:
    case HIT_SCROLL_BOTTOM:
    case HIT_BTN_EXPORT:
    case HIT_BTN_CLEAR:
    case HIT_THEME_TOGGLE:
    case HIT_BTN_QUIT:
      return 8000U + (UINT32)((R->X > 0) ? R->X : 0);

    case HIT_BTN_NEW_SESSION:
    case HIT_SIDEBAR_TOOLS_TOGGLE:
    case HIT_TOOL_CHIP:
    case HIT_TOOL_PREV_PAGE:
    case HIT_TOOL_NEXT_PAGE:
    case HIT_SIDEBAR_SYS_TOGGLE:
    case HIT_BTN_RESUME_MODAL:
    case HIT_SESSION_ITEM:
    case HIT_BRAND_MENU:
      return 12000U + (UINT32)((R->Y > 0) ? (R->Y * 2) : 0) + (UINT32)((R->X > 0) ? (R->X / 32) : 0);

    case HIT_DISPLAY_PICKER:
    case HIT_IME_TOGGLE:
      return 16000U + (UINT32)((R->X > 0) ? R->X : 0);

    default:
      return 0xFFFFFFFFU;
  }
}

STATIC
INTN
FindFocusedHitRectIdx (
  VOID
  )
{
  INTN  Idx;

  if (!mUi.KbFocus.Active) {
    return -1;
  }

  for (Idx = (INTN)mUi.HitCount - 1; Idx >= 0; Idx--) {
    if (IsFocusMatchRect (&mUi.HitRects[Idx])) {
      return Idx;
    }
  }

  return -1;
}

STATIC
VOID
StepKeyboardFocus (
  IN INT32  Dir
  )
{
  UINTN   Order[UI_MAX_HIT_RECTS];
  UINT32  Keys[UI_MAX_HIT_RECTS];
  UINTN   Count = 0;
  UINTN   Idx;
  UINTN   J;
  INTN    CurPos = -1;
  INTN    Total;
  INTN    NextPos;

  for (Idx = 0; Idx < mUi.HitCount; Idx++) {
    UINT32  Key = FocusSortKey (&mUi.HitRects[Idx]);
    if (Key == 0xFFFFFFFFU) {
      continue;
    }

    Order[Count] = Idx;
    Keys[Count]  = Key;
    Count++;
  }

  if (Count == 0) {
    mUi.KbFocus.Active = FALSE;
    return;
  }

  for (Idx = 1; Idx < Count; Idx++) {
    UINTN   OrigIdx = Order[Idx];
    UINT32  OrigKey = Keys[Idx];
    J = Idx;
    while ((J > 0) && (Keys[J - 1] > OrigKey)) {
      Order[J] = Order[J - 1];
      Keys[J]  = Keys[J - 1];
      J--;
    }

    Order[J] = OrigIdx;
    Keys[J]  = OrigKey;
  }

  if (mUi.KbFocus.Active) {
    for (Idx = 0; Idx < Count; Idx++) {
      if (IsFocusMatchRect (&mUi.HitRects[Order[Idx]])) {
        CurPos = (INTN)Idx;
        break;
      }
    }
  }

  // Ring is: [-1 (input box), 0..Count-1 (controls)]
  Total   = (INTN)Count + 1;
  NextPos = (CurPos + 1) + Dir;
  while (NextPos < 0) {
    NextPos += Total;
  }

  NextPos %= Total;
  if (NextPos == 0) {
    mUi.KbFocus.Active  = FALSE;
    mUi.KbFocus.Action  = HIT_NONE;
    mUi.KbFocus.Param   = 0;
    mUi.KbFocus.Payload = NULL;
  } else {
    CONST UI_HIT_RECT  *Tgt = &mUi.HitRects[Order[NextPos - 1]];
    mUi.KbFocus.Active  = TRUE;
    mUi.KbFocus.Action  = Tgt->Action;
    mUi.KbFocus.Param   = Tgt->Param;
    mUi.KbFocus.Payload = Tgt->Payload;
  }
}

STATIC
VOID
RenderKbFocusRing (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  INTN               Idx;
  CONST UI_HIT_RECT  *R;

  if (!mUi.KbFocus.Active ||
      mUi.BrandMenuOpen ||
      mUi.ModelPopupOpen ||
      mUi.DisplayPopupOpen ||
      (mUi.InfoModalKind != UI_INFO_MODAL_NONE))
  {
    return;
  }

  Idx = FindFocusedHitRectIdx ();
  if (Idx < 0) {
    return;
  }

  R = &mUi.HitRects[Idx];
  UiDrawRoundedBorderAA (Canvas, R->X - 1, R->Y - 1, R->W + 2, R->H + 2, 7, Theme->Primary);
  UiDrawRoundedBorderAA (Canvas, R->X, R->Y, R->W, R->H, 6, Theme->Primary);
}

VOID
AgentUiSetDarkTheme (
  IN BOOLEAN  DarkMode
  )
{
  mUi.DarkMode = DarkMode;
}

BOOLEAN
AgentUiGetDarkTheme (
  VOID
  )
{
  return mUi.DarkMode;
}

BOOLEAN
AgentUiSetLanguage (
  IN CONST CHAR8  *LangCode
  )
{
  if (!AgentStrSetLanguage (LangCode)) {
    return FALSE;
  }

  AsciiSPrint (mUi.Config.Language, sizeof (mUi.Config.Language), "%a", AgentStrGetLanguage ());
  UiImeResetPreedit (&mUi.Ime);
  return TRUE;
}

CONST CHAR8 *
AgentUiGetLanguage (
  VOID
  )
{
  return AgentStrGetLanguage ();
}

VOID
AgentUiSetAutoApprove (
  IN BOOLEAN  AutoApprove
  )
{
  mUi.AutoApprove        = AutoApprove;
  mUi.Config.AutoApprove = AutoApprove;
}

BOOLEAN
AgentUiGetAutoApprove (
  VOID
  )
{
  return mUi.AutoApprove;
}

STATIC
UINTN
Utf8PrevCharPos (
  IN CONST CHAR8  *Buf,
  IN UINTN        Pos
  )
{
  if ((Buf == NULL) || (Pos == 0)) {
    return 0;
  }

  Pos--;
  while ((Pos > 0) && (((UINT8)Buf[Pos] & 0xC0U) == 0x80U)) {
    Pos--;
  }

  return Pos;
}

STATIC
UINTN
Utf8NextCharPos (
  IN CONST CHAR8  *Buf,
  IN UINTN        Len,
  IN UINTN        Pos
  )
{
  if ((Buf == NULL) || (Pos >= Len)) {
    return Len;
  }

  Pos++;
  while ((Pos < Len) && (((UINT8)Buf[Pos] & 0xC0U) == 0x80U)) {
    Pos++;
  }

  return Pos;
}

#define UI_SLASH_MAX_ITEMS    64
#define UI_SLASH_VISIBLE_ROWS 8

typedef struct {
  CONST CHAR8    *Cmd;
  EFI_STRING_ID  DescId;
} UI_SLASH_CMD;

typedef struct {
  CHAR8  InsertText[96];
  CHAR8  DisplayCmd[48];
  CHAR8  Desc[96];
} UI_SLASH_POPUP_ITEM;

STATIC CONST UI_SLASH_CMD  mSlashCmds[] = {
  { "/audit",     STRING_TOKEN (STR_CMD_AUDIT) },
  { "/auto",      STRING_TOKEN (STR_CMD_AUTO) },
  { "/clear",     STRING_TOKEN (STR_CMD_CLEAR) },
  { "/cc ",       STRING_TOKEN (STR_CMD_CC) },
  { "/compact",   STRING_TOKEN (STR_CMD_COMPACT) },
  { "/config",    STRING_TOKEN (STR_CMD_CONFIG) },
  { "/context",   STRING_TOKEN (STR_CMD_CONTEXT) },
  { "/continue",  STRING_TOKEN (STR_CMD_CONTINUE) },
  { "/crun ",     STRING_TOKEN (STR_CMD_CRUN) },
  { "/display",   STRING_TOKEN (STR_CMD_DISPLAY) },
  { "/efirun ",   STRING_TOKEN (STR_CMD_EFIRUN) },
  { "/exit",      STRING_TOKEN (STR_CMD_EXIT) },
  { "/export",    STRING_TOKEN (STR_CMD_EXPORT) },
  { "/find",      STRING_TOKEN (STR_CMD_FIND) },
  { "/help",      STRING_TOKEN (STR_CMD_HELP) },
  { "/lang",      STRING_TOKEN (STR_CMD_LANG) },
  { "/lua ",      STRING_TOKEN (STR_CMD_LUA) },
  { "/luafile ",  STRING_TOKEN (STR_CMD_LUAFILE) },
  { "/memory",    STRING_TOKEN (STR_CMD_MEMORY) },
  { "/model",     STRING_TOKEN (STR_CMD_MODEL) },
  { "/models",    STRING_TOKEN (STR_CMD_MODELS) },
  { "/net",       STRING_TOKEN (STR_CMD_NET) },
  { "/netdebug",  STRING_TOKEN (STR_CMD_NETDEBUG) },
  { "/new",       STRING_TOKEN (STR_CMD_NEW) },
  { "/plan",      STRING_TOKEN (STR_CMD_PLAN) },
  { "/policy",    STRING_TOKEN (STR_CMD_POLICY) },
  { "/prompt",    STRING_TOKEN (STR_CMD_PROMPT) },
  { "/quit",      STRING_TOKEN (STR_CMD_QUIT) },
  { "/raw",       STRING_TOKEN (STR_CMD_RAW) },
  { "/reasoning ",STRING_TOKEN (STR_CMD_REASONING) },
  { "/reconnect", STRING_TOKEN (STR_CMD_RECONNECT) },
  { "/resume",    STRING_TOKEN (STR_CMD_RESUME) },
  { "/retry",     STRING_TOKEN (STR_CMD_RETRY) },
  { "/ro",        STRING_TOKEN (STR_CMD_RO) },
  { "/rollback",  STRING_TOKEN (STR_CMD_ROLLBACK) },
  { "/rules",     STRING_TOKEN (STR_CMD_RULES) },
  { "/run ",      STRING_TOKEN (STR_CMD_RUN) },
  { "/save",      STRING_TOKEN (STR_CMD_SAVE) },
  { "/sessions",  STRING_TOKEN (STR_CMD_SESSIONS) },
  { "/status",    STRING_TOKEN (STR_CMD_STATUS) },
  { "/steps",     STRING_TOKEN (STR_CMD_STEPS) },
  { "/stream",    STRING_TOKEN (STR_CMD_STREAM) },
  { "/swaphttp",  STRING_TOKEN (STR_CMD_SWAPHTTP) },
  { "/swaptls",   STRING_TOKEN (STR_CMD_SWAPTLS) },
  { "/testapi",   STRING_TOKEN (STR_CMD_TESTAPI) },
  { "/theme",     STRING_TOKEN (STR_CMD_THEME) },
  { "/tools",     STRING_TOKEN (STR_CMD_TOOLS) },
  { "/undo",      STRING_TOKEN (STR_CMD_UNDO) }
};

STATIC UI_SLASH_POPUP_ITEM  mSlashPopupItems[UI_SLASH_MAX_ITEMS];

STATIC
VOID
ResetSlashPopupState (
  VOID
  )
{
  mUi.SlashPopupDismissed = FALSE;
  mUi.SlashPopupNavigated = FALSE;
  mUi.SlashPopupSel       = 0;
  mUi.SlashPopupScroll    = 0;
}

STATIC
UINTN
CollectSlashPopupItems (
  IN  CONST CHAR8          *Input,
  OUT UI_SLASH_POPUP_ITEM  *Items,
  IN  UINTN                MaxItems
  )
{
  UINTN        Count = 0;
  UINTN        Idx;
  UINTN        InputLen;
  CONST CHAR8  *Space;

  if ((Input == NULL) || (Input[0] != '/') || (Items == NULL) || (MaxItems == 0)) {
    return 0;
  }

  InputLen = AsciiStrLen (Input);
  if (AgentAsciiStrniCmp (Input, "/run ", 5) == 0) {
    CONST CHAR8  *Tp = Input + 5;
    if (AsciiStrStr (Tp, " ") != NULL) {
      return 0;
    }

    for (Idx = 0; (Idx < AgentToolsCount ()) && (Count < MaxItems); Idx++) {
      CONST AGENT_TOOL_DEF  *Td = AgentToolsGet (Idx);
      if ((Td != NULL) && (AgentAsciiStrniCmp (Td->Name, Tp, AsciiStrLen (Tp)) == 0)) {
        AsciiSPrint (Items[Count].InsertText, sizeof (Items[Count].InsertText), "/run %a", Td->Name);
        AsciiSPrint (Items[Count].DisplayCmd, sizeof (Items[Count].DisplayCmd), "%a", Td->Name);
        AsciiSPrint (Items[Count].Desc, sizeof (Items[Count].Desc), "%a", (Td->Description != NULL) ? Td->Description : "");
        Count++;
      }
    }

    return Count;
  }

  if (AgentAsciiStrniCmp (Input, "/model ", 7) == 0) {
    CONST CHAR8  *Mp = Input + 7;
    if (AsciiStrStr (Mp, " ") != NULL) {
      return 0;
    }

    for (Idx = 0; (Idx < mUi.Config.ModelCount) && (Count < MaxItems); Idx++) {
      if (AgentAsciiStrniCmp (mUi.Config.Models[Idx].Model, Mp, AsciiStrLen (Mp)) == 0) {
        AsciiSPrint (Items[Count].InsertText, sizeof (Items[Count].InsertText), "/model %a", mUi.Config.Models[Idx].Model);
        AsciiSPrint (Items[Count].DisplayCmd, sizeof (Items[Count].DisplayCmd), "%a", mUi.Config.Models[Idx].Model);
        AsciiSPrint (Items[Count].Desc, sizeof (Items[Count].Desc), "%a", mUi.Config.Models[Idx].Provider);
        Count++;
      }
    }

    return Count;
  }

  Space = AsciiStrStr (Input, " ");
  if (Space != NULL) {
    return 0;
  }

  for (Idx = 0; (Idx < (sizeof (mSlashCmds) / sizeof (mSlashCmds[0]))) && (Count < MaxItems); Idx++) {
    if (AgentAsciiStrniCmp (mSlashCmds[Idx].Cmd, Input, InputLen) == 0) {
      AsciiSPrint (Items[Count].InsertText, sizeof (Items[Count].InsertText), "%a", mSlashCmds[Idx].Cmd);
      AsciiSPrint (Items[Count].DisplayCmd, sizeof (Items[Count].DisplayCmd), "%a", mSlashCmds[Idx].Cmd);
      AsciiSPrint (Items[Count].Desc, sizeof (Items[Count].Desc), "%a", AgentStr (mSlashCmds[Idx].DescId));
      Count++;
    }
  }

  return Count;
}

STATIC
VOID
InputReset (
  VOID
  )
{
  mUi.CurrentInput[0]  = '\0';
  mUi.CurrentInputLen  = 0;
  mUi.CurrentCursorPos = 0;
  mUi.InputViewOffset  = 0;
  ResetSlashPopupState ();
}

STATIC
VOID
InputSetText (
  IN CONST CHAR8  *Text
  )
{
  if (Text == NULL) {
    InputReset ();
    return;
  }

  AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "%a", Text);
  mUi.CurrentInputLen  = AsciiStrLen (mUi.CurrentInput);
  mUi.CurrentCursorPos = mUi.CurrentInputLen;
  mUi.InputViewOffset  = 0;
  ResetSlashPopupState ();
}

STATIC
BOOLEAN
InputInsertBytesAtCursor (
  IN CONST CHAR8  *Bytes,
  IN UINTN        Count
  )
{
  UINTN  Pos;
  UINTN  Tail;

  if ((Bytes == NULL) || (Count == 0) || (mUi.CurrentInputLen + Count >= sizeof (mUi.CurrentInput))) {
    return FALSE;
  }

  Pos  = (mUi.CurrentCursorPos <= mUi.CurrentInputLen) ? mUi.CurrentCursorPos : mUi.CurrentInputLen;
  Tail = mUi.CurrentInputLen - Pos;
  if (Tail > 0) {
    CopyMem (mUi.CurrentInput + Pos + Count, mUi.CurrentInput + Pos, Tail);
  }

  CopyMem (mUi.CurrentInput + Pos, Bytes, Count);
  mUi.CurrentInputLen                  += Count;
  mUi.CurrentCursorPos                  = Pos + Count;
  mUi.CurrentInput[mUi.CurrentInputLen] = '\0';
  ResetSlashPopupState ();
  return TRUE;
}

STATIC
BOOLEAN
InputBackspaceAtCursor (
  VOID
  )
{
  UINTN  Start;
  UINTN  DelLen;
  UINTN  Tail;

  if ((mUi.CurrentInputLen == 0) || (mUi.CurrentCursorPos == 0)) {
    return FALSE;
  }

  if (mUi.CurrentCursorPos > mUi.CurrentInputLen) {
    mUi.CurrentCursorPos = mUi.CurrentInputLen;
  }

  Start  = Utf8PrevCharPos (mUi.CurrentInput, mUi.CurrentCursorPos);
  DelLen = mUi.CurrentCursorPos - Start;
  Tail   = mUi.CurrentInputLen - mUi.CurrentCursorPos;
  if (Tail > 0) {
    CopyMem (mUi.CurrentInput + Start, mUi.CurrentInput + mUi.CurrentCursorPos, Tail);
  }

  mUi.CurrentInputLen                  -= DelLen;
  mUi.CurrentCursorPos                  = Start;
  mUi.CurrentInput[mUi.CurrentInputLen] = '\0';
  ResetSlashPopupState ();
  return TRUE;
}

STATIC
BOOLEAN
InputDeleteAtCursor (
  VOID
  )
{
  UINTN  EndPos;
  UINTN  DelLen;
  UINTN  Tail;

  if ((mUi.CurrentInputLen == 0) || (mUi.CurrentCursorPos >= mUi.CurrentInputLen)) {
    return FALSE;
  }

  EndPos = Utf8NextCharPos (mUi.CurrentInput, mUi.CurrentInputLen, mUi.CurrentCursorPos);
  DelLen = EndPos - mUi.CurrentCursorPos;
  Tail   = mUi.CurrentInputLen - EndPos;
  if (Tail > 0) {
    CopyMem (mUi.CurrentInput + mUi.CurrentCursorPos, mUi.CurrentInput + EndPos, Tail);
  }

  mUi.CurrentInputLen                  -= DelLen;
  mUi.CurrentInput[mUi.CurrentInputLen] = '\0';
  ResetSlashPopupState ();
  return TRUE;
}

STATIC
CONST UI_THEME *
CurrentTheme (
  VOID
  )
{
  return UiGetTheme (mUi.DarkMode);
}

STATIC
VOID
RegisterHitRectParam (
  IN INT32          X,
  IN INT32          Y,
  IN INT32          W,
  IN INT32          H,
  IN UI_HIT_ACTION  Action,
  IN CONST CHAR8    *Payload OPTIONAL,
  IN INT32          Param
  )
{
  if ((mUi.HitCount >= UI_MAX_HIT_RECTS) || (W <= 0) || (H <= 0)) {
    return;
  }

  mUi.HitRects[mUi.HitCount].X       = X;
  mUi.HitRects[mUi.HitCount].Y       = Y;
  mUi.HitRects[mUi.HitCount].W       = W;
  mUi.HitRects[mUi.HitCount].H       = H;
  mUi.HitRects[mUi.HitCount].Action  = Action;
  mUi.HitRects[mUi.HitCount].Payload = Payload;
  mUi.HitRects[mUi.HitCount].Param   = Param;
  mUi.HitCount++;
}

STATIC
VOID
RegisterHitRect (
  IN INT32          X,
  IN INT32          Y,
  IN INT32          W,
  IN INT32          H,
  IN UI_HIT_ACTION  Action,
  IN CONST CHAR8    *Payload OPTIONAL
  )
{
  RegisterHitRectParam (X, Y, W, H, Action, Payload, 0);
}

STATIC
INTN
FindHitRectAt (
  IN INT32  X,
  IN INT32  Y
  )
{
  INTN  Idx;

  for (Idx = (INTN)mUi.HitCount - 1; Idx >= 0; Idx--) {
    UI_HIT_RECT  *R = &mUi.HitRects[Idx];
    if ((X >= R->X) && (X < R->X + R->W) && (Y >= R->Y) && (Y < R->Y + R->H)) {
      return Idx;
    }
  }

  return -1;
}

STATIC
BOOLEAN
IsHoveredRect (
  IN INT32          X,
  IN INT32          Y,
  IN INT32          W,
  IN INT32          H,
  IN UI_HIT_ACTION  Action,
  IN CONST CHAR8    *Payload OPTIONAL
  )
{
  if (!mUi.HasMouse) {
    return FALSE;
  }

  if ((mUi.MouseX >= X) && (mUi.MouseX < X + W) && (mUi.MouseY >= Y) && (mUi.MouseY < Y + H)) {
    (VOID)Action;
    (VOID)Payload;
    return TRUE;
  }

  return FALSE;
}

STATIC
EFI_STATUS
EFIAPI
OnUsbTabletInterrupt (
  IN VOID    *Data,
  IN UINTN   DataLength,
  IN VOID    *Context,
  IN UINT32  Result
  )
{
  UI_USB_TABLET  *Tab = (UI_USB_TABLET *)Context;
  CONST UINT8    *B;

  if ((Tab == NULL) || (Result != EFI_USB_NOERROR) || (Data == NULL) || (DataLength < 5)) {
    return EFI_SUCCESS;
  }

  B                = (CONST UINT8 *)Data;
  Tab->Buttons     = B[0];
  Tab->RawX        = (UINT16)(B[1] | ((UINT16)B[2] << 8));
  Tab->RawY        = (UINT16)(B[3] | ((UINT16)B[4] << 8));
  if (DataLength >= 6) {
    Tab->WheelAccum += (INT8)B[5];
  }

  Tab->StateChanged = TRUE;
  return EFI_SUCCESS;
}

STATIC
VOID
ConnectUsbHostControllers (
  VOID
  )
{
  EFI_HANDLE  *PciHandles = NULL;
  UINTN       PciCount    = 0;
  UINTN       Idx;

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &PciCount, &PciHandles)) &&
      (PciHandles != NULL))
  {
    for (Idx = 0; Idx < PciCount; Idx++) {
      EFI_PCI_IO_PROTOCOL  *PciIo = NULL;
      UINT8                ClassCode[3];
      if (!EFI_ERROR (gBS->HandleProtocol (PciHandles[Idx], &gEfiPciIoProtocolGuid, (VOID **)&PciIo)) &&
          (PciIo != NULL) &&
          !EFI_ERROR (PciIo->Pci.Read (PciIo, EfiPciIoWidthUint8, 0x09, 3, ClassCode)))
      {
        // Class 0x0C = Serial Bus, SubClass 0x03 = USB Controller
        if ((ClassCode[2] == 0x0C) && (ClassCode[1] == 0x03)) {
          gBS->ConnectController (PciHandles[Idx], NULL, NULL, TRUE);
        }
      }
    }

    FreePool (PciHandles);
  }
}

STATIC
VOID
InitUsbTabletPointer (
  VOID
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *UsbHandles = NULL;
  UINTN       UsbCount    = 0;
  UINTN       Idx;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &UsbCount, &UsbHandles);
  if (EFI_ERROR (Status) || (UsbCount == 0)) {
    if (UsbHandles != NULL) {
      FreePool (UsbHandles);
      UsbHandles = NULL;
    }

    ConnectUsbHostControllers ();
    gBS->Stall (50000);
    UsbCount = 0;
    Status   = gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &UsbCount, &UsbHandles);
  }

  if (EFI_ERROR (Status) || (UsbHandles == NULL)) {
    return;
  }

  for (Idx = 0; Idx < UsbCount; Idx++) {
    EFI_USB_IO_PROTOCOL           *UsbIo = NULL;
    EFI_USB_DEVICE_DESCRIPTOR     DevDesc;
    EFI_USB_INTERFACE_DESCRIPTOR  IfDesc;
    BOOLEAN                       IsQemuTablet;
    UINT8                         EpIdx;

    if (EFI_ERROR (gBS->HandleProtocol (UsbHandles[Idx], &gEfiUsbIoProtocolGuid, (VOID **)&UsbIo)) || (UsbIo == NULL)) {
      continue;
    }

    ZeroMem (&DevDesc, sizeof (DevDesc));
    ZeroMem (&IfDesc, sizeof (IfDesc));
    if (EFI_ERROR (UsbIo->UsbGetDeviceDescriptor (UsbIo, &DevDesc)) ||
        EFI_ERROR (UsbIo->UsbGetInterfaceDescriptor (UsbIo, &IfDesc)))
    {
      continue;
    }

    // Match strictly QEMU usb-tablet (VID 0x0627, PID 0x0001, HID class 0x03)
    // so real laptop USB HID devices are never hijacked.
    IsQemuTablet = (DevDesc.IdVendor == 0x0627) && (DevDesc.IdProduct == 0x0001) && (IfDesc.InterfaceClass == 0x03);
    if (!IsQemuTablet) {
      continue;
    }

    for (EpIdx = 0; EpIdx < IfDesc.NumEndpoints; EpIdx++) {
      EFI_USB_ENDPOINT_DESCRIPTOR  EpDesc;
      if (EFI_ERROR (UsbIo->UsbGetEndpointDescriptor (UsbIo, EpIdx, &EpDesc))) {
        continue;
      }

      if (((EpDesc.Attributes & 0x03) == USB_ENDPOINT_INTERRUPT) &&
          ((EpDesc.EndpointAddress & USB_ENDPOINT_DIR_IN) != 0))
      {
        UINTN  Interval = (UINTN)EpDesc.Interval;
        if (Interval < 1) {
          Interval = 4;
        } else if (Interval > 16) {
          Interval = 16;
        }

        ZeroMem (&mUi.UsbTablet, sizeof (mUi.UsbTablet));
        mUi.UsbTablet.UsbIo         = UsbIo;
        mUi.UsbTablet.EndpointAddr  = EpDesc.EndpointAddress;
        mUi.UsbTablet.MaxPacketSize = EpDesc.MaxPacketSize;

        Status = UsbIo->UsbAsyncInterruptTransfer (
                          UsbIo,
                          EpDesc.EndpointAddress,
                          TRUE,
                          Interval,
                          EpDesc.MaxPacketSize,
                          OnUsbTabletInterrupt,
                          &mUi.UsbTablet
                          );
        if (!EFI_ERROR (Status)) {
          DEBUG ((
            DEBUG_INFO,
            "UefiAiAgent: Bound USB tablet VID=%04x PID=%04x EP=%02x MaxPkt=%u\n",
            DevDesc.IdVendor,
            DevDesc.IdProduct,
            EpDesc.EndpointAddress,
            EpDesc.MaxPacketSize
            ));
          FreePool (UsbHandles);
          return;
        }

        mUi.UsbTablet.UsbIo = NULL;
      }
    }
  }

  FreePool (UsbHandles);
}

STATIC
VOID
CopyUtf8Safe (
  OUT CHAR8        *Dst,
  IN  UINTN        DstSize,
  IN  CONST CHAR8  *Src
  )
{
  UINTN  Len;

  if ((Dst == NULL) || (DstSize == 0)) {
    return;
  }

  if (Src == NULL) {
    Dst[0] = '\0';
    return;
  }

  Len = AsciiStrLen (Src);
  if (Len >= DstSize) {
    Len = DstSize - 1;
    while ((Len > 0) && (((UINT8)Src[Len] & 0xC0U) == 0x80U)) {
      Len--;
    }
  }

  if (Len > 0) {
    CopyMem (Dst, Src, Len);
  }

  Dst[Len] = '\0';
}

STATIC
INT32
MoveAxisSmooth (
  IN     INT32   Position,
  IN     INT32   Delta,
  IN     UINT64  Resolution,
  IN     INT32   Width,
  IN     INT32   Limit,
  IN OUT INT64   *Remainder
  )
{
  INT64  Scale;
  INT64  Total;
  INT64  Next;

  Scale = ((Resolution == 0) || (Resolution > 0xFFFFFFFFULL)) ? (INT64)Width : ((INT64)Resolution * 100);
  if (Scale < (INT64)Width) {
    Scale = (INT64)Width;
  }

  Total = *Remainder + (INT64)Delta * (INT64)Width;
  Next  = (INT64)Position + DivS64x64Remainder (Total, Scale, Remainder);
  if ((Next <= 0) && (Total < 0)) {
    *Remainder = 0;
    return 0;
  }

  if ((Next >= (INT64)(Limit - 1)) && (Total > 0)) {
    *Remainder = 0;
    return Limit - 1;
  }

  return (INT32)Next;
}

STATIC
VOID
EFIAPI
OnPadTickTimer (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
  mUi.PadTickMs += 10U;
}

STATIC
VOID
StartPadTickTimerIfNeeded (
  VOID
  )
{
  if (!PadActive ()) {
    return;
  }

  if (mUi.PadTickTimer == NULL) {
    if (EFI_ERROR (gBS->CreateEvent (
                          EVT_TIMER | EVT_NOTIFY_SIGNAL,
                          TPL_CALLBACK,
                          OnPadTickTimer,
                          NULL,
                          &mUi.PadTickTimer
                          )))
    {
      mUi.PadTickTimer = NULL;
      return;
    }
  }

  gBS->SetTimer (mUi.PadTickTimer, TimerPeriodic, 100000); // 10ms
}

STATIC
EFI_HANDLE
FindUsbWheelMouse (
  VOID
  )
{
  EFI_HANDLE                   *Handles = NULL;
  EFI_HANDLE                   Result   = NULL;
  UINTN                        Count    = 0;
  UINTN                        Idx;
  EFI_USB_IO_PROTOCOL          *Usb;
  EFI_SIMPLE_POINTER_PROTOCOL  *Pointer;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimplePointerProtocolGuid, NULL, &Count, &Handles)) ||
      (Handles == NULL))
  {
    return NULL;
  }

  for (Idx = 0; Idx < Count; Idx++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiUsbIoProtocolGuid, (VOID **)&Usb))) {
      continue;
    }

    if ((Result != NULL) ||
        EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimplePointerProtocolGuid, (VOID **)&Pointer)) ||
        (Pointer == NULL) ||
        (Pointer->Mode == NULL) ||
        (Pointer->Mode->ResolutionZ != 0))
    {
      Result = NULL;
      break;
    }

    Result = Handles[Idx];
  }

  FreePool (Handles);
  return Result;
}

STATIC
VOID
BindConsolePointers (
  VOID
  )
{
  EFI_SIMPLE_POINTER_PROTOCOL    *Rel     = NULL;
  EFI_ABSOLUTE_POINTER_PROTOCOL  *Abs     = NULL;
  EFI_HANDLE                     *Handles = NULL;
  UINTN                          Count    = 0;
  UINTN                          Idx;

  // Bind SimplePointer from ConSplitter (gST->ConsoleInHandle) first so an
  // unlinked OEM I2C touchpad driver is never double-polled while in Mode 3.
  if ((gST->ConsoleInHandle != NULL) &&
      !EFI_ERROR (gBS->HandleProtocol (gST->ConsoleInHandle, &gEfiSimplePointerProtocolGuid, (VOID **)&Rel)) &&
      (Rel != NULL) &&
      (Rel->Mode != NULL))
  {
    mUi.Mouse = Rel;
  } else if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimplePointerProtocolGuid, NULL, &Count, &Handles)) &&
             (Handles != NULL))
  {
    mUi.Mouse = NULL;
    for (Idx = 0; Idx < Count; Idx++) {
      if (PadOwnsHandle (Handles[Idx])) {
        continue;
      }

      if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimplePointerProtocolGuid, (VOID **)&Rel)) &&
          (Rel != NULL) &&
          (Rel->Mode != NULL))
      {
        mUi.Mouse = Rel;
        break;
      }
    }

    FreePool (Handles);
  } else {
    mUi.Mouse = NULL;
  }

  // Bind AbsolutePointer from ConSplitter first; fallback excludes handles owned by PadPoll().
  Handles = NULL;
  Count   = 0;
  if ((gST->ConsoleInHandle != NULL) &&
      !EFI_ERROR (gBS->HandleProtocol (gST->ConsoleInHandle, &gEfiAbsolutePointerProtocolGuid, (VOID **)&Abs)) &&
      (Abs != NULL) &&
      (Abs->Mode != NULL))
  {
    mUi.AbsMouse = Abs;
  } else if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiAbsolutePointerProtocolGuid, NULL, &Count, &Handles)) &&
             (Handles != NULL))
  {
    mUi.AbsMouse = NULL;
    for (Idx = 0; Idx < Count; Idx++) {
      if (PadOwnsHandle (Handles[Idx])) {
        continue;
      }

      if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiAbsolutePointerProtocolGuid, (VOID **)&Abs)) &&
          (Abs != NULL) &&
          (Abs->Mode != NULL))
      {
        mUi.AbsMouse = Abs;
        break;
      }
    }

    FreePool (Handles);
  } else {
    mUi.AbsMouse = NULL;
  }

  mUi.UsbWheelMouse = FindUsbWheelMouse ();
}

STATIC
VOID
ResetPointerStates (
  VOID
  )
{
  mUi.UsbBtnDown    = FALSE;
  mUi.AbsBtnDown    = FALSE;
  mUi.RelBtnDown    = FALSE;
  mUi.PadBtnDown    = FALSE;
  mUi.PadSuppress   = FALSE;
  mUi.UsbRightDown  = FALSE;
  mUi.AbsRightDown  = FALSE;
  mUi.RelRightDown  = FALSE;
  mUi.PadRightPulse = FALSE;
  mUi.MixedContact  = FALSE;
  mUi.IgnoreTouch   = FALSE;
  mUi.MouseDown     = FALSE;
  mUi.PrevMouseDown = FALSE;
  mUi.RightDown     = FALSE;
  mUi.PrevRightDown = FALSE;
  mUi.RelRemX       = 0;
  mUi.RelRemY       = 0;
}

STATIC
VOID
InitPointers (
  VOID
  )
{
  PAD_CONFIG  PadCfg;

  mUi.Mouse         = NULL;
  mUi.AbsMouse      = NULL;
  mUi.UsbWheelMouse = NULL;
  mUi.HasMouse      = FALSE;
  ResetPointerStates ();

  // 1. Bind native USB tablet (strictly QEMU usb-tablet).
  InitUsbTabletPointer ();

  // 2. Bind ConSplitter SimplePointer / AbsolutePointer / single USB wheel mouse (no Reset()).
  BindConsolePointers ();

  // 3. Probe ACPI TPD0/GNVS I2C precision touchpad (safe no-op if absent).
  ZeroMem (&PadCfg, sizeof (PadCfg));
  PointerAcpiDetect (&PadCfg);
  PadStart (&PadCfg);
  if (PadBindingsChanged ()) {
    BindConsolePointers ();
  }

  StartPadTickTimerIfNeeded ();

  mUi.LastMouseW = mUi.Width;
  mUi.LastMouseH = mUi.Height;
  mUi.HasMouse   = (mUi.UsbTablet.UsbIo != NULL) || (mUi.Mouse != NULL) || (mUi.AbsMouse != NULL) || PadActive ();
  if (mUi.HasMouse && (mUi.MouseX == 0) && (mUi.MouseY == 0)) {
    mUi.MouseX = (INT32)(mUi.Width / 2);
    mUi.MouseY = (INT32)(mUi.Height / 2);
  }

  DEBUG ((
    DEBUG_INFO,
    "UefiAiAgent: Pointer init UsbTablet=%d ConMouse=%d ConAbs=%d UsbWheel=%d Pad=%d Direct=%d HasMouse=%d\n",
    (mUi.UsbTablet.UsbIo != NULL) ? 1 : 0,
    (mUi.Mouse != NULL) ? 1 : 0,
    (mUi.AbsMouse != NULL) ? 1 : 0,
    (mUi.UsbWheelMouse != NULL) ? 1 : 0,
    PadActive () ? 1 : 0,
    PadIsDirect () ? 1 : 0,
    mUi.HasMouse ? 1 : 0
    ));
}

STATIC
VOID
PollPointers (
  IN  BOOLEAN  AllowI2cPad,
  OUT BOOLEAN  *OutMoved,
  OUT BOOLEAN  *OutLeftClick,
  OUT BOOLEAN  *OutRightClick,
  OUT INT32    *OutWheelSteps
  )
{
  EFI_SIMPLE_POINTER_PROTOCOL  *Pointer;
  EFI_SIMPLE_POINTER_STATE     RelState;
  EFI_STATUS                   St;
  BOOLEAN                      Relative;
  BOOLEAN                      AnyMoved = FALSE;
  BOOLEAN                      RawLeft;
  BOOLEAN                      CurDown;
  BOOLEAN                      CurRight;
  INT32                        Wheel = 0;

  *OutMoved      = FALSE;
  *OutLeftClick  = FALSE;
  *OutRightClick = FALSE;
  *OutWheelSteps = 0;

  if (!mUi.HasMouse) {
    return;
  }

  if ((mUi.Width > 0) && (mUi.Height > 0) &&
      ((mUi.Width != mUi.LastMouseW) || (mUi.Height != mUi.LastMouseH)))
  {
    if ((mUi.LastMouseW > 0) && (mUi.LastMouseH > 0)) {
      mUi.MouseX = (INT32)(((INT64)mUi.MouseX * (INT64)mUi.Width) / (INT64)mUi.LastMouseW);
      mUi.MouseY = (INT32)(((INT64)mUi.MouseY * (INT64)mUi.Height) / (INT64)mUi.LastMouseH);
    }

    if (mUi.MouseX < 0) mUi.MouseX = 0;
    if (mUi.MouseX >= (INT32)mUi.Width) mUi.MouseX = (INT32)mUi.Width - 1;
    if (mUi.MouseY < 0) mUi.MouseY = 0;
    if (mUi.MouseY >= (INT32)mUi.Height) mUi.MouseY = (INT32)mUi.Height - 1;
    mUi.RelRemX    = 0;
    mUi.RelRemY    = 0;
    mUi.LastMouseW = mUi.Width;
    mUi.LastMouseH = mUi.Height;
  }

  if (PadBindingsChanged ()) {
    BindConsolePointers ();
    ResetPointerStates ();
  }

  if (mUi.UsbTablet.UsbIo != NULL) {
    EFI_TPL  OldTpl  = gBS->RaiseTPL (TPL_NOTIFY);
    BOOLEAN  Changed = mUi.UsbTablet.StateChanged;
    UINT8    Btns    = mUi.UsbTablet.Buttons;
    UINT16   RawX    = mUi.UsbTablet.RawX;
    UINT16   RawY    = mUi.UsbTablet.RawY;
    INT32    WhDelta = mUi.UsbTablet.WheelAccum;

    if (Changed) {
      mUi.UsbTablet.StateChanged = FALSE;
      mUi.UsbTablet.WheelAccum   = 0;
    }

    gBS->RestoreTPL (OldTpl);

    if (Changed) {
      INT32  NewX = (INT32)DivU64x32 (MultU64x32 ((UINT64)RawX, mUi.Width - 1), 32767U);
      INT32  NewY = (INT32)DivU64x32 (MultU64x32 ((UINT64)RawY, mUi.Height - 1), 32767U);

      if (NewX < 0) NewX = 0;
      if (NewX >= (INT32)mUi.Width) NewX = (INT32)mUi.Width - 1;
      if (NewY < 0) NewY = 0;
      if (NewY >= (INT32)mUi.Height) NewY = (INT32)mUi.Height - 1;

      if ((NewX != mUi.MouseX) || (NewY != mUi.MouseY)) {
        mUi.MouseX = NewX;
        mUi.MouseY = NewY;
        AnyMoved   = TRUE;
      }

      if (WhDelta != 0) {
        Wheel += (WhDelta * 3);
      }

      mUi.UsbBtnDown   = ((Btns & 0x01) != 0);
      mUi.UsbRightDown = ((Btns & 0x02) != 0);
    }
  }

  // Poll single USB wheel mouse first, falling back to ConSplitter SimplePointer.
  ZeroMem (&RelState, sizeof (RelState));
  Pointer = mUi.Mouse;
  if ((mUi.UsbWheelMouse != NULL) &&
      EFI_ERROR (gBS->HandleProtocol (mUi.UsbWheelMouse, &gEfiSimplePointerProtocolGuid, (VOID **)&Pointer)))
  {
    mUi.UsbWheelMouse = NULL;
    Pointer           = mUi.Mouse;
    mUi.RelBtnDown    = FALSE;
    mUi.RelRightDown  = FALSE;
    mUi.MouseDown     = FALSE;
  }

  St = (Pointer != NULL) ? Pointer->GetState (Pointer, &RelState) : EFI_NOT_READY;
  if ((St != EFI_SUCCESS) && (mUi.Mouse != NULL) && (Pointer != mUi.Mouse)) {
    Pointer = mUi.Mouse;
    St      = Pointer->GetState (Pointer, &RelState);
  }

  Relative = (St == EFI_SUCCESS);
  if (Relative) {
    INT32  NewX;
    INT32  NewY;

    mUi.RelBtnDown   = RelState.LeftButton ? TRUE : FALSE;
    mUi.RelRightDown = RelState.RightButton ? TRUE : FALSE;
    NewX             = MoveAxisSmooth (
                         mUi.MouseX,
                         RelState.RelativeMovementX,
                         (Pointer->Mode != NULL) ? Pointer->Mode->ResolutionX : 0,
                         (INT32)mUi.Width,
                         (INT32)mUi.Width,
                         &mUi.RelRemX
                         );
    NewY             = MoveAxisSmooth (
                         mUi.MouseY,
                         RelState.RelativeMovementY,
                         (Pointer->Mode != NULL) ? Pointer->Mode->ResolutionY : 0,
                         (INT32)mUi.Width,
                         (INT32)mUi.Height,
                         &mUi.RelRemY
                         );
    if ((NewX != mUi.MouseX) || (NewY != mUi.MouseY)) {
      mUi.MouseX = NewX;
      mUi.MouseY = NewY;
      AnyMoved   = TRUE;
    }

    if (RelState.RelativeMovementZ != 0) {
      Wheel += (RelState.RelativeMovementZ > 0) ? 3 : -3;
    }
  } else if (St != EFI_NOT_READY) {
    mUi.RelBtnDown   = FALSE;
    mUi.RelRightDown = FALSE;
  }

  // Hybrid pads can report motion and secondary clicks on separate protocols.
  if (mUi.AbsMouse != NULL) {
    EFI_ABSOLUTE_POINTER_STATE  AbsState;
    EFI_ABSOLUTE_POINTER_MODE   *Mode = mUi.AbsMouse->Mode;
    St = mUi.AbsMouse->GetState (mUi.AbsMouse, &AbsState);
    if (St == EFI_SUCCESS) {
      mUi.AbsBtnDown   = ((AbsState.ActiveButtons & EFI_ABSP_TouchActive) != 0);
      mUi.AbsRightDown = ((AbsState.ActiveButtons & EFI_ABS_AltActive) != 0);
      if (Relative && mUi.AbsRightDown) {
        mUi.MixedContact = TRUE;
      }

      if ((!Relative || mUi.AbsBtnDown) && !mUi.MixedContact && !PadIsDirect () &&
          (Mode != NULL) &&
          (Mode->AbsoluteMaxX > Mode->AbsoluteMinX) &&
          (Mode->AbsoluteMaxY > Mode->AbsoluteMinY) &&
          (AbsState.CurrentX >= Mode->AbsoluteMinX) && (AbsState.CurrentX <= Mode->AbsoluteMaxX) &&
          (AbsState.CurrentY >= Mode->AbsoluteMinY) && (AbsState.CurrentY <= Mode->AbsoluteMaxY))
      {
        INT32  NewX = (INT32)(((AbsState.CurrentX - Mode->AbsoluteMinX) * (UINT64)(mUi.Width - 1)) /
                              (Mode->AbsoluteMaxX - Mode->AbsoluteMinX));
        INT32  NewY = (INT32)(((AbsState.CurrentY - Mode->AbsoluteMinY) * (UINT64)(mUi.Height - 1)) /
                              (Mode->AbsoluteMaxY - Mode->AbsoluteMinY));
        if ((NewX != mUi.MouseX) || (NewY != mUi.MouseY)) {
          mUi.MouseX = NewX;
          mUi.MouseY = NewY;
          AnyMoved   = TRUE;
        }
      }
    } else if (St != EFI_NOT_READY) {
      mUi.AbsBtnDown   = FALSE;
      mUi.AbsRightDown = FALSE;
    }

    if (!mUi.AbsBtnDown && !mUi.AbsRightDown) {
      mUi.MixedContact = FALSE;
    }
  }

  // Only poll synchronous I2C precision touchpad at TPL_APPLICATION (never inside timer callback).
  if (AllowI2cPad) {
    if (PadActive ()) {
      PAD_EVENT  Pad = PadPoll (mUi.PadTickMs);
      if ((Pad.dx != 0) || (Pad.dy != 0)) {
        INT32  NewX = mUi.MouseX + (Pad.dx * (INT32)mUi.Width) / 800;
        INT32  NewY = mUi.MouseY + (Pad.dy * (INT32)mUi.Height) / 800;
        if (NewX < 0) NewX = 0;
        if (NewX >= (INT32)mUi.Width) NewX = (INT32)mUi.Width - 1;
        if (NewY < 0) NewY = 0;
        if (NewY >= (INT32)mUi.Height) NewY = (INT32)mUi.Height - 1;
        if ((NewX != mUi.MouseX) || (NewY != mUi.MouseY)) {
          mUi.MouseX = NewX;
          mUi.MouseY = NewY;
          AnyMoved   = TRUE;
        }
      }

      if (Pad.suppress && !mUi.IgnoreTouch) {
        mUi.IgnoreTouch = TRUE;
      }

      if ((Pad.wheel != 0) && !mUi.RightDown) {
        Wheel += (mUi.TouchpadNaturalScroll ? -Pad.wheel : Pad.wheel) * 3;
      }

      mUi.PadBtnDown    = Pad.left;
      mUi.PadSuppress   = Pad.suppress;
      mUi.PadRightPulse = Pad.right;
    } else {
      mUi.PadBtnDown    = FALSE;
      mUi.PadSuppress   = FALSE;
      mUi.PadRightPulse = FALSE;
    }
  }

  RawLeft  = mUi.UsbBtnDown || mUi.AbsBtnDown || mUi.RelBtnDown || mUi.PadBtnDown;
  CurRight = mUi.UsbRightDown || mUi.AbsRightDown || mUi.RelRightDown || mUi.PadRightPulse;

  mUi.PrevRightDown = mUi.RightDown;
  mUi.RightDown     = CurRight;
  if (CurRight && !mUi.PrevRightDown) {
    *OutRightClick  = TRUE;
    mUi.IgnoreTouch = TRUE;
  }

  if (AllowI2cPad) {
    mUi.PadRightPulse = FALSE;
  }

  if (!mUi.PadSuppress && !RawLeft && !CurRight) {
    mUi.IgnoreTouch = FALSE;
  }

  CurDown           = RawLeft && !mUi.IgnoreTouch;
  mUi.PrevMouseDown = mUi.MouseDown;
  mUi.MouseDown     = CurDown;
  if (mUi.PrevMouseDown && !mUi.MouseDown && !mUi.IgnoreTouch) {
    *OutLeftClick = TRUE;
  }

  *OutMoved      = AnyMoved;
  *OutWheelSteps = Wheel;
}

STATIC
CONST CHAR8 *
FindSubstrBounded (
  IN CONST CHAR8  *Start,
  IN CONST CHAR8  *End,
  IN CONST CHAR8  *Needle,
  IN UINTN        NeedleLen
  )
{
  CONST CHAR8  *P;

  if ((Start == NULL) || (End <= Start) || ((UINTN)(End - Start) < NeedleLen)) {
    return NULL;
  }

  for (P = Start; P + NeedleLen <= End; P++) {
    if (CompareMem (P, Needle, NeedleLen) == 0) {
      return P;
    }
  }

  return NULL;
}

STATIC
CONST CHAR8 *
FindClosingDoubleStarOutsideCode (
  IN CONST CHAR8  *Start,
  IN CONST CHAR8  *End
  )
{
  CONST CHAR8  *P = Start;

  if ((Start == NULL) || (End <= Start)) {
    return NULL;
  }

  while (P < End) {
    if (*P == '`') {
      CONST CHAR8  *Close = FindSubstrBounded (P + 1, End, "`", 1);
      if ((Close != NULL) && (Close > P + 1)) {
        P = Close + 1;
        continue;
      }

      P++;
      continue;
    }

    if ((P + 1 < End) && (P[0] == '*') && (P[1] == '*')) {
      return P;
    }

    P++;
  }

  return NULL;
}

STATIC
BOOLEAN
AdvanceBoldState (
  IN CONST CHAR8  *SegStart,
  IN CONST CHAR8  *SegEnd,
  IN CONST CHAR8  *ParaEnd,
  IN BOOLEAN      InBold
  )
{
  CONST CHAR8  *P = SegStart;

  if ((SegStart == NULL) || (SegEnd <= SegStart) || (ParaEnd == NULL)) {
    return InBold;
  }

  while (P < SegEnd) {
    if (*P == '`') {
      CONST CHAR8  *Close = FindSubstrBounded (P + 1, ParaEnd, "`", 1);
      if ((Close != NULL) && (Close > P + 1)) {
        if (Close + 1 <= SegEnd) {
          P = Close + 1;
          continue;
        }

        return InBold;
      }

      P++;
      continue;
    }

    if ((P + 1 < SegEnd) && (P[0] == '*') && (P[1] == '*')) {
      if (InBold) {
        InBold = FALSE;
      } else if (FindClosingDoubleStarOutsideCode (P + 2, ParaEnd) != NULL) {
        InBold = TRUE;
      }

      P += 2;
      continue;
    }

    P++;
  }

  return InBold;
}

STATIC
VOID
DrawStyledInlineText (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          X,
  IN     INT32                          Y,
  IN     CONST CHAR8                    *Text,
  IN     UINTN                          Len,
  IN     INT32                          MaxWidthPx,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  DefaultFg,
  IN     BOOLEAN                        ForceBold,
  IN     BOOLEAN                        StartBold,
  IN     BOOLEAN                        ParseMarkdown,
  IN     UI_FONT_FACE_ID                DefaultFace,
  IN     CONST CHAR8                    *ParaEnd OPTIONAL,
  IN     CONST UI_THEME                 *Theme
  )
{
  CONST CHAR8  *P;
  CONST CHAR8  *End;
  CONST CHAR8  *EffectiveParaEnd;
  INT32        CurX;
  BOOLEAN      InBoldTag;

  if ((Text == NULL) || (Len == 0)) {
    return;
  }

  if (!ParseMarkdown) {
    UiDrawTextRange (Canvas, &mUi.FontPack, DefaultFace, X, Y, Text, Len, MaxWidthPx, DefaultFg);
    return;
  }

  P                = Text;
  End              = Text + Len;
  EffectiveParaEnd = ((ParaEnd != NULL) && (ParaEnd >= End)) ? ParaEnd : End;
  CurX             = X;
  InBoldTag        = StartBold;

  while (P < End) {
    if ((P + 1 < End) && (P[0] == '*') && (P[1] == '*')) {
      if (InBoldTag) {
        InBoldTag = FALSE;
        P        += 2;
        continue;
      } else if (FindClosingDoubleStarOutsideCode (P + 2, EffectiveParaEnd) != NULL) {
        InBoldTag = TRUE;
        P        += 2;
        continue;
      }
    }

    if (*P == '`') {
      CONST CHAR8  *Close = FindSubstrBounded (P + 1, End, "`", 1);
      if ((Close != NULL) && (Close > P + 1)) {
        UINTN  SpanLen = (UINTN)(Close - (P + 1));
        INT32  SpanW   = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_MONO, P + 1, SpanLen);
        INT32  AvailW  = (MaxWidthPx > 0) ? (X + MaxWidthPx - CurX) : (SpanW + 8);
        if (AvailW >= 14) {
          INT32  PillW = (SpanW + 8 <= AvailW) ? (SpanW + 8) : AvailW;
          UiFillRoundedRectAA (Canvas, CurX, Y - 2, PillW, 19, 4, Theme->BgPill);
          CurX = UiDrawTextRange (
                   Canvas,
                   &mUi.FontPack,
                   UI_FONT_MONO,
                   CurX + 4,
                   Y,
                   P + 1,
                   SpanLen,
                   PillW - 8,
                   Theme->CodeText
                   );
          CurX += 4;
        } else {
          break;
        }

        P = Close + 1;
        continue;
      }
    }

    {
      CONST CHAR8                    *PlainStart = P;
      INT32                          Rem;
      UI_FONT_FACE_ID                DrawFace;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  DrawFg;

      while (P < End) {
        if (*P == '`') {
          if (P > PlainStart) {
            break;
          }
        }

        if ((P + 1 < End) && (P[0] == '*') && (P[1] == '*')) {
          if ((P > PlainStart) || InBoldTag || (FindClosingDoubleStarOutsideCode (P + 2, EffectiveParaEnd) != NULL)) {
            break;
          }

          P += 2;
          continue;
        }

        P++;
      }

      if (P == PlainStart) {
        P += ((P + 1 < End) && (P[0] == '*') && (P[1] == '*')) ? 2 : 1;
      }

      Rem = (MaxWidthPx > 0) ? (X + MaxWidthPx - CurX) : 0;
      if ((MaxWidthPx > 0) && (Rem < 8)) {
        break;
      }

      DrawFace = (ForceBold || InBoldTag) ? UI_FONT_BOLD : DefaultFace;
      DrawFg   = (InBoldTag && !ForceBold) ? Theme->TextPrimary : DefaultFg;
      CurX     = UiDrawTextRange (
                   Canvas,
                   &mUi.FontPack,
                   DrawFace,
                   CurX,
                   Y,
                   PlainStart,
                   (UINTN)(P - PlainStart),
                   Rem,
                   DrawFg
                   );
      if ((MaxWidthPx > 0) && (CurX - X + 8 > MaxWidthPx)) {
        break;
      }
    }
  }
}

STATIC
UINTN
WrapLinePixelBoundary (
  IN  UI_FONT_FACE_ID  FaceId,
  IN  CONST CHAR8      *LineStart,
  IN  UINTN            LineLen,
  IN  INT32            MaxWidthPx,
  IN  BOOLEAN          ParseMarkdown,
  OUT CONST CHAR8      **OutStarts,
  OUT UINTN            *OutLens,
  IN  UINTN            MaxOut
  )
{
  UINTN        Count;
  CONST CHAR8  *P;
  CONST CHAR8  *End;
  BOOLEAN      WrapBold = FALSE;
  BOOLEAN      WrapCode = FALSE;

  if ((LineStart == NULL) || (MaxWidthPx < 8) || (MaxOut == 0)) {
    return 0;
  }

  if (LineLen == 0) {
    OutStarts[0] = LineStart;
    OutLens[0]   = 0;
    return 1;
  }

  Count = 0;
  P     = LineStart;
  End   = LineStart + LineLen;

  while ((P < End) && (Count < MaxOut)) {
    CONST CHAR8  *SegStart  = P;
    CONST CHAR8  *LastBreak = NULL;
    INT32        WidthPx    = 0;
    INT32        BreakPx    = 0;
    BOOLEAN      BreakBold  = WrapBold;
    BOOLEAN      BreakCode  = WrapCode;

    while (P < End) {
      CONST CHAR8      *Next = P;
      UINT32           Cp;
      INT32            AdvPx;
      UI_FONT_FACE_ID  MeasFace;

      if (ParseMarkdown && !WrapCode && (P + 1 < End) && (P[0] == '*') && (P[1] == '*')) {
        if (WrapBold) {
          WrapBold = FALSE;
          P       += 2;
          continue;
        } else if (FindClosingDoubleStarOutsideCode (P + 2, End) != NULL) {
          WrapBold = TRUE;
          P       += 2;
          continue;
        }
      }

      if (ParseMarkdown && (*P == '`')) {
        if (!WrapCode && (FindSubstrBounded (P + 1, End, "`", 1) != NULL)) {
          WrapCode = TRUE;
          AdvPx    = 5;
          if (WidthPx + AdvPx > MaxWidthPx) {
            WrapCode = FALSE;
            if ((LastBreak != NULL) && (BreakPx * 4 >= MaxWidthPx)) {
              P        = LastBreak;
              WrapBold = BreakBold;
              WrapCode = BreakCode;
            }

            break;
          }

          WidthPx += AdvPx;
          P++;
          continue;
        } else if (WrapCode) {
          WrapCode = FALSE;
          WidthPx += 5;
          P++;
          if (WidthPx >= MaxWidthPx) {
            break;
          }

          continue;
        }
      }

      Cp       = UiNextUtf8Codepoint (&Next, End);
      MeasFace = WrapCode ? UI_FONT_MONO : (WrapBold ? UI_FONT_BOLD : FaceId);
      AdvPx    = UiMeasureTextRangePx (&mUi.FontPack, MeasFace, P, (UINTN)(Next - P));
      if (AdvPx <= 0) {
        AdvPx = 8;
      }

      if (WidthPx + AdvPx > MaxWidthPx) {
        if ((LastBreak != NULL) && (BreakPx * 4 >= MaxWidthPx)) {
          P        = LastBreak;
          WrapBold = BreakBold;
          WrapCode = BreakCode;
        } else if (ParseMarkdown && (P > SegStart) && (P < End) && (P[-1] == '*') && (*P == '*')) {
          P--;
        }

        break;
      }

      WidthPx += AdvPx;
      P        = Next;

      if ((Cp == ' ') || (Cp == ',') || (Cp == '/') || (Cp == '|')) {
        LastBreak = P;
        BreakPx   = WidthPx;
        BreakBold = WrapBold;
        BreakCode = WrapCode;
      }
    }

    if (P == SegStart) {
      UiNextUtf8Codepoint (&P, End);
    }

    {
      UINTN  SegLen = (UINTN)(P - SegStart);
      if (P < End) {
        while ((SegLen > 1) && (SegStart[SegLen - 1] == ' ')) {
          SegLen--;
        }
      }

      OutStarts[Count] = SegStart;
      OutLens[Count]   = SegLen;
      Count++;
    }

    while ((P < End) && (*P == ' ')) {
      P++;
    }
  }

  return Count;
}

typedef enum {
  ROW_GAP = 0,
  ROW_HEADING_GAP,
  ROW_CARD_HEADER,
  ROW_USER_BUBBLE,
  ROW_COLLAPSE_TOGGLE,
  ROW_MSG_FOOTER,
  ROW_TEXT,
  ROW_H1,
  ROW_H2,
  ROW_H3,
  ROW_BULLET,
  ROW_CODE,
  ROW_HR,
  ROW_KV,
  ROW_TABLE_HDR,
  ROW_TABLE_ROW
} ROW_KIND;

typedef struct {
  UINT8   ColCount;
  UINT16  ColPxW[TBL_MAX_COLS];
} TABLE_LAYOUT;

typedef struct {
  AGENT_MSG_ROLE  Role;
  ROW_KIND        Kind;
  BOOLEAN         IsCardStart;
  BOOLEAN         IsCardEnd;
  BOOLEAN         InBoxedCard;
  BOOLEAN         Flag;
  BOOLEAN         StartBold;
  BOOLEAN         IsCollapsed;
  BOOLEAN         CanCollapse;
  BOOLEAN         SearchMatch;
  UINT8           TableIdx;
  UINT8           SubRowIdx;
  BOOLEAN         IsTableRowEnd;
  UINT16          MsgIdx;
  UINT16          SplitPos;
  UINT16          BubbleW;
  CONST CHAR8     *HeaderTitle;
  CONST CHAR8     *LineStart;
  UINTN           LineLen;
  CONST CHAR8     *ParaEnd;
} RENDER_ROW;

STATIC
VOID
AppendWrappedParagraphRows (
  IN OUT RENDER_ROW       *Rows,
  IN OUT UINTN            *TotalRows,
  IN     UINTN            MaxRenderRows,
  IN     AGENT_MSG_ROLE   Role,
  IN     ROW_KIND         Kind,
  IN     UI_FONT_FACE_ID  WrapFace,
  IN     INT32            MaxWidthPx,
  IN     BOOLEAN          ParseMarkdown,
  IN     UINT16           KvSplit,
  IN     CONST CHAR8      *TextStart,
  IN     UINTN            TextLen,
  IN     CONST CHAR8      *ParaEnd,
  OUT    CONST CHAR8      **WrapStarts,
  OUT    UINTN            *WrapLens
  )
{
  UINTN    WrapCnt;
  UINTN    WIdx;
  BOOLEAN  RowBold;

  WrapCnt = WrapLinePixelBoundary (
              WrapFace,
              TextStart,
              TextLen,
              MaxWidthPx,
              ParseMarkdown,
              WrapStarts,
              WrapLens,
              UI_MAX_WRAP_SEGS
              );
  RowBold = FALSE;
  for (WIdx = 0; (WIdx < WrapCnt) && (*TotalRows + 2 < MaxRenderRows); WIdx++) {
    RENDER_ROW  *Row = &Rows[*TotalRows];
    Row->Role      = Role;
    Row->Kind      = (Kind == ROW_KV) ? (((WIdx == 0) && (WrapLens[0] >= (UINTN)KvSplit + 3)) ? ROW_KV : ROW_TEXT) : Kind;
    Row->SplitPos  = KvSplit;
    Row->Flag      = (Kind == ROW_BULLET) ? (WIdx == 0) : (((Kind == ROW_H1) || (Kind == ROW_H2)) && (WIdx + 1 == WrapCnt));
    Row->LineStart = WrapStarts[WIdx];
    Row->LineLen   = WrapLens[WIdx];
    Row->StartBold = RowBold;
    Row->ParaEnd   = ParaEnd;
    (*TotalRows)++;

    if (ParseMarkdown) {
      RowBold = AdvanceBoldState (WrapStarts[WIdx], WrapStarts[WIdx] + WrapLens[WIdx], ParaEnd, RowBold);
    }
  }
}

STATIC
UINTN
SplitRawLines (
  IN  CONST CHAR8  *Text,
  OUT CONST CHAR8  **Starts,
  OUT UINTN        *Lens,
  IN  UINTN        MaxLines
  )
{
  UINTN        Count = 0;
  CONST CHAR8  *P = Text;

  if (Text == NULL) {
    return 0;
  }

  while (Count < MaxLines) {
    CONST CHAR8  *Start = P;
    UINTN        Len;

    while ((*P != '\0') && (*P != '\n')) {
      P++;
    }

    Len = (UINTN)(P - Start);
    while ((Len > 0) && (Start[Len - 1] == '\r')) {
      Len--;
    }

    Starts[Count] = Start;
    Lens[Count]   = Len;
    Count++;

    if (*P == '\0') {
      break;
    }

    P++;
    if (*P == '\0') {
      break;
    }
  }

  return Count;
}

STATIC
UINTN
SplitPipeCells (
  IN  CONST CHAR8  *Line,
  IN  UINTN        Len,
  OUT CONST CHAR8  **CellStarts,
  OUT UINTN        *CellLens,
  IN  UINTN        MaxCols
  )
{
  UINTN  Start = 0;
  UINTN  End = Len;
  UINTN  Col = 0;
  UINTN  Pos;

  while ((Start < End) && ((Line[Start] == ' ') || (Line[Start] == '\t'))) {
    Start++;
  }

  while ((End > Start) && ((Line[End - 1] == ' ') || (Line[End - 1] == '\t'))) {
    End--;
  }

  if ((Start < End) && (Line[Start] == '|')) {
    Start++;
  }

  if ((End > Start) && (Line[End - 1] == '|')) {
    End--;
  }

  Pos = Start;
  while ((Pos <= End) && (Col < MaxCols)) {
    UINTN  CellS = Pos;
    UINTN  CellE;
    while ((Pos < End) && (Line[Pos] != '|')) {
      Pos++;
    }

    CellE = Pos;
    while ((CellS < CellE) && (Line[CellS] == ' ')) {
      CellS++;
    }

    while ((CellE > CellS) && (Line[CellE - 1] == ' ')) {
      CellE--;
    }

    CellStarts[Col] = Line + CellS;
    CellLens[Col]   = CellE - CellS;
    Col++;

    if (Pos >= End) {
      break;
    }

    Pos++;
  }

  return Col;
}

STATIC
BOOLEAN
IsPipeLine (
  IN CONST CHAR8  *Line,
  IN UINTN        Len
  )
{
  UINTN  Idx = 0;

  while ((Idx < Len) && (Line[Idx] == ' ')) {
    Idx++;
  }

  return (Idx < Len) && (Line[Idx] == '|');
}

STATIC
BOOLEAN
IsPipeSeparatorRow (
  IN CONST CHAR8  *Line,
  IN UINTN        Len
  )
{
  UINTN    Idx;
  BOOLEAN  HasPipe = FALSE;
  BOOLEAN  HasDash = FALSE;

  for (Idx = 0; Idx < Len; Idx++) {
    CHAR8  Ch = Line[Idx];
    if (Ch == '|') {
      HasPipe = TRUE;
    } else if (Ch == '-') {
      HasDash = TRUE;
    } else if ((Ch != ':') && (Ch != ' ') && (Ch != '\t')) {
      return FALSE;
    }
  }

  return HasPipe && HasDash;
}

STATIC
BOOLEAN
IsCodeFenceLine (
  IN CONST CHAR8  *Line,
  IN UINTN        Len
  )
{
  UINTN  Idx = 0;

  while ((Idx < Len) && (Line[Idx] == ' ')) {
    Idx++;
  }

  return (Idx + 3 <= Len) && (Line[Idx] == '`') && (Line[Idx + 1] == '`') && (Line[Idx + 2] == '`');
}

STATIC
BOOLEAN
IsHrLine (
  IN CONST CHAR8  *Line,
  IN UINTN        Len
  )
{
  UINTN  Idx = 0;
  CHAR8  Marker = '\0';
  UINTN  MarkerCnt = 0;

  while (Idx < Len) {
    CHAR8  Ch = Line[Idx];
    if ((Ch == ' ') || (Ch == '\t')) {
      Idx++;
      continue;
    }

    if ((Ch == '-') || (Ch == '*') || (Ch == '_')) {
      if (Marker == '\0') {
        Marker = Ch;
      } else if (Marker != Ch) {
        return FALSE;
      }

      MarkerCnt++;
      Idx++;
      continue;
    }

    return FALSE;
  }

  return MarkerCnt >= 3;
}

STATIC
BOOLEAN
CheckHeadingLine (
  IN  CONST CHAR8  *Line,
  IN  UINTN        Len,
  OUT ROW_KIND     *OutKind,
  OUT UINTN        *OutStrip
  )
{
  UINTN  Hashes = 0;
  UINTN  Idx = 0;

  while ((Idx < Len) && (Line[Idx] == ' ') && (Idx < 3)) {
    Idx++;
  }

  while ((Idx + Hashes < Len) && (Line[Idx + Hashes] == '#') && (Hashes < 6)) {
    Hashes++;
  }

  if ((Hashes >= 1) && (Idx + Hashes < Len) && (Line[Idx + Hashes] == ' ')) {
    *OutKind  = (Hashes == 1) ? ROW_H1 : ((Hashes == 2) ? ROW_H2 : ROW_H3);
    *OutStrip = Idx + Hashes + 1;
    while ((*OutStrip < Len) && (Line[*OutStrip] == ' ')) {
      (*OutStrip)++;
    }

    return TRUE;
  }

  return FALSE;
}

STATIC
BOOLEAN
CheckBulletLine (
  IN  CONST CHAR8  *Line,
  IN  UINTN        Len,
  OUT UINTN        *OutStrip
  )
{
  UINTN  Idx = 0;

  while ((Idx < Len) && (Line[Idx] == ' ') && (Idx < 4)) {
    Idx++;
  }

  if ((Idx + 2 <= Len) &&
      ((Line[Idx] == '-') || (Line[Idx] == '*') || (Line[Idx] == '+')) &&
      (Line[Idx + 1] == ' '))
  {
    *OutStrip = Idx + 2;
    return TRUE;
  }

  return FALSE;
}

STATIC
BOOLEAN
FindKvSplit (
  IN  CONST CHAR8  *Line,
  IN  UINTN        Len,
  OUT UINT16       *OutSplit
  )
{
  UINTN  Idx;
  UINTN  Limit = (Len > 32) ? 32 : Len;

  for (Idx = 1; Idx + 3 <= Limit; Idx++) {
    if ((Line[Idx] == ' ') && (Line[Idx + 1] == ':') && (Line[Idx + 2] == ' ')) {
      *OutSplit = (UINT16)Idx;
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
INT32
MeasureMarkdownCellPx (
  IN UI_FONT_FACE_ID  FaceId,
  IN CONST CHAR8      *Text,
  IN UINTN            Len,
  IN BOOLEAN          ParseMarkdown
  )
{
  CONST CHAR8  *P;
  CONST CHAR8  *End;
  BOOLEAN      InBold = FALSE;
  INT32        Width  = 0;

  if ((Text == NULL) || (Len == 0)) {
    return 0;
  }

  P   = Text;
  End = Text + Len;
  while (P < End) {
    if (ParseMarkdown && (P + 1 < End) && (P[0] == '*') && (P[1] == '*')) {
      if (InBold) {
        InBold = FALSE;
        P     += 2;
        continue;
      } else if (FindClosingDoubleStarOutsideCode (P + 2, End) != NULL) {
        InBold = TRUE;
        P     += 2;
        continue;
      }
    }

    if (ParseMarkdown && (*P == '`')) {
      CONST CHAR8  *Close = FindSubstrBounded (P + 1, End, "`", 1);
      if ((Close != NULL) && (Close > P + 1)) {
        Width += UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_MONO, P + 1, (UINTN)(Close - (P + 1))) + 10;
        P      = Close + 1;
        continue;
      }
    }

    {
      CONST CHAR8      *Next = P;
      UI_FONT_FACE_ID  MeasFace;
      INT32            AdvPx;

      UiNextUtf8Codepoint (&Next, End);
      MeasFace = InBold ? UI_FONT_BOLD : FaceId;
      AdvPx    = UiMeasureTextRangePx (&mUi.FontPack, MeasFace, P, (UINTN)(Next - P));
      Width   += (AdvPx > 0) ? AdvPx : 8;
      P        = Next;
    }
  }

  return (Width < 24) ? 24 : Width;
}

STATIC
VOID
RenderTableRow (
  IN OUT UI_CANVAS                      *Canvas,
  IN     INT32                          BaseX,
  IN     INT32                          CurY,
  IN     CONST RENDER_ROW               *Row,
  IN     CONST TABLE_LAYOUT             *Tbl,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  CardBg,
  IN     CONST UI_THEME                 *Theme
  )
{
  CONST CHAR8                    *CellStarts[TBL_MAX_COLS];
  UINTN                          CellLens[TBL_MAX_COLS];
  UINTN                          CellCnt;
  UINTN                          ColIdx;
  INT32                          TblW;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  RowBg;
  INT32                          CellX;
  BOOLEAN                        IsHdr    = (Row->Kind == ROW_TABLE_HDR);
  UI_FONT_FACE_ID                CellFace = IsHdr ? UI_FONT_BOLD : UI_FONT_REGULAR;

  if ((Tbl == NULL) || (Tbl->ColCount == 0)) {
    return;
  }

  TblW = 1;
  for (ColIdx = 0; ColIdx < Tbl->ColCount; ColIdx++) {
    TblW += (INT32)Tbl->ColPxW[ColIdx] + 12;
  }

  RowBg = IsHdr ? Theme->BgTblHdr : (Row->Flag ? Theme->BgTblAlt : CardBg);
  UiFillRect (Canvas, BaseX, CurY, TblW, UI_ROW_H, RowBg);

  if (IsHdr && (Row->SubRowIdx == 0)) {
    UiFillRect (Canvas, BaseX, CurY, TblW, 1, Theme->BorderStrong);
  }

  if (Row->IsTableRowEnd) {
    UiFillRect (Canvas, BaseX, CurY + UI_ROW_H - 1, TblW, 1, IsHdr ? Theme->BorderStrong : Theme->Border);
  }

  CellCnt = SplitPipeCells (Row->LineStart, Row->LineLen, CellStarts, CellLens, TBL_MAX_COLS);
  CellX   = BaseX;
  for (ColIdx = 0; ColIdx < Tbl->ColCount; ColIdx++) {
    INT32  BoxW = (INT32)Tbl->ColPxW[ColIdx] + 12;
    UiFillRect (Canvas, CellX, CurY, 1, UI_ROW_H, Theme->Border);
    if ((ColIdx < CellCnt) && (CellLens[ColIdx] > 0)) {
      CONST CHAR8  *CellWrapStarts[TBL_MAX_CELL_LINES];
      UINTN        CellWrapLens[TBL_MAX_CELL_LINES];
      UINTN        CellWrapCnt;
      BOOLEAN      RowBold = FALSE;
      UINTN        Wi;

      CellWrapCnt = WrapLinePixelBoundary (
                      CellFace,
                      CellStarts[ColIdx],
                      CellLens[ColIdx],
                      (INT32)Tbl->ColPxW[ColIdx],
                      !IsHdr,
                      CellWrapStarts,
                      CellWrapLens,
                      TBL_MAX_CELL_LINES
                      );
      if (Row->SubRowIdx < CellWrapCnt) {
        if (!IsHdr) {
          for (Wi = 0; Wi < Row->SubRowIdx; Wi++) {
            RowBold = AdvanceBoldState (
                        CellWrapStarts[Wi],
                        CellWrapStarts[Wi] + CellWrapLens[Wi],
                        CellStarts[ColIdx] + CellLens[ColIdx],
                        RowBold
                        );
          }
        }

        DrawStyledInlineText (
          Canvas,
          CellX + 6,
          CurY + UI_ROW_TEXT_Y,
          CellWrapStarts[Row->SubRowIdx],
          CellWrapLens[Row->SubRowIdx],
          (INT32)Tbl->ColPxW[ColIdx],
          Theme->TextPrimary,
          IsHdr,
          RowBold,
          !IsHdr,
          CellFace,
          CellStarts[ColIdx] + CellLens[ColIdx],
          Theme
          );
      }
    }

    CellX += BoxW;
  }

  UiFillRect (Canvas, CellX, CurY, 1, UI_ROW_H, Theme->Border);
}

STATIC
VOID
FormatElapsedSec (
  IN  UINT32  Sec,
  OUT CHAR8   *Buf,
  IN  UINTN   BufSize
  )
{
  if ((Buf == NULL) || (BufSize == 0)) {
    return;
  }

  if (Sec >= 60U) {
    AsciiSPrint (Buf, BufSize, "%um%02us", Sec / 60U, Sec % 60U);
  } else {
    AsciiSPrint (Buf, BufSize, "%us", Sec);
  }
}

STATIC
BOOLEAN
UpdateBusyElapsedSec (
  IN UINT32  AddMs
  )
{
  UINT32    TickSec;
  UINT32    RtcSec = 0;
  UINT32    CurSec;
  EFI_TIME  Now;

  if (!mUi.IsBusy) {
    return FALSE;
  }

  mUi.BusyTickAccumMs += AddMs;
  TickSec              = mUi.BusyTickAccumMs / 1000U;

  if (mUi.BusyStartValid) {
    ZeroMem (&Now, sizeof (Now));
    if (!EFI_ERROR (gRT->GetTime (&Now, NULL)) &&
        (Now.Year == mUi.BusyStartTime.Year) &&
        (Now.Month == mUi.BusyStartTime.Month))
    {
      UINT64  StartS = (UINT64)mUi.BusyStartTime.Day * 86400ULL +
                       (UINT64)mUi.BusyStartTime.Hour * 3600ULL +
                       (UINT64)mUi.BusyStartTime.Minute * 60ULL +
                       (UINT64)mUi.BusyStartTime.Second;
      UINT64  NowS   = (UINT64)Now.Day * 86400ULL +
                       (UINT64)Now.Hour * 3600ULL +
                       (UINT64)Now.Minute * 60ULL +
                       (UINT64)Now.Second;
      if (NowS >= StartS) {
        RtcSec = (UINT32)(NowS - StartS);
      }
    }
  }

  CurSec = (RtcSec > TickSec) ? RtcSec : TickSec;
  if (CurSec != mUi.BusyElapsedSec) {
    mUi.BusyElapsedSec = CurSec;
    return TRUE;
  }

  return FALSE;
}

STATIC
VOID
RenderStatusBar (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  );

STATIC
VOID
RenderHeader (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  );

STATIC
VOID
PresentFrame (
  VOID
  );

STATIC
VOID
RedrawBusyTimerBars (
  VOID
  )
{
  UI_CANVAS       Canvas;
  CONST UI_THEME  *Theme;
  UINTN           SavedHits;

  if (!mUi.UseGop || (mUi.Gop == NULL) || (mUi.BaseFb == NULL) || (mUi.Fb == NULL) || mUi.InRender) {
    return;
  }

  mUi.InRender            = TRUE;
  SavedHits               = mUi.HitCount;
  Theme                   = CurrentTheme ();
  Canvas.Pixels           = mUi.BaseFb;
  Canvas.Width            = mUi.Width;
  Canvas.Height           = mUi.Height;
  RenderHeader (&Canvas, Theme);
  RenderStatusBar (&Canvas, Theme);
  mUi.HitCount            = SavedHits;
  mUi.BusyLastRenderedSec = mUi.BusyElapsedSec;
  PresentFrame ();
  mUi.InRender            = FALSE;
}

STATIC
VOID
RenderHeader (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  INT32        SideW   = GetSidebarWidth ();
  INT32        AreaW   = (INT32)mUi.Width - SideW;
  INT32        Bx;
  INT32        Bw;
  INT32        TitleX;
  INT32        TitleW;
  INT32        RightLimitX;
  CONST CHAR8  *TitleText;
  BOOLEAN      TogHover;

  UiFillRect (Canvas, SideW, 0, AreaW, UI_HEADER_H, Theme->BgToolbar);
  UiFillRect (Canvas, SideW, UI_HEADER_H - 1, AreaW, 1, Theme->Border);

  // Sidebar collapse/expand icon button
  TogHover = IsHoveredRect (SideW + 10, 7, 28, 28, HIT_SIDEBAR_TOGGLE, NULL);
  if (TogHover) {
    UiFillRoundedRectAA (Canvas, SideW + 10, 7, 28, 28, 6, Theme->BgHover);
  }

  UiDrawRoundedBorderAA (Canvas, SideW + 16, 13, 16, 15, 3, TogHover ? Theme->TextPrimary : Theme->TextSecondary);
  UiFillRect (Canvas, SideW + 21, 14, 1, 13, TogHover ? Theme->TextPrimary : Theme->TextSecondary);
  RegisterHitRect (SideW + 10, 7, 28, 28, HIT_SIDEBAR_TOGGLE, NULL);

  // Right borderless ghost buttons (dynamic widths for ZH/EN)
  Bx = (INT32)mUi.Width - 12;

  {
    CONST CHAR8  *QuitLbl   = AgentStr (STRING_TOKEN (STR_BTN_EXIT));
    BOOLEAN      QuitHover;
    INT32        Qw         = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, QuitLbl, AsciiStrLen (QuitLbl));
    INT32        Qx;

    Bw        = Qw + 18;
    if (Bw < 44) { Bw = 44; }
    Bx       -= Bw;
    QuitHover = IsHoveredRect (Bx, 7, Bw, 28, HIT_BTN_QUIT, NULL) ||
                IsKbFocusTarget (HIT_BTN_QUIT, 0, NULL);
    Qx        = Bx + (Bw - Qw) / 2;
    if (Qx < Bx + 4) { Qx = Bx + 4; }

    if (QuitHover) {
      UiFillRoundedRectAA (Canvas, Bx, 7, Bw, 28, 6, Theme->BgCardErr);
    }

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, Qx, 13, QuitLbl, Bw - 6, QuitHover ? Theme->AccentRed : Theme->TextSecondary);
    RegisterHitRect (Bx, 7, Bw, 28, HIT_BTN_QUIT, NULL);
  }

  // Subtle vertical divider separating Exit from utility buttons
  UiFillRect (Canvas, Bx - 7, 13, 1, 16, Theme->Border);
  Bx -= 13;

  {
    CONST CHAR8  *ThemeLbl = mUi.DarkMode ? AgentStr (STRING_TOKEN (STR_BTN_LIGHT)) : AgentStr (STRING_TOKEN (STR_BTN_DARK));
    Bw  = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, ThemeLbl, AsciiStrLen (ThemeLbl)) + 18;
    if (Bw < 44) { Bw = 44; }
    Bx -= Bw;
    DrawGhostButton (
      Canvas,
      Bx,
      7,
      Bw,
      28,
      ThemeLbl,
      mUi.DarkMode,
      IsHoveredRect (Bx, 7, Bw, 28, HIT_THEME_TOGGLE, NULL),
      Theme
      );
    RegisterHitRect (Bx, 7, Bw, 28, HIT_THEME_TOGGLE, NULL);
  }

  {
    CONST CHAR8  *ClrLbl = AgentStr (STRING_TOKEN (STR_BTN_CLEAR));
    Bx -= 4;
    Bw  = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, ClrLbl, AsciiStrLen (ClrLbl)) + 18;
    if (Bw < 44) { Bw = 44; }
    Bx -= Bw;
    DrawGhostButton (Canvas, Bx, 7, Bw, 28, ClrLbl, FALSE, IsHoveredRect (Bx, 7, Bw, 28, HIT_BTN_CLEAR, NULL), Theme);
    RegisterHitRect (Bx, 7, Bw, 28, HIT_BTN_CLEAR, NULL);
  }

  {
    CONST CHAR8  *ExpLbl = AgentStr (STRING_TOKEN (STR_BTN_EXPORT));
    Bx -= 4;
    Bw  = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, ExpLbl, AsciiStrLen (ExpLbl)) + 18;
    if (Bw < 44) { Bw = 44; }
    Bx -= Bw;
    DrawGhostButton (Canvas, Bx, 7, Bw, 28, ExpLbl, FALSE, IsHoveredRect (Bx, 7, Bw, 28, HIT_BTN_EXPORT, NULL), Theme);
    RegisterHitRect (Bx, 7, Bw, 28, HIT_BTN_EXPORT, NULL);
  }

  if (mUi.ScrollLinesFromBottom > 0) {
    CONST CHAR8  *BotLbl = AgentStr (STRING_TOKEN (STR_BTN_BOTTOM));
    Bx -= 6;
    Bw  = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, BotLbl, AsciiStrLen (BotLbl)) + 18;
    if (Bw < 56) { Bw = 56; }
    Bx -= Bw;
    DrawGhostButton (Canvas, Bx, 7, Bw, 28, BotLbl, FALSE, IsHoveredRect (Bx, 7, Bw, 28, HIT_SCROLL_BOTTOM, NULL), Theme);
    RegisterHitRect (Bx, 7, Bw, 28, HIT_SCROLL_BOTTOM, NULL);
  }

  RightLimitX = Bx - 12;

  // Left: session title + subtle status dot/text
  TitleX    = SideW + 46;
  TitleText = (mUi.ActiveSessionTitle[0] != '\0') ? mUi.ActiveSessionTitle : "UEFI AI Agent";
  TitleW    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_BOLD, TitleText, AsciiStrLen (TitleText));
  if (TitleW > RightLimitX - TitleX) {
    TitleW = RightLimitX - TitleX;
  }

  if (TitleW > 12) {
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, TitleX, 13, TitleText, TitleW, Theme->TextPrimary);
  }

  {
    INT32                          StatX = TitleX + TitleW + 14;
    INT32                          Avail = RightLimitX - StatX;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  DotCol = mUi.IsBusy ? Theme->AccentAmber : Theme->AccentGreen;

    if (Avail > 80) {
      INT32  StatW;
      CHAR8  StatDisp[128];

      if (mUi.IsBusy) {
        CHAR8  ElBuf[24];
        FormatElapsedSec (mUi.BusyElapsedSec, ElBuf, sizeof (ElBuf));
        AsciiSPrint (StatDisp, sizeof (StatDisp), "%a (%a)", mUi.StatusText, ElBuf);
      } else {
        AsciiSPrint (StatDisp, sizeof (StatDisp), "%a", mUi.StatusText);
      }

      UiFillCircleAA (Canvas, StatX + 4, 21, 3, DotCol);
      StatW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, StatDisp, AsciiStrLen (StatDisp));
      if (StatW > Avail - 14) {
        StatW = Avail - 14;
      }

      UiDrawText (
        Canvas,
        &mUi.FontPack,
        UI_FONT_REGULAR,
        StatX + 12,
        13,
        StatDisp,
        StatW,
        mUi.IsBusy ? Theme->AccentAmber : Theme->TextMuted
        );
      StatX += 12 + StatW + 12;
      Avail  = RightLimitX - StatX;
    }

    if ((mUi.SearchQuery[0] != '\0') && (Avail > 70)) {
      CHAR8  SqBuf[80];
      INT32  SqW;
      AsciiSPrint (SqBuf, sizeof (SqBuf), AgentStr (STRING_TOKEN (STR_FIND_PREFIX_FMT)), mUi.SearchQuery);
      SqW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, SqBuf, AsciiStrLen (SqBuf)) + 14;
      if (SqW > Avail) {
        SqW = Avail;
      }

      UiFillRoundedRectAA (Canvas, StatX, 10, SqW, 22, 10, Theme->BgPill);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, StatX + 7, 13, SqBuf, SqW - 10, Theme->TextSecondary);
    }
  }
}

STATIC
VOID
RenderSidebar (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  INT32  SideW  = GetSidebarWidth ();
  INT32  H      = (INT32)mUi.Height - UI_STATUS_H;
  INT32  InnerW = SideW - 24;
  INT32  Y;
  INT32  FooterY = H - 46;
  CHAR8  Line[96];
  UINTN  Idx;

  if (SideW <= 0) {
    return;
  }

  UiFillRect (Canvas, 0, 0, SideW, H, Theme->BgSidebar);
  UiFillRect (Canvas, SideW - 1, 0, 1, H, Theme->Border);

  // Brand header
  UiFillRoundedRectAA (Canvas, 14, 13, 16, 16, 4, Theme->TextPrimary);
  UiFillCircleAA (Canvas, 22, 21, 3, Theme->BgSidebar);
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, 37, 13, "UEFI Agent", InnerW - 44, Theme->TextPrimary);
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, SideW - 42, 14, "v2.3", 34, Theme->TextMuted);

  // "+ New chat" CTA
  Y = 44;
  {
    BOOLEAN      Hover = IsHoveredRect (12, Y, InnerW, 34, HIT_BTN_NEW_SESSION, NULL);
    CONST CHAR8  *Lbl  = AgentStr (STRING_TOKEN (STR_BTN_NEW_CHAT));
    INT32        Lw    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, Lbl, AsciiStrLen (Lbl));
    UiFillRoundedRectAA (Canvas, 12, Y, InnerW, 34, 8, Hover ? Theme->BgHover : Theme->BgMain);
    UiDrawRoundedBorderAA (Canvas, 12, Y, InnerW, 34, 8, Hover ? Theme->BorderStrong : Theme->Border);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 12 + (InnerW - Lw) / 2, Y + 9, Lbl, InnerW - 12, Theme->TextPrimary);
    RegisterHitRect (12, Y, InnerW, 34, HIT_BTN_NEW_SESSION, NULL);
  }

  // Expandable: Tools
  Y = 88;
  {
    BOOLEAN  Hover = IsHoveredRect (10, Y, SideW - 20, 28, HIT_SIDEBAR_TOOLS_TOGGLE, NULL);
    CHAR8    ToolHdr[48];
    if (Hover) {
      UiFillRoundedRectAA (Canvas, 10, Y, SideW - 20, 28, 6, Theme->BgHover);
    }

    AsciiSPrint (
      ToolHdr,
      sizeof (ToolHdr),
      AgentStr (STRING_TOKEN (STR_SIDEBAR_TOOLS_FMT)),
      (UINT32)AgentToolsCount ()
      );
    DrawChevron (
      Canvas,
      20,
      Y + 14,
      mUi.SidebarToolsOpen ? CHEVRON_DOWN : CHEVRON_RIGHT,
      Hover ? Theme->TextPrimary : Theme->TextMuted
      );
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 32, Y + 6, ToolHdr, SideW - 46, Hover ? Theme->TextPrimary : Theme->TextSecondary);
    RegisterHitRect (10, Y, SideW - 20, 28, HIT_SIDEBAR_TOOLS_TOGGLE, NULL);
    Y += 30;
  }

  if (mUi.SidebarToolsOpen) {
    UINTN  TotalTools   = AgentToolsCount ();
    UINTN  ItemsPerPage = 8U;
    UINTN  PageCnt      = (TotalTools + ItemsPerPage - 1U) / ItemsPerPage;
    UINTN  StartIdx;

    if (PageCnt == 0) {
      PageCnt = 1;
    }

    if (mUi.ToolGridPage >= PageCnt) {
      mUi.ToolGridPage = PageCnt - 1U;
    }

    StartIdx = mUi.ToolGridPage * ItemsPerPage;
    for (Idx = StartIdx; (Idx < TotalTools) && (Idx < StartIdx + ItemsPerPage); Idx++) {
      CONST AGENT_TOOL_DEF           *Def     = AgentToolsGet (Idx);
      BOOLEAN                        IsActive = (mUi.ActiveTool[0] != '\0') && (AgentAsciiStriCmp (mUi.ActiveTool, Def->Name) == 0);
      BOOLEAN                        IsHover  = IsHoveredRect (14, Y, SideW - 28, 22, HIT_TOOL_CHIP, Def->Name);
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  DotCol   = (Def->Safety == TOOL_SAFE_READONLY)
                                                ? Theme->TextMuted
                                                : ((Def->Safety == TOOL_MUTATING) ? Theme->AccentAmber : Theme->AccentRed);

      if (Y + 24 > FooterY - 70) {
        break;
      }

      if (IsActive || IsHover) {
        UiFillRoundedRectAA (Canvas, 14, Y, SideW - 28, 22, 5, Theme->BgHover);
      }

      UiFillCircleAA (Canvas, 22, Y + 11, 2, DotCol);
      UiDrawText (
        Canvas,
        &mUi.FontPack,
        UI_FONT_MONO,
        30,
        Y + 3,
        Def->Name,
        SideW - 46,
        IsActive ? Theme->Primary : Theme->TextSecondary
        );
      RegisterHitRect (14, Y, SideW - 28, 22, HIT_TOOL_CHIP, Def->Name);
      Y += 23;
    }

    if ((PageCnt > 1) && (Y + 24 <= FooterY - 56)) {
      CHAR8  PgBuf[24];
      INT32  NextX = SideW - 14 - 22;
      INT32  PrevX = NextX - 26;
      AsciiSPrint (PgBuf, sizeof (PgBuf), "%u/%u", (UINT32)(mUi.ToolGridPage + 1U), (UINT32)PageCnt);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, 22, Y + 3, PgBuf, 48, Theme->TextMuted);
      DrawChevronButton (
        Canvas,
        PrevX,
        Y,
        22,
        20,
        CHEVRON_LEFT,
        (mUi.ToolGridPage > 0),
        IsHoveredRect (PrevX, Y, 22, 20, HIT_TOOL_PREV_PAGE, NULL),
        TRUE,
        Theme
        );
      RegisterHitRect (PrevX, Y, 22, 20, HIT_TOOL_PREV_PAGE, NULL);
      DrawChevronButton (
        Canvas,
        NextX,
        Y,
        22,
        20,
        CHEVRON_RIGHT,
        (mUi.ToolGridPage + 1 < PageCnt),
        IsHoveredRect (NextX, Y, 22, 20, HIT_TOOL_NEXT_PAGE, NULL),
        TRUE,
        Theme
        );
      RegisterHitRect (NextX, Y, 22, 20, HIT_TOOL_NEXT_PAGE, NULL);
      Y += 24;
    }

    Y += 4;
  }

  // Expandable: System Info
  if (Y + 30 <= FooterY - 40) {
    BOOLEAN  Hover = IsHoveredRect (10, Y, SideW - 20, 28, HIT_SIDEBAR_SYS_TOGGLE, NULL);
    if (Hover) {
      UiFillRoundedRectAA (Canvas, 10, Y, SideW - 20, 28, 6, Theme->BgHover);
    }

    DrawChevron (
      Canvas,
      20,
      Y + 14,
      mUi.SidebarSysOpen ? CHEVRON_DOWN : CHEVRON_RIGHT,
      Hover ? Theme->TextPrimary : Theme->TextMuted
      );
    UiDrawText (
      Canvas,
      &mUi.FontPack,
      UI_FONT_REGULAR,
      32,
      Y + 6,
      AgentStr (STRING_TOKEN (STR_SIDEBAR_SYSINFO)),
      SideW - 46,
      Hover ? Theme->TextPrimary : Theme->TextSecondary
      );
    RegisterHitRect (10, Y, SideW - 20, 28, HIT_SIDEBAR_SYS_TOGGLE, NULL);
    Y += 30;
  }

  if (mUi.SidebarSysOpen && (Y + 98 <= FooterY - 12)) {
    AsciiSPrint (Line, sizeof (Line), "UEFI %a \xC2\xB7 %a", mUi.Telemetry.UefiVersion, mUi.Telemetry.FirmwareVendor);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 20, Y + 2, Line, SideW - 32, Theme->TextSecondary);
    Y += 19;

    AsciiSPrint (Line, sizeof (Line), AgentStr (STRING_TOKEN (STR_SYS_RAM_PCIE_FMT)), mUi.Telemetry.TotalRamMb, (UINT32)mUi.Telemetry.PciDeviceCount);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 20, Y + 2, Line, SideW - 32, Theme->TextMuted);
    Y += 19;

    AsciiSPrint (
      Line,
      sizeof (Line),
      AgentStr (STRING_TOKEN (STR_SYS_NET_FMT)),
      mUi.Telemetry.LinkUp ? AgentStr (STRING_TOKEN (STR_NET_UP)) : AgentStr (STRING_TOKEN (STR_NET_DOWN))
      );
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 20, Y + 2, Line, SideW - 32, Theme->TextMuted);
    Y += 19;

    AsciiSPrint (
      Line,
      sizeof (Line),
      "IP: %a",
      (mUi.Telemetry.Ipv4Addr[0] != '\0') ? mUi.Telemetry.Ipv4Addr : "0.0.0.0"
      );
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 20, Y + 2, Line, SideW - 32, Theme->TextMuted);
    Y += 19;

    AsciiSPrint (Line, sizeof (Line), AgentStr (STRING_TOKEN (STR_SYS_CA_FMT)), mUi.Telemetry.TlsCaStatus);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 20, Y + 2, Line, SideW - 32, Theme->TextMuted);
    Y += 22;
  }

  // Divider before saved sessions
  Y += 6;
  if (Y + 46 <= FooterY) {
    CONST CHAR8  *MgrLbl = AgentStr (STRING_TOKEN (STR_BTN_MANAGE));
    INT32        MgrW    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, MgrLbl, AsciiStrLen (MgrLbl)) + 4;
    INT32        MgrX    = SideW - 14 - MgrW;
    BOOLEAN      Hover;

    UiFillRect (Canvas, 14, Y, SideW - 28, 1, Theme->Border);
    Y += 10;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 16, Y, AgentStr (STRING_TOKEN (STR_SIDEBAR_SESSIONS)), MgrX - 20, Theme->TextMuted);
    Hover = IsHoveredRect (MgrX - 4, Y - 2, MgrW + 8, 20, HIT_BTN_RESUME_MODAL, NULL);
    if (Hover) {
      UiFillRoundedRectAA (Canvas, MgrX - 4, Y - 2, MgrW + 8, 20, 4, Theme->BgHover);
    }

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, MgrX, Y, MgrLbl, MgrW + 4, Hover ? Theme->TextPrimary : Theme->TextMuted);
    RegisterHitRect (MgrX - 4, Y - 2, MgrW + 8, 20, HIT_BTN_RESUME_MODAL, NULL);
    Y += 24;

    if (mUi.SessionCount == 0) {
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 16, Y + 2, AgentStr (STRING_TOKEN (STR_NO_SESSIONS)), SideW - 32, Theme->TextMuted);
    } else {
      for (Idx = 0; Idx < mUi.SessionCount; Idx++) {
        CONST AGENT_SESSION_SLOT_INFO  *Info     = &mUi.Sessions[Idx];
        BOOLEAN                        IsActive  = (Info->Slot == mUi.ActiveSessionSlot);
        BOOLEAN                        ItemHover = IsHoveredRect (10, Y, SideW - 20, 30, HIT_SESSION_ITEM, NULL) ||
                                                   IsKbFocusTarget (HIT_SESSION_ITEM, (INT32)Info->Slot, NULL);
        CHAR8                          TitleBuf[80];
        CHAR8                          CntBuf[24];
        INT32                          CntW;

        if (Y + 30 > FooterY - 6) {
          break;
        }

        if (IsActive || ItemHover) {
          UiFillRoundedRectAA (Canvas, 10, Y, SideW - 20, 30, 6, Theme->BgHover);
        }

        if (Info->Title[0] != '\0') {
          AsciiSPrint (TitleBuf, sizeof (TitleBuf), "%a", Info->Title);
        } else {
          AsciiSPrint (TitleBuf, sizeof (TitleBuf), AgentStr (STRING_TOKEN (STR_SESSION_DEFAULT_FMT)), (UINT32)(Info->Slot + 1U));
        }

        if (IsActive || ItemHover) {
          AsciiSPrint (CntBuf, sizeof (CntBuf), AgentStr (STRING_TOKEN (STR_SESSION_COUNT_FMT)), (UINT32)Info->MsgCount);
          CntW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, CntBuf, AsciiStrLen (CntBuf));
          UiDrawText (
            Canvas,
            &mUi.FontPack,
            IsActive ? UI_FONT_BOLD : UI_FONT_REGULAR,
            16,
            Y + 7,
            TitleBuf,
            SideW - 44 - CntW,
            IsActive ? Theme->TextPrimary : Theme->TextSecondary
            );
          UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, SideW - 16 - CntW, Y + 7, CntBuf, CntW + 4, Theme->TextMuted);
        } else {
          UiDrawText (
            Canvas,
            &mUi.FontPack,
            UI_FONT_REGULAR,
            16,
            Y + 7,
            TitleBuf,
            SideW - 32,
            Theme->TextSecondary
            );
        }

        RegisterHitRectParam (10, Y, SideW - 20, 30, HIT_SESSION_ITEM, NULL, (INT32)Info->Slot);
        Y += 32;
      }
    }
  }

  // Clickable lightweight sidebar footer ("More")
  {
    BOOLEAN                        BrandHover = IsHoveredRect (8, FooterY + 6, SideW - 16, 34, HIT_BRAND_MENU, NULL);
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  FooterFg   = (BrandHover || mUi.BrandMenuOpen) ? Theme->TextPrimary : Theme->TextSecondary;
    UiFillRect (Canvas, 0, FooterY, SideW - 1, 1, Theme->Border);
    if (BrandHover || mUi.BrandMenuOpen) {
      UiFillRoundedRectAA (Canvas, 8, FooterY + 6, SideW - 16, 34, 8, Theme->BgHover);
      if (mUi.BrandMenuOpen) {
        UiDrawRoundedBorderAA (Canvas, 8, FooterY + 6, SideW - 16, 34, 8, Theme->Border);
      }
    }

    // Minimal 3-line menu icon
    UiFillRect (Canvas, 18, FooterY + 18, 14, 1, FooterFg);
    UiFillRect (Canvas, 18, FooterY + 22, 14, 1, FooterFg);
    UiFillRect (Canvas, 18, FooterY + 26, 14, 1, FooterFg);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 40, FooterY + 15, AgentStr (STRING_TOKEN (STR_SIDEBAR_MORE)), SideW - 76, FooterFg);
    DrawChevron (Canvas, SideW - 22, FooterY + 23, mUi.BrandMenuOpen ? CHEVRON_DOWN : CHEVRON_UP, Theme->TextMuted);
    RegisterHitRect (8, FooterY + 6, SideW - 16, 34, HIT_BRAND_MENU, NULL);
  }
}

STATIC
BOOLEAN
IsSessionEmptyForWelcome (
  VOID
  )
{
  if (mUi.MessageCount == 0) {
    return TRUE;
  }

  if (mUi.MessageCount == 1) {
    CONST UI_MESSAGE  *M = &mUi.Messages[0];
    if ((M->Role == MSG_SYSTEM) &&
        ((AgentAsciiStriCmp (M->Title, "WELCOME") == 0) ||
         (AgentAsciiStriCmp (M->Title, "NEW SESSION") == 0) ||
         (AgentAsciiStriCmp (M->Title, "SYSTEM") == 0)))
    {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
VOID
RenderWelcomeEmptyState (
  IN OUT UI_CANVAS       *Canvas,
  IN     INT32           ColX,
  IN     INT32           ColW,
  IN     INT32           TopY,
  IN     INT32           BottomY,
  IN     CONST UI_THEME  *Theme
  )
{
  STATIC CONST EFI_STRING_ID  TitleIds[3]  = {
    STRING_TOKEN (STR_WELCOME_T1),
    STRING_TOKEN (STR_WELCOME_T2),
    STRING_TOKEN (STR_WELCOME_T3)
  };
  STATIC CONST EFI_STRING_ID  DescIds[3]   = {
    STRING_TOKEN (STR_WELCOME_D1),
    STRING_TOKEN (STR_WELCOME_D2),
    STRING_TOKEN (STR_WELCOME_D3)
  };
  STATIC CONST EFI_STRING_ID  PromptIds[3] = {
    STRING_TOKEN (STR_WELCOME_P1),
    STRING_TOKEN (STR_WELCOME_P2),
    STRING_TOKEN (STR_WELCOME_P3)
  };
  CONST CHAR8  *Titles[3];
  CONST CHAR8  *Descs[3];
  CONST CHAR8  *Prompts[3];
  INT32        AvailH = BottomY - TopY;
  INT32        BlockH = 172;
  INT32        StartY = TopY + (AvailH - BlockH) / 2;
  INT32        CenterX = ColX + ColW / 2;
  CONST CHAR8  *Heading = "UEFI Native AI Agent";
  CONST CHAR8  *Sub     = AgentStr (STRING_TOKEN (STR_WELCOME_SUB));
  INT32        HeadW;
  INT32        SubW;
  INT32        Gap    = 12;
  INT32        CardCount = (ColW < 450) ? 1 : 3;
  INT32        CardW;
  INT32        CardH  = 72;
  INT32        CardsY;
  INT32        Idx;

  for (Idx = 0; Idx < 3; Idx++) {
    Titles[Idx]  = AgentStr (TitleIds[Idx]);
    Descs[Idx]   = AgentStr (DescIds[Idx]);
    Prompts[Idx] = AgentStr (PromptIds[Idx]);
  }

  if (StartY < TopY + 8) {
    StartY = TopY + 8;
  }

  // Brand mark
  UiFillRoundedRectAA (Canvas, CenterX - 14, StartY, 28, 28, 8, Theme->TextPrimary);
  UiFillCircleAA (Canvas, CenterX, StartY + 14, 5, Theme->BgMain);

  // Heading & subtitle
  HeadW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_BOLD, Heading, AsciiStrLen (Heading));
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, CenterX - HeadW / 2, StartY + 40, Heading, ColW, Theme->TextPrimary);

  SubW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, Sub, AsciiStrLen (Sub));
  if (SubW > ColW) {
    SubW = ColW;
  }

  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CenterX - SubW / 2, StartY + 66, Sub, ColW, Theme->TextMuted);

  // Prompt cards
  CardsY = StartY + 100;
  CardW  = (ColW - Gap * (CardCount - 1)) / CardCount;
  if (CardW > 248) {
    CardW = 248;
  }

  {
    INT32  TotalCardsW = CardW * CardCount + Gap * (CardCount - 1);
    INT32  StartX      = ColX + (ColW - TotalCardsW) / 2;

    for (Idx = 0; Idx < CardCount; Idx++) {
      INT32    Cx    = StartX + Idx * (CardW + Gap);
      BOOLEAN  Hover = IsHoveredRect (Cx, CardsY, CardW, CardH, HIT_WELCOME_PROMPT, Prompts[Idx]);
      UiFillRoundedRectAA (Canvas, Cx, CardsY, CardW, CardH, 10, Hover ? Theme->BgHover : Theme->BgSidebar);
      UiDrawRoundedBorderAA (Canvas, Cx, CardsY, CardW, CardH, 10, Hover ? Theme->BorderStrong : Theme->Border);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, Cx + 14, CardsY + 16, Titles[Idx], CardW - 28, Theme->TextPrimary);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, Cx + 14, CardsY + 40, Descs[Idx], CardW - 28, Theme->TextMuted);
      RegisterHitRect (Cx, CardsY, CardW, CardH, HIT_WELCOME_PROMPT, Prompts[Idx]);
    }
  }
}

STATIC
VOID
DrawCollapseToggleRow (
  IN OUT UI_CANVAS         *Canvas,
  IN     CONST UI_THEME    *Theme,
  IN     CONST RENDER_ROW  *R,
  IN     INT32             ColX,
  IN     INT32             ColW,
  IN     INT32             RowY,
  IN     BOOLEAN           IsSticky
  )
{
  CHAR8                          LabelBuf[96];
  CONST CHAR8                    *TitleDisp = (R->HeaderTitle != NULL) ? R->HeaderTitle : "";
  CONST CHAR8                    *CpLbl     = AgentStr (STRING_TOKEN (STR_BTN_COPY));
  INT32                          CpTxtW     = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, CpLbl, AsciiStrLen (CpLbl));
  INT32                          CopyBtnW   = R->IsCollapsed ? 0 : (CpTxtW + 14);
  INT32                          TogHitW    = ColW - CopyBtnW;
  BOOLEAN                        Hover      = IsHoveredRect (ColX, RowY + 2, TogHitW, UI_ROW_H - 4, HIT_CARD_TOGGLE, NULL);
  INT32                          TextX      = ColX + 28;
  INT32                          LblW;
  INT32                          EndX;
  INT32                          ChevW      = 18;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  LabelCol   = R->SearchMatch ? Theme->AccentAmber : (Hover ? Theme->TextSecondary : Theme->TextMuted);

  if (IsSticky) {
    UiFillRect (Canvas, ColX - 4, RowY, ColW + 8, UI_ROW_H, Theme->BgMain);
    UiFillRect (Canvas, ColX, RowY + UI_ROW_H - 1, ColW, 1, Theme->Border);
  }

  if (Hover) {
    UiFillRoundedRectAA (Canvas, ColX, RowY + 2, TogHitW, UI_ROW_H - 4, 6, Theme->BgHover);
  }

  if (R->Role == MSG_REASONING) {
    DrawThinkIcon (Canvas, ColX + 6, RowY + (UI_ROW_H / 2), LabelCol);
  } else {
    DrawPromptIcon (Canvas, ColX + 6, RowY + (UI_ROW_H / 2), LabelCol);
  }

  if (R->Role == MSG_REASONING) {
    AsciiSPrint (LabelBuf, sizeof (LabelBuf), "%a", AgentStr (STRING_TOKEN (STR_CARD_THINKING)));
  } else if (R->Role == MSG_TOOL_CALL) {
    if (AgentAsciiStrniCmp (TitleDisp, "CALL ", 5) == 0) {
      TitleDisp += 5;
    }

    AsciiSPrint (LabelBuf, sizeof (LabelBuf), AgentStr (STRING_TOKEN (STR_CARD_CALL_FMT)), (TitleDisp[0] != '\0') ? TitleDisp : "tool");
  } else {
    if (AgentAsciiStrniCmp (TitleDisp, "RESULT ", 7) == 0) {
      TitleDisp += 7;
    }

    AsciiSPrint (LabelBuf, sizeof (LabelBuf), AgentStr (STRING_TOKEN (STR_CARD_RESULT_FMT)), (TitleDisp[0] != '\0') ? TitleDisp : "tool");
  }

  LblW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, LabelBuf, AsciiStrLen (LabelBuf));
  UiDrawText (
    Canvas,
    &mUi.FontPack,
    UI_FONT_REGULAR,
    TextX,
    RowY + UI_ROW_TEXT_Y,
    LabelBuf,
    TogHitW - ChevW - 36,
    LabelCol
    );
  EndX = TextX + LblW;

  if (R->IsCollapsed && (R->LineStart != NULL) && (R->LineLen > 0) && (ColX + TogHitW - EndX - ChevW > 60)) {
    INT32  PrevMax = ColX + TogHitW - EndX - ChevW - 22;
    INT32  DrawnEnd;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, EndX, RowY + UI_ROW_TEXT_Y, "  \xC2\xB7  ", 24, Theme->TextMuted);
    DrawnEnd = UiDrawTextRange (Canvas, &mUi.FontPack, UI_FONT_REGULAR, EndX + 20, RowY + UI_ROW_TEXT_Y, R->LineStart, R->LineLen, PrevMax, Theme->TextMuted);
    EndX     = DrawnEnd;
  }

  if (EndX + ChevW < ColX + TogHitW) {
    DrawChevron (
      Canvas,
      EndX + 10,
      RowY + (UI_ROW_H / 2),
      R->IsCollapsed ? CHEVRON_DOWN : CHEVRON_UP,
      Hover ? Theme->TextSecondary : Theme->TextMuted
      );
  }

  RegisterHitRectParam (ColX, RowY + 2, TogHitW, UI_ROW_H - 4, HIT_CARD_TOGGLE, NULL, (INT32)R->MsgIdx);
  if (!R->IsCollapsed) {
    INT32    Cx      = ColX + ColW - CopyBtnW;
    BOOLEAN  CpHover = IsHoveredRect (Cx, RowY + 2, CopyBtnW, UI_ROW_H - 4, HIT_CARD_COPY, NULL);
    if (CpHover) {
      UiFillRoundedRectAA (Canvas, Cx, RowY + 2, CopyBtnW, UI_ROW_H - 4, 4, Theme->BgHover);
    }

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, Cx + 7, RowY + UI_ROW_TEXT_Y, CpLbl, CpTxtW + 2, CpHover ? Theme->TextPrimary : Theme->TextMuted);
    RegisterHitRectParam (Cx, RowY + 2, CopyBtnW, UI_ROW_H - 4, HIT_CARD_COPY, NULL, (INT32)R->MsgIdx);
  }
}

STATIC
VOID
RenderChatArea (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  INT32         AreaX;
  INT32         AreaY;
  INT32         AreaW;
  INT32         AreaH;
  INT32         ColX;
  INT32         ColW;
  INT32         CardX;
  INT32         CardW;
  INT32         CardTextX;
  INT32         CardInnerPx;
  INT32         VisibleRows;
  RENDER_ROW    *Rows;
  TABLE_LAYOUT  *Tables;
  CONST CHAR8   **RawStarts;
  UINTN         *RawLens;
  CONST CHAR8   **WrapStarts;
  UINTN         *WrapLens;
  UINTN         MaxRenderRows;
  UINTN         TotalRows;
  UINTN         TableCount;
  UINTN         MsgIdx;
  INTN          StartRow;
  INTN          EndRow;
  INT32         CurY;
  INTN          RIdx;

  AreaX = GetSidebarWidth ();
  AreaY = UI_HEADER_H;
  AreaW = (INT32)mUi.Width - AreaX;
  AreaH = (INT32)mUi.Height - AreaY - UI_COMPOSER_H - UI_STATUS_H;
  mUi.MsgHitCount = 0;
  UiFillRect (Canvas, AreaX, AreaY, AreaW, AreaH, Theme->BgMain);

  GetMainColumnBounds (&ColX, &ColW);
  if (IsSessionEmptyForWelcome () && (AreaH >= 190)) {
    RenderWelcomeEmptyState (Canvas, ColX, ColW, AreaY, AreaY + AreaH, Theme);
    return;
  }

  CardX       = ColX;
  CardW       = ColW;
  CardTextX   = CardX + 14;
  CardInnerPx = CardW - 28;
  if (CardInnerPx < 180) {
    CardInnerPx = 180;
  }

  VisibleRows = (AreaH - 20) / UI_ROW_H;
  if (VisibleRows < 4) {
    VisibleRows = 4;
  }

  MaxRenderRows = 8192;
  Rows       = AllocateZeroPool (MaxRenderRows * sizeof (RENDER_ROW));
  Tables     = AllocateZeroPool (TBL_MAX_TABLES * sizeof (TABLE_LAYOUT));
  RawStarts  = AllocateZeroPool (UI_MAX_RAW_LINES * sizeof (CONST CHAR8 *));
  RawLens    = AllocateZeroPool (UI_MAX_RAW_LINES * sizeof (UINTN));
  WrapStarts = AllocateZeroPool (UI_MAX_WRAP_SEGS * sizeof (CONST CHAR8 *));
  WrapLens   = AllocateZeroPool (UI_MAX_WRAP_SEGS * sizeof (UINTN));
  if ((Rows == NULL) || (Tables == NULL) || (RawStarts == NULL) ||
      (RawLens == NULL) || (WrapStarts == NULL) || (WrapLens == NULL))
  {
    if (Rows != NULL) FreePool (Rows);
    if (Tables != NULL) FreePool (Tables);
    if (RawStarts != NULL) FreePool (RawStarts);
    if (RawLens != NULL) FreePool (RawLens);
    if (WrapStarts != NULL) FreePool (WrapStarts);
    if (WrapLens != NULL) FreePool (WrapLens);
    return;
  }

  TotalRows  = 0;
  TableCount = 0;

  for (MsgIdx = 0; (MsgIdx < mUi.MessageCount) && (TotalRows + 4 < MaxRenderRows); MsgIdx++) {
    UI_MESSAGE       *M = &mUi.Messages[MsgIdx];
    UINTN            RawCnt;
    UINTN            RLine;
    BOOLEAN          InCodeBlock  = FALSE;
    UINTN            CardStartRow;
    UI_FONT_FACE_ID  DefaultFace  = (M->Role == MSG_TOOL_CALL) ? UI_FONT_MONO : UI_FONT_REGULAR;
    BOOLEAN          IsMatch;
    BOOLEAN          CanCollapse;
    BOOLEAN          IsUserBubble = (M->Role == MSG_USER);
    BOOLEAN          IsAiFlow     = (M->Role == MSG_AI);
    BOOLEAN          IsToggleGrp  = (M->Role == MSG_REASONING) || (M->Role == MSG_TOOL_CALL) || (M->Role == MSG_TOOL_RESULT);
    BOOLEAN          IsBoxedCard  = (M->Role == MSG_SYSTEM) || (M->Role == MSG_ERROR);
    INT32            BodyWrapW    = IsAiFlow ? ColW : (IsToggleGrp ? (ColW - 24) : CardInnerPx);

    if (BodyWrapW < 160) {
      BodyWrapW = 160;
    }

    IsMatch = (mUi.SearchQuery[0] != '\0') &&
              ((AgentAsciiStriStr (M->Title, mUi.SearchQuery) != NULL) ||
               ((M->Text != NULL) && (AgentAsciiStriStr (M->Text, mUi.SearchQuery) != NULL)));

    RawCnt = SplitRawLines (M->Text, RawStarts, RawLens, UI_MAX_RAW_LINES);

    if (IsUserBubble) {
      INT32   MaxUserW  = (ColW * 70) / 100;
      INT32   MaxLinePx = 0;
      UINTN   FirstBub  = TotalRows;
      UINTN   Bi;
      UINT16  BubW;

      if (MaxUserW < 180) {
        MaxUserW = 180;
      }

      if (RawCnt == 0) {
        RawStarts[0] = "";
        RawLens[0]   = 0;
        RawCnt       = 1;
      }

      for (RLine = 0; (RLine < RawCnt) && (TotalRows + 2 < MaxRenderRows); RLine++) {
        UINTN  WrapCnt = WrapLinePixelBoundary (
                           UI_FONT_REGULAR,
                           RawStarts[RLine],
                           RawLens[RLine],
                           MaxUserW,
                           FALSE,
                           WrapStarts,
                           WrapLens,
                           UI_MAX_WRAP_SEGS
                           );
        UINTN  Wi;
        for (Wi = 0; (Wi < WrapCnt) && (TotalRows + 2 < MaxRenderRows); Wi++) {
          INT32  Lp = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, WrapStarts[Wi], WrapLens[Wi]);
          if (Lp > MaxLinePx) {
            MaxLinePx = Lp;
          }

          Rows[TotalRows].Role        = MSG_USER;
          Rows[TotalRows].Kind        = ROW_USER_BUBBLE;
          Rows[TotalRows].MsgIdx      = (UINT16)MsgIdx;
          Rows[TotalRows].LineStart   = WrapStarts[Wi];
          Rows[TotalRows].LineLen     = WrapLens[Wi];
          Rows[TotalRows].SearchMatch = IsMatch;
          TotalRows++;
        }
      }

      BubW = (UINT16)(MaxLinePx + 28);
      if (BubW < 56) {
        BubW = 56;
      }

      if ((INT32)BubW > MaxUserW + 28) {
        BubW = (UINT16)(MaxUserW + 28);
      }

      for (Bi = FirstBub; Bi < TotalRows; Bi++) {
        Rows[Bi].BubbleW = BubW;
      }

      if (TotalRows > FirstBub) {
        Rows[FirstBub].IsCardStart  = TRUE;
        Rows[TotalRows - 1].IsCardEnd = TRUE;
      }

      if (TotalRows + 1 < MaxRenderRows) {
        Rows[TotalRows].Kind = ROW_GAP;
        TotalRows++;
      }

      continue;
    }

    CardStartRow = TotalRows;
    if (IsToggleGrp) {
      UINTN  Pi;
      Rows[TotalRows].Role        = M->Role;
      Rows[TotalRows].Kind        = ROW_COLLAPSE_TOGGLE;
      Rows[TotalRows].HeaderTitle = M->Title;
      Rows[TotalRows].MsgIdx      = (UINT16)MsgIdx;
      Rows[TotalRows].IsCollapsed = M->Collapsed;
      Rows[TotalRows].CanCollapse = TRUE;
      Rows[TotalRows].SearchMatch = IsMatch;
      for (Pi = 0; Pi < RawCnt; Pi++) {
        CONST CHAR8  *Ps = RawStarts[Pi];
        UINTN        Pl  = RawLens[Pi];
        while ((Pl > 0) && ((*Ps == ' ') || (*Ps == '\t'))) {
          Ps++;
          Pl--;
        }

        if (Pl > 0) {
          Rows[TotalRows].LineStart = Ps;
          Rows[TotalRows].LineLen   = Pl;
          break;
        }
      }

      TotalRows++;
      if (M->Collapsed) {
        if (TotalRows + 1 < MaxRenderRows) {
          Rows[TotalRows].Kind = ROW_GAP;
          TotalRows++;
        }

        continue;
      }
    } else if (IsBoxedCard) {
      CanCollapse                 = (RawCnt > 4);
      Rows[TotalRows].Role        = M->Role;
      Rows[TotalRows].Kind        = ROW_CARD_HEADER;
      Rows[TotalRows].HeaderTitle = M->Title;
      Rows[TotalRows].MsgIdx      = (UINT16)MsgIdx;
      Rows[TotalRows].IsCollapsed = M->Collapsed;
      Rows[TotalRows].CanCollapse = CanCollapse;
      Rows[TotalRows].InBoxedCard = TRUE;
      Rows[TotalRows].SearchMatch = IsMatch;
      TotalRows++;

      if (M->Collapsed) {
        UINTN  Pi;
        Rows[TotalRows - 1].IsCardEnd = TRUE;
        for (Pi = 0; Pi < RawCnt; Pi++) {
          CONST CHAR8  *Ps = RawStarts[Pi];
          UINTN        Pl  = RawLens[Pi];
          while ((Pl > 0) && ((*Ps == ' ') || (*Ps == '\t'))) {
            Ps++;
            Pl--;
          }

          if (Pl > 0) {
            Rows[TotalRows - 1].LineStart = Ps;
            Rows[TotalRows - 1].LineLen   = Pl;
            break;
          }
        }

        if (TotalRows + 1 < MaxRenderRows) {
          Rows[TotalRows].Kind = ROW_GAP;
          TotalRows++;
        }

        continue;
      }
    }

    RLine = 0;
    while ((RLine < RawCnt) && (TotalRows + 3 < MaxRenderRows)) {
      CONST CHAR8  *Line = RawStarts[RLine];
      UINTN        Len   = RawLens[RLine];
      UINTN        PrevRows = TotalRows;
      UINTN        Ri;

      if (IsCodeFenceLine (Line, Len)) {
        InCodeBlock = !InCodeBlock;
        RLine++;
        continue;
      }

      if (InCodeBlock) {
        AppendWrappedParagraphRows (
          Rows,
          &TotalRows,
          MaxRenderRows,
          M->Role,
          ROW_CODE,
          UI_FONT_MONO,
          BodyWrapW - 24,
          FALSE,
          0,
          Line,
          Len,
          Line + Len,
          WrapStarts,
          WrapLens
          );
        for (Ri = PrevRows; Ri < TotalRows; Ri++) {
          Rows[Ri].InBoxedCard = IsBoxedCard;
          Rows[Ri].MsgIdx      = (UINT16)MsgIdx;
        }

        RLine++;
        continue;
      }

      if ((RLine + 1 < RawCnt) &&
          (TableCount < TBL_MAX_TABLES) &&
          IsPipeLine (Line, Len) &&
          IsPipeSeparatorRow (RawStarts[RLine + 1], RawLens[RLine + 1]))
      {
        TABLE_LAYOUT  *Tbl = &Tables[TableCount];
        UINTN         EndLine = RLine + 2;
        UINTN         ScanLine;
        CONST CHAR8   *CellStarts[TBL_MAX_COLS];
        UINTN         CellLens[TBL_MAX_COLS];
        UINTN         CellCnt;
        UINTN         ColIdx;
        INT32         MaxTblPx;
        INT32         SumPx;

        ZeroMem (Tbl, sizeof (TABLE_LAYOUT));
        while ((EndLine < RawCnt) && IsPipeLine (RawStarts[EndLine], RawLens[EndLine])) {
          EndLine++;
        }

        for (ScanLine = RLine; ScanLine < EndLine; ScanLine++) {
          BOOLEAN          IsHdrScan = (ScanLine == RLine);
          UI_FONT_FACE_ID  MeasFace  = IsHdrScan ? UI_FONT_BOLD : UI_FONT_REGULAR;

          if (ScanLine == RLine + 1) {
            continue;
          }

          CellCnt = SplitPipeCells (RawStarts[ScanLine], RawLens[ScanLine], CellStarts, CellLens, TBL_MAX_COLS);
          if (CellCnt > Tbl->ColCount) {
            Tbl->ColCount = (UINT8)CellCnt;
          }

          for (ColIdx = 0; ColIdx < CellCnt; ColIdx++) {
            INT32  Wpx = MeasureMarkdownCellPx (MeasFace, CellStarts[ColIdx], CellLens[ColIdx], !IsHdrScan);
            if (Wpx < 24) {
              Wpx = 24;
            }

            if ((UINT16)Wpx > Tbl->ColPxW[ColIdx]) {
              Tbl->ColPxW[ColIdx] = (UINT16)Wpx;
            }
          }
        }

        if (Tbl->ColCount > 0) {
          MaxTblPx = BodyWrapW - 2 - (INT32)Tbl->ColCount * 12;
          if (MaxTblPx < (INT32)Tbl->ColCount * 24) {
            MaxTblPx = (INT32)Tbl->ColCount * 24;
          }

          SumPx = 0;
          for (ColIdx = 0; ColIdx < Tbl->ColCount; ColIdx++) {
            SumPx += (INT32)Tbl->ColPxW[ColIdx];
          }

          while (SumPx > MaxTblPx) {
            UINTN   WidestCol = 0;
            UINT16  MinFloor  = 48;
            for (ColIdx = 1; ColIdx < Tbl->ColCount; ColIdx++) {
              if (Tbl->ColPxW[ColIdx] > Tbl->ColPxW[WidestCol]) {
                WidestCol = ColIdx;
              }
            }

            if (Tbl->ColPxW[WidestCol] <= MinFloor) {
              MinFloor = 24;
              if (Tbl->ColPxW[WidestCol] <= MinFloor) {
                break;
              }
            }

            {
              UINT16  Drop = (Tbl->ColPxW[WidestCol] > MinFloor + 8) ? 8 : (Tbl->ColPxW[WidestCol] - MinFloor);
              Tbl->ColPxW[WidestCol] -= Drop;
              SumPx -= (INT32)Drop;
            }
          }

          for (ScanLine = RLine; (ScanLine < EndLine) && (TotalRows + 3 < MaxRenderRows); ScanLine++) {
            BOOLEAN          IsHdrRow   = (ScanLine == RLine);
            UI_FONT_FACE_ID  CellFace   = IsHdrRow ? UI_FONT_BOLD : UI_FONT_REGULAR;
            UINTN            MaxSubRows = 1;
            UINTN            SubIdx;

            if (ScanLine == RLine + 1) {
              continue;
            }

            CellCnt = SplitPipeCells (RawStarts[ScanLine], RawLens[ScanLine], CellStarts, CellLens, TBL_MAX_COLS);
            for (ColIdx = 0; (ColIdx < CellCnt) && (ColIdx < Tbl->ColCount); ColIdx++) {
              if (CellLens[ColIdx] > 0) {
                UINTN  Wcnt = WrapLinePixelBoundary (
                                CellFace,
                                CellStarts[ColIdx],
                                CellLens[ColIdx],
                                (INT32)Tbl->ColPxW[ColIdx],
                                !IsHdrRow,
                                WrapStarts,
                                WrapLens,
                                TBL_MAX_CELL_LINES
                                );
                if (Wcnt > MaxSubRows) {
                  MaxSubRows = Wcnt;
                }
              }
            }

            for (SubIdx = 0; (SubIdx < MaxSubRows) && (TotalRows + 3 < MaxRenderRows); SubIdx++) {
              RENDER_ROW  *Tr = &Rows[TotalRows];
              Tr->Role          = M->Role;
              Tr->Kind          = IsHdrRow ? ROW_TABLE_HDR : ROW_TABLE_ROW;
              Tr->TableIdx      = (UINT8)TableCount;
              Tr->InBoxedCard   = IsBoxedCard;
              Tr->Flag          = IsHdrRow ? FALSE : ((((ScanLine - (RLine + 2)) % 2) != 0));
              Tr->SubRowIdx     = (UINT8)SubIdx;
              Tr->IsTableRowEnd = (SubIdx + 1U == MaxSubRows);
              Tr->LineStart     = RawStarts[ScanLine];
              Tr->LineLen       = RawLens[ScanLine];
              TotalRows++;
            }
          }

          TableCount++;
        }

        RLine = EndLine;
        continue;
      }

      if (IsHrLine (Line, Len)) {
        Rows[TotalRows].Role        = M->Role;
        Rows[TotalRows].Kind        = ROW_HR;
        Rows[TotalRows].InBoxedCard = IsBoxedCard;
        TotalRows++;
        RLine++;
        continue;
      }

      {
        ROW_KIND  HKind;
        UINTN     Strip;
        if (CheckHeadingLine (Line, Len, &HKind, &Strip)) {
          if ((TotalRows > CardStartRow) && (TotalRows + 4 < MaxRenderRows)) {
            RENDER_ROW  *Prev = &Rows[TotalRows - 1];
            if ((Prev->Kind != ROW_GAP) &&
                (Prev->Kind != ROW_HEADING_GAP) &&
                (Prev->Kind != ROW_CARD_HEADER) &&
                (Prev->Kind != ROW_COLLAPSE_TOGGLE) &&
                (Prev->Kind != ROW_H1) &&
                (Prev->Kind != ROW_H2) &&
                (Prev->Kind != ROW_H3) &&
                !((Prev->Kind == ROW_TEXT) && (Prev->LineLen == 0)))
            {
              Rows[TotalRows].Role        = M->Role;
              Rows[TotalRows].Kind        = ROW_HEADING_GAP;
              Rows[TotalRows].InBoxedCard = IsBoxedCard;
              Rows[TotalRows].MsgIdx      = (UINT16)MsgIdx;
              TotalRows++;
            }
          }

          AppendWrappedParagraphRows (
            Rows,
            &TotalRows,
            MaxRenderRows,
            M->Role,
            HKind,
            UI_FONT_BOLD,
            BodyWrapW,
            TRUE,
            0,
            Line + Strip,
            Len - Strip,
            Line + Len,
            WrapStarts,
            WrapLens
            );
          for (Ri = PrevRows; Ri < TotalRows; Ri++) {
            Rows[Ri].InBoxedCard = IsBoxedCard;
          }

          RLine++;
          continue;
        }
      }

      {
        UINTN  Strip;
        if (CheckBulletLine (Line, Len, &Strip)) {
          AppendWrappedParagraphRows (
            Rows,
            &TotalRows,
            MaxRenderRows,
            M->Role,
            ROW_BULLET,
            UI_FONT_REGULAR,
            BodyWrapW - 18,
            TRUE,
            0,
            Line + Strip,
            Len - Strip,
            Line + Len,
            WrapStarts,
            WrapLens
            );
          for (Ri = PrevRows; Ri < TotalRows; Ri++) {
            Rows[Ri].InBoxedCard = IsBoxedCard;
          }

          RLine++;
          continue;
        }
      }

      {
        UINT16  KvSplit;
        if (((M->Role == MSG_TOOL_RESULT) || (M->Role == MSG_SYSTEM)) &&
            FindKvSplit (Line, Len, &KvSplit))
        {
          AppendWrappedParagraphRows (
            Rows,
            &TotalRows,
            MaxRenderRows,
            M->Role,
            ROW_KV,
            UI_FONT_MONO,
            BodyWrapW,
            TRUE,
            KvSplit,
            Line,
            Len,
            Line + Len,
            WrapStarts,
            WrapLens
            );
          for (Ri = PrevRows; Ri < TotalRows; Ri++) {
            Rows[Ri].InBoxedCard = IsBoxedCard;
          }

          RLine++;
          continue;
        }
      }

      if (Len == 0) {
        if ((TotalRows > CardStartRow + (IsAiFlow ? 0U : 1U)) &&
            ((Rows[TotalRows - 1].LineLen > 0) || (Rows[TotalRows - 1].Kind != ROW_TEXT)))
        {
          Rows[TotalRows].Role        = M->Role;
          Rows[TotalRows].Kind        = ROW_TEXT;
          Rows[TotalRows].InBoxedCard = IsBoxedCard;
          Rows[TotalRows].LineLen     = 0;
          TotalRows++;
        }

        RLine++;
        continue;
      }

      AppendWrappedParagraphRows (
        Rows,
        &TotalRows,
        MaxRenderRows,
        M->Role,
        ROW_TEXT,
        DefaultFace,
        BodyWrapW,
        (M->Role != MSG_TOOL_CALL),
        0,
        Line,
        Len,
        Line + Len,
        WrapStarts,
        WrapLens
        );
      for (Ri = PrevRows; Ri < TotalRows; Ri++) {
        Rows[Ri].InBoxedCard = IsBoxedCard;
      }

      RLine++;
    }

    if ((TotalRows > CardStartRow + 1) &&
        (Rows[TotalRows - 1].Kind == ROW_TEXT) &&
        (Rows[TotalRows - 1].LineLen == 0))
    {
      TotalRows--;
    }

    if (IsAiFlow && (TotalRows + 2 < MaxRenderRows)) {
      BOOLEAN  IsLastAiInTurn = TRUE;
      UINTN    ScanIdx;
      for (ScanIdx = MsgIdx + 1; ScanIdx < mUi.MessageCount; ScanIdx++) {
        AGENT_MSG_ROLE  NR = mUi.Messages[ScanIdx].Role;
        if (NR == MSG_USER) {
          break;
        }

        if ((NR == MSG_AI) || (NR == MSG_TOOL_CALL) || (NR == MSG_TOOL_RESULT)) {
          IsLastAiInTurn = FALSE;
          break;
        }
      }

      if (IsLastAiInTurn) {
        Rows[TotalRows].Role        = MSG_AI;
        Rows[TotalRows].Kind        = ROW_MSG_FOOTER;
        Rows[TotalRows].MsgIdx      = (UINT16)MsgIdx;
        Rows[TotalRows].HeaderTitle = M->Title;
        Rows[TotalRows].SearchMatch = IsMatch;
        TotalRows++;
      }
    } else if (IsBoxedCard && (TotalRows > CardStartRow)) {
      Rows[TotalRows - 1].IsCardEnd = TRUE;
    }

    if (TotalRows + 1 < MaxRenderRows) {
      Rows[TotalRows].Kind = ROW_GAP;
      TotalRows++;
    }
  }

  if (mUi.ScrollLinesFromBottom < 0) {
    mUi.ScrollLinesFromBottom = 0;
  }

  if ((INTN)TotalRows <= VisibleRows) {
    mUi.ScrollLinesFromBottom = 0;
    StartRow = 0;
    EndRow   = (INTN)TotalRows;
  } else {
    INTN  MaxScroll = (INTN)TotalRows - VisibleRows;
    if (mUi.ScrollLinesFromBottom > MaxScroll) {
      mUi.ScrollLinesFromBottom = MaxScroll;
    }

    EndRow   = (INTN)TotalRows - mUi.ScrollLinesFromBottom;
    StartRow = EndRow - VisibleRows;
    if (StartRow < 0) {
      StartRow = 0;
    }
  }

  // Anchor newly expanded card's collapse header inside the viewport (at top if long).
  if (mUi.ExpandAnchorMsgIdx >= 0) {
    INTN  TogIdx = -1;
    INTN  ScanI;
    for (ScanI = 0; ScanI < (INTN)TotalRows; ScanI++) {
      if ((Rows[ScanI].Kind == ROW_COLLAPSE_TOGGLE) &&
          (Rows[ScanI].MsgIdx == (UINT16)mUi.ExpandAnchorMsgIdx))
      {
        TogIdx = ScanI;
        break;
      }
    }

    if ((TogIdx >= 0) && ((TogIdx < StartRow) || (TogIdx >= EndRow)) && ((INTN)TotalRows > VisibleRows)) {
      INTN  MaxScroll = (INTN)TotalRows - VisibleRows;
      INTN  WantScroll = (INTN)TotalRows - (TogIdx + VisibleRows);
      if (WantScroll < 0) {
        WantScroll = 0;
      } else if (WantScroll > MaxScroll) {
        WantScroll = MaxScroll;
      }

      mUi.ScrollLinesFromBottom = WantScroll;
      EndRow                    = (INTN)TotalRows - mUi.ScrollLinesFromBottom;
      StartRow                  = EndRow - VisibleRows;
      if (StartRow < 0) {
        StartRow = 0;
      }
    }

    mUi.ExpandAnchorMsgIdx = -1;
  }

  CurY = AreaY + 10;

  // Keep collapse toggle header pinned at top when viewing the body of a long expanded card.
  if ((StartRow > 0) && (StartRow < EndRow)) {
    RENDER_ROW  *TopR = &Rows[StartRow];
    BOOLEAN     InExpandedBody = ((TopR->Role == MSG_REASONING) || (TopR->Role == MSG_TOOL_CALL) || (TopR->Role == MSG_TOOL_RESULT)) &&
                                 (TopR->Kind != ROW_COLLAPSE_TOGGLE);
    if (InExpandedBody) {
      INTN  StickyIdx = -1;
      INTN  BackI;
      for (BackI = StartRow - 1; BackI >= 0; BackI--) {
        if (Rows[BackI].MsgIdx != TopR->MsgIdx) {
          break;
        }

        if (Rows[BackI].Kind == ROW_COLLAPSE_TOGGLE) {
          StickyIdx = BackI;
          break;
        }
      }

      if (StickyIdx >= 0) {
        DrawCollapseToggleRow (Canvas, Theme, &Rows[StickyIdx], ColX, ColW, AreaY + 6, TRUE);
        CurY     = AreaY + 6 + UI_ROW_H + 2;
        StartRow = StartRow + 1;
      }
    }
  }
  for (RIdx = StartRow; RIdx < EndRow; RIdx++) {
    RENDER_ROW                     *R = &Rows[RIdx];
    BOOLEAN                        IsToggleBody = ((R->Role == MSG_REASONING) || (R->Role == MSG_TOOL_CALL) || (R->Role == MSG_TOOL_RESULT)) &&
                                                  (R->Kind != ROW_COLLAPSE_TOGGLE);
    INT32                          BaseX = (R->Role == MSG_AI) ? ColX : (IsToggleBody ? (ColX + 16) : CardTextX);
    INT32                          MaxW  = (R->Role == MSG_AI) ? ColW : (IsToggleBody ? (ColW - 24) : CardInnerPx);
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BaseBg = Theme->BgMain;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  TextFg;

    if (R->Kind == ROW_GAP) {
      CurY += UI_ROW_GAP_H;
      continue;
    }

    if ((R->MsgIdx < mUi.MessageCount) && (mUi.MsgHitCount < ARRAY_SIZE (mUi.MsgHits))) {
      if ((mUi.MsgHitCount > 0) && (mUi.MsgHits[mUi.MsgHitCount - 1].MsgIdx == (INT32)R->MsgIdx)) {
        mUi.MsgHits[mUi.MsgHitCount - 1].YBot = CurY + UI_ROW_H;
      } else {
        mUi.MsgHits[mUi.MsgHitCount].YTop   = CurY;
        mUi.MsgHits[mUi.MsgHitCount].YBot   = CurY + UI_ROW_H;
        mUi.MsgHits[mUi.MsgHitCount].MsgIdx = (INT32)R->MsgIdx;
        mUi.MsgHitCount++;
      }
    }

    if (R->Kind == ROW_HEADING_GAP) {
      if (R->InBoxedCard) {
        BaseBg = (R->Role == MSG_ERROR) ? Theme->BgCardErr : Theme->BgCardSys;
        UiFillRect (Canvas, CardX, CurY, CardW, UI_ROW_GAP_H, BaseBg);
        UiFillRect (Canvas, CardX, CurY, 1, UI_ROW_GAP_H, Theme->Border);
        UiFillRect (Canvas, CardX + CardW - 1, CurY, 1, UI_ROW_GAP_H, Theme->Border);
      } else if (IsToggleBody) {
        UiFillRect (Canvas, ColX + 6, CurY, 2, UI_ROW_GAP_H, Theme->BorderStrong);
      }

      CurY += UI_ROW_GAP_H;
      continue;
    }

    if (R->Kind == ROW_USER_BUBBLE) {
      INT32                          BubW = (INT32)R->BubbleW;
      INT32                          BubX = ColX + ColW - BubW;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BubBg = Theme->BgCardUser;

      if (R->IsCardStart && R->IsCardEnd) {
        UiFillRoundedRectAA (Canvas, BubX, CurY, BubW, UI_ROW_H, 12, BubBg);
      } else if (R->IsCardStart) {
        UiFillRoundedRectAA (Canvas, BubX, CurY, BubW, UI_ROW_H, 12, BubBg);
        UiFillRect (Canvas, BubX, CurY + 12, BubW, UI_ROW_H - 12, BubBg);
      } else if (R->IsCardEnd) {
        UiFillRoundedRectAA (Canvas, BubX, CurY, BubW, UI_ROW_H, 12, BubBg);
        UiFillRect (Canvas, BubX, CurY, BubW, 12, BubBg);
      } else {
        UiFillRect (Canvas, BubX, CurY, BubW, UI_ROW_H, BubBg);
      }

      if (R->SearchMatch && R->IsCardStart) {
        UiDrawRoundedBorderAA (Canvas, BubX, CurY, BubW, UI_ROW_H, 12, Theme->AccentAmber);
      }

      UiDrawTextRange (Canvas, &mUi.FontPack, UI_FONT_REGULAR, BubX + 14, CurY + UI_ROW_TEXT_Y, R->LineStart, R->LineLen, BubW - 24, Theme->TextPrimary);
      CurY += UI_ROW_H;
      continue;
    }

    if (R->Kind == ROW_COLLAPSE_TOGGLE) {
      DrawCollapseToggleRow (Canvas, Theme, R, ColX, ColW, CurY, FALSE);
      CurY += UI_ROW_H;
      continue;
    }

    if (R->Kind == ROW_MSG_FOOTER) {
      CONST CHAR8  *CpLbl   = AgentStr (STRING_TOKEN (STR_BTN_COPY));
      INT32        CpTxtW   = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, CpLbl, AsciiStrLen (CpLbl));
      INT32        CpBtnW   = CpTxtW + 10;
      INT32        CpX      = ColX;
      BOOLEAN      CpHover  = IsHoveredRect (CpX, CurY + 2, CpBtnW, UI_ROW_H - 4, HIT_CARD_COPY, NULL);
      CONST CHAR8  *Model   = (R->HeaderTitle != NULL) ? R->HeaderTitle : "";
      if (CpHover) {
        UiFillRoundedRectAA (Canvas, CpX, CurY + 2, CpBtnW, UI_ROW_H - 4, 4, Theme->BgHover);
      }

      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CpX + 5, CurY + UI_ROW_TEXT_Y, CpLbl, CpTxtW + 2, CpHover ? Theme->TextPrimary : Theme->TextMuted);
      RegisterHitRectParam (CpX, CurY + 2, CpBtnW, UI_ROW_H - 4, HIT_CARD_COPY, NULL, (INT32)R->MsgIdx);

      if (Model[0] != '\0') {
        UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CpX + CpBtnW + 10, CurY + UI_ROW_TEXT_Y, Model, ColW - CpBtnW - 14, R->SearchMatch ? Theme->AccentAmber : Theme->TextMuted);
      }

      CurY += UI_ROW_H;
      continue;
    }

    if (R->InBoxedCard) {
      BaseBg = (R->Role == MSG_ERROR) ? Theme->BgCardErr : Theme->BgCardSys;
      if ((R->Kind == ROW_CARD_HEADER) && R->IsCardEnd) {
        UiFillRoundedRectAA (Canvas, CardX, CurY, CardW, UI_ROW_H, 8, BaseBg);
        UiDrawRoundedBorderAA (Canvas, CardX, CurY, CardW, UI_ROW_H, 8, Theme->Border);
      } else if (R->Kind == ROW_CARD_HEADER) {
        UiFillRoundedRectAA (Canvas, CardX, CurY, CardW, UI_ROW_H, 8, BaseBg);
        UiFillRect (Canvas, CardX, CurY + 8, CardW, UI_ROW_H - 8, BaseBg);
        UiDrawRoundedBorderAA (Canvas, CardX, CurY, CardW, UI_ROW_H, 8, Theme->Border);
        UiFillRect (Canvas, CardX + 1, CurY + UI_ROW_H - 8, CardW - 2, 8, BaseBg);
        UiFillRect (Canvas, CardX, CurY + 8, 1, UI_ROW_H - 8, Theme->Border);
        UiFillRect (Canvas, CardX + CardW - 1, CurY + 8, 1, UI_ROW_H - 8, Theme->Border);
      } else if (R->IsCardEnd) {
        UiFillRoundedRectAA (Canvas, CardX, CurY, CardW, UI_ROW_H, 8, BaseBg);
        UiFillRect (Canvas, CardX, CurY, CardW, UI_ROW_H - 8, BaseBg);
        UiDrawRoundedBorderAA (Canvas, CardX, CurY, CardW, UI_ROW_H, 8, Theme->Border);
        UiFillRect (Canvas, CardX + 1, CurY, CardW - 2, 8, BaseBg);
        UiFillRect (Canvas, CardX, CurY, 1, UI_ROW_H - 8, Theme->Border);
        UiFillRect (Canvas, CardX + CardW - 1, CurY, 1, UI_ROW_H - 8, Theme->Border);
      } else {
        UiFillRect (Canvas, CardX, CurY, CardW, UI_ROW_H, BaseBg);
        UiFillRect (Canvas, CardX, CurY, 1, UI_ROW_H, Theme->Border);
        UiFillRect (Canvas, CardX + CardW - 1, CurY, 1, UI_ROW_H, Theme->Border);
      }
    } else if (IsToggleBody) {
      UiFillRect (Canvas, ColX + 6, CurY, 2, UI_ROW_H, Theme->BorderStrong);
    }

    TextFg = (R->Role == MSG_ERROR) ? Theme->AccentRed : (IsToggleBody ? Theme->TextSecondary : Theme->TextPrimary);

    if (R->Kind == ROW_CARD_HEADER) {
      CONST CHAR8  *TitleDisp = (R->HeaderTitle != NULL) ? R->HeaderTitle : ((R->Role == MSG_ERROR) ? "ERROR" : "INFO");
      CONST CHAR8  *CpLbl     = AgentStr (STRING_TOKEN (STR_BTN_COPY));
      INT32        CpTxtW     = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, CpLbl, AsciiStrLen (CpLbl));
      INT32        CpBtnW     = CpTxtW + 14;
      CONST CHAR8  *TogLbl    = R->IsCollapsed ? AgentStr (STRING_TOKEN (STR_BTN_EXPAND)) : AgentStr (STRING_TOKEN (STR_BTN_COLLAPSE));
      INT32        TogTxtW    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, TogLbl, AsciiStrLen (TogLbl));
      INT32        TogBtnW    = TogTxtW + 14;
      INT32        BtnsLeftX  = CardX + CardW - 12 - CpBtnW - (R->CanCollapse ? (TogBtnW + 4) : 0);
      INT32        AvailTitleW = BtnsLeftX - CardTextX - 6;
      INT32        Tw;
      INT32        BtnX = CardX + CardW - 10;
      BOOLEAN      CpHover;

      Tw = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_BOLD, TitleDisp, AsciiStrLen (TitleDisp));
      if (AvailTitleW > 12) {
        UiDrawText (
          Canvas,
          &mUi.FontPack,
          UI_FONT_BOLD,
          CardTextX,
          CurY + UI_ROW_TEXT_Y,
          TitleDisp,
          AvailTitleW,
          R->SearchMatch ? Theme->AccentAmber : ((R->Role == MSG_ERROR) ? Theme->AccentRed : Theme->TextSecondary)
          );
        if (Tw > AvailTitleW) {
          Tw = AvailTitleW;
        }
      }

      if (R->IsCollapsed && (R->LineStart != NULL) && (R->LineLen > 0) && (BtnsLeftX - (CardTextX + Tw + 12) > 48)) {
        UiDrawTextRange (
          Canvas,
          &mUi.FontPack,
          UI_FONT_REGULAR,
          CardTextX + Tw + 12,
          CurY + UI_ROW_TEXT_Y,
          R->LineStart,
          R->LineLen,
          BtnsLeftX - (CardTextX + Tw + 12),
          Theme->TextMuted
          );
      }

      BtnX   -= CpBtnW;
      CpHover = IsHoveredRect (BtnX, CurY + 2, CpBtnW, UI_ROW_H - 4, HIT_CARD_COPY, NULL);
      if (CpHover) {
        UiFillRoundedRectAA (Canvas, BtnX, CurY + 2, CpBtnW, UI_ROW_H - 4, 4, Theme->BgHover);
      }

      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, BtnX + 7, CurY + UI_ROW_TEXT_Y, CpLbl, CpTxtW + 2, CpHover ? Theme->TextPrimary : Theme->TextMuted);
      RegisterHitRectParam (BtnX, CurY + 2, CpBtnW, UI_ROW_H - 4, HIT_CARD_COPY, NULL, (INT32)R->MsgIdx);

      if (R->CanCollapse) {
        BOOLEAN  TogHover;
        BtnX    -= (TogBtnW + 4);
        TogHover = IsHoveredRect (BtnX, CurY + 2, TogBtnW, UI_ROW_H - 4, HIT_CARD_TOGGLE, NULL);
        if (TogHover) {
          UiFillRoundedRectAA (Canvas, BtnX, CurY + 2, TogBtnW, UI_ROW_H - 4, 4, Theme->BgHover);
        }

        UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, BtnX + 7, CurY + UI_ROW_TEXT_Y, TogLbl, TogTxtW + 2, TogHover ? Theme->TextPrimary : Theme->TextMuted);
        RegisterHitRectParam (BtnX, CurY + 2, TogBtnW, UI_ROW_H - 4, HIT_CARD_TOGGLE, NULL, (INT32)R->MsgIdx);
      }
    } else if ((R->Kind == ROW_H1) || (R->Kind == ROW_H2) || (R->Kind == ROW_H3)) {
      DrawStyledInlineText (Canvas, BaseX, CurY + UI_ROW_TEXT_Y, R->LineStart, R->LineLen, MaxW, Theme->TextPrimary, TRUE, R->StartBold, TRUE, UI_FONT_BOLD, R->ParaEnd, Theme);
      if (R->Flag) {
        UiFillRect (Canvas, BaseX, CurY + UI_ROW_H - 3, MaxW - 8, 1, Theme->Border);
      }
    } else if (R->Kind == ROW_BULLET) {
      if (R->Flag) {
        UiFillCircleAA (Canvas, BaseX + 6, CurY + UI_ROW_TEXT_Y + 7, 2, Theme->TextMuted);
      }

      DrawStyledInlineText (Canvas, BaseX + 16, CurY + UI_ROW_TEXT_Y, R->LineStart, R->LineLen, MaxW - 16, TextFg, FALSE, R->StartBold, TRUE, UI_FONT_REGULAR, R->ParaEnd, Theme);
    } else if (R->Kind == ROW_CODE) {
      BOOLEAN  CodeStart = (RIdx == 0) ||
                           (Rows[RIdx - 1].Kind != ROW_CODE) ||
                           (Rows[RIdx - 1].MsgIdx != R->MsgIdx) ||
                           (Rows[RIdx - 1].InBoxedCard != R->InBoxedCard);
      BOOLEAN  CodeEnd   = (RIdx + 1 >= (INTN)TotalRows) ||
                           (Rows[RIdx + 1].Kind != ROW_CODE) ||
                           (Rows[RIdx + 1].MsgIdx != R->MsgIdx) ||
                           (Rows[RIdx + 1].InBoxedCard != R->InBoxedCard);

      if (CodeStart && CodeEnd) {
        UiFillRoundedRectAA (Canvas, BaseX, CurY, MaxW, UI_ROW_H, 8, Theme->BgCode);
        UiDrawRoundedBorderAA (Canvas, BaseX, CurY, MaxW, UI_ROW_H, 8, Theme->Border);
      } else if (CodeStart) {
        UiFillRoundedRectAA (Canvas, BaseX, CurY, MaxW, UI_ROW_H, 8, Theme->BgCode);
        UiFillRect (Canvas, BaseX, CurY + 8, MaxW, UI_ROW_H - 8, Theme->BgCode);
        UiDrawRoundedBorderAA (Canvas, BaseX, CurY, MaxW, UI_ROW_H, 8, Theme->Border);
        UiFillRect (Canvas, BaseX + 1, CurY + UI_ROW_H - 8, MaxW - 2, 8, Theme->BgCode);
        UiFillRect (Canvas, BaseX, CurY + 8, 1, UI_ROW_H - 8, Theme->Border);
        UiFillRect (Canvas, BaseX + MaxW - 1, CurY + 8, 1, UI_ROW_H - 8, Theme->Border);
      } else if (CodeEnd) {
        UiFillRoundedRectAA (Canvas, BaseX, CurY, MaxW, UI_ROW_H, 8, Theme->BgCode);
        UiFillRect (Canvas, BaseX, CurY, MaxW, UI_ROW_H - 8, Theme->BgCode);
        UiDrawRoundedBorderAA (Canvas, BaseX, CurY, MaxW, UI_ROW_H, 8, Theme->Border);
        UiFillRect (Canvas, BaseX + 1, CurY, MaxW - 2, 8, Theme->BgCode);
        UiFillRect (Canvas, BaseX, CurY, 1, UI_ROW_H - 8, Theme->Border);
        UiFillRect (Canvas, BaseX + MaxW - 1, CurY, 1, UI_ROW_H - 8, Theme->Border);
      } else {
        UiFillRect (Canvas, BaseX, CurY, MaxW, UI_ROW_H, Theme->BgCode);
        UiFillRect (Canvas, BaseX, CurY, 1, UI_ROW_H, Theme->Border);
        UiFillRect (Canvas, BaseX + MaxW - 1, CurY, 1, UI_ROW_H, Theme->Border);
      }

      DrawStyledInlineText (Canvas, BaseX + 12, CurY + UI_ROW_TEXT_Y, R->LineStart, R->LineLen, MaxW - 24, Theme->CodeText, FALSE, FALSE, FALSE, UI_FONT_MONO, NULL, Theme);
    } else if (R->Kind == ROW_HR) {
      UiFillRect (Canvas, BaseX, CurY + (UI_ROW_H / 2), MaxW - 4, 1, Theme->Border);
    } else if (R->Kind == ROW_KV) {
      UINTN  KeyLen = R->SplitPos;
      INT32  CurX   = BaseX;
      CurX = UiDrawTextRange (Canvas, &mUi.FontPack, UI_FONT_MONO, CurX, CurY + UI_ROW_TEXT_Y, R->LineStart, KeyLen, MaxW, Theme->TextPrimary);
      CurX = UiDrawTextRange (Canvas, &mUi.FontPack, UI_FONT_MONO, CurX, CurY + UI_ROW_TEXT_Y, " : ", 3, MaxW, Theme->TextMuted);
      if (R->LineLen > KeyLen + 3) {
        DrawStyledInlineText (
          Canvas,
          CurX,
          CurY + UI_ROW_TEXT_Y,
          R->LineStart + KeyLen + 3,
          R->LineLen - KeyLen - 3,
          BaseX + MaxW - CurX,
          TextFg,
          FALSE,
          R->StartBold,
          TRUE,
          UI_FONT_MONO,
          R->ParaEnd,
          Theme
          );
      }
    } else if ((R->Kind == ROW_TABLE_HDR) || (R->Kind == ROW_TABLE_ROW)) {
      RenderTableRow (Canvas, BaseX, CurY, R, &Tables[R->TableIdx], BaseBg, Theme);
    } else if (R->LineLen > 0) {
      UI_FONT_FACE_ID  Face = (R->Role == MSG_TOOL_CALL) ? UI_FONT_MONO : UI_FONT_REGULAR;
      DrawStyledInlineText (Canvas, BaseX, CurY + UI_ROW_TEXT_Y, R->LineStart, R->LineLen, MaxW, TextFg, FALSE, R->StartBold, (R->Role != MSG_TOOL_CALL), Face, R->ParaEnd, Theme);
    }

    CurY += UI_ROW_H;
  }

  // Minimal scrollbar track & thumb
  if ((INTN)TotalRows > VisibleRows) {
    INT32  TrackH = AreaH - 16;
    INT32  ThumbH = (INT32)(((INTN)TrackH * VisibleRows) / (INTN)TotalRows);
    INT32  ThumbY;
    if (ThumbH < 24) {
      ThumbH = 24;
    }

    ThumbY = AreaY + 8 + (INT32)(((INTN)(TrackH - ThumbH) * StartRow) / ((INTN)TotalRows - VisibleRows));
    UiFillRoundedRectAA (Canvas, AreaX + AreaW - 8, AreaY + 8, 4, TrackH, 2, Theme->BgCanvas);
    UiFillRoundedRectAA (Canvas, AreaX + AreaW - 8, ThumbY, 4, ThumbH, 2, Theme->BorderStrong);
  }

  FreePool (Rows);
  FreePool (Tables);
  FreePool (RawStarts);
  FreePool (RawLens);
  FreePool (WrapStarts);
  FreePool (WrapLens);
}

STATIC
VOID
RenderComposer (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  INT32        CompX = GetSidebarWidth ();
  INT32        CompY = (INT32)mUi.Height - UI_STATUS_H - UI_COMPOSER_H;
  INT32        CompW = (INT32)mUi.Width - CompX;
  INT32        CardX;
  INT32        CardW;
  INT32        CardY;
  INT32        CardH;
  INT32        CtrlY;
  CONST CHAR8  *VisibleText;
  INT32        TextEndX;

  UiFillRect (Canvas, CompX, CompY, CompW, UI_COMPOSER_H, Theme->BgMain);

  GetMainColumnBounds (&CardX, &CardW);
  CardH = 88;
  CardY = CompY + 6;
  CtrlY = CardY + CardH - 36;
  mUi.CompX = CardX;
  mUi.CompY = CardY;
  mUi.CompW = CardW;
  mUi.CompH = CardH;

  // Soft outer halo + crisp floating rounded card
  UiFillRoundedRectAA (Canvas, CardX - 1, CardY - 1, CardW + 2, CardH + 2, 15, Theme->BgCanvas);
  UiFillRoundedRectAA (Canvas, CardX, CardY, CardW, CardH, 14, Theme->BgInput);
  UiDrawRoundedBorderAA (Canvas, CardX, CardY, CardW, CardH, 14, Theme->BorderStrong);

  // Input text row
  RegisterHitRect (CardX + 12, CardY + 6, CardW - 24, 38, HIT_INPUT_BOX, NULL);
  mUi.InputTextX = CardX + 16;

  if ((mUi.CurrentInputLen == 0) && !(mUi.Ime.Enabled && (mUi.Ime.PreeditLen > 0))) {
    mUi.CurrentCursorPos = 0;
    mUi.InputViewOffset  = 0;
    UiDrawText (
      Canvas,
      &mUi.FontPack,
      UI_FONT_REGULAR,
      CardX + 16,
      CardY + 12,
      AgentStr (STRING_TOKEN (STR_INPUT_PLACEHOLDER)),
      CardW - 32,
      Theme->TextMuted
      );
    TextEndX = CardX + 16;
  } else {
    INT32    MaxTxtW    = CardW - 32;
    BOOLEAN  HasPreedit = mUi.Ime.Enabled && (mUi.Ime.PreeditLen > 0);
    CHAR8    InlineBuf[UI_INPUT_MAX + UI_IME_MAX_PREEDIT * 2 + 4];
    UINTN    PreStart   = 0;
    UINTN    PreEnd     = 0;
    UINTN    DrawLen;
    UINTN    DrawCur;

    if (mUi.CurrentCursorPos > mUi.CurrentInputLen) {
      mUi.CurrentCursorPos = mUi.CurrentInputLen;
    }

    if (HasPreedit) {
      CONST CHAR8  *PreDisp = (mUi.Ime.SegDisplay[0] != '\0') ? mUi.Ime.SegDisplay : mUi.Ime.Preedit;
      UINTN        PreLen   = AsciiStrLen (PreDisp);
      UINTN        TailLen  = mUi.CurrentInputLen - mUi.CurrentCursorPos;
      if ((mUi.CurrentInputLen + PreLen + 2) < sizeof (InlineBuf)) {
        if (mUi.CurrentCursorPos > 0) {
          CopyMem (InlineBuf, mUi.CurrentInput, mUi.CurrentCursorPos);
        }

        PreStart = mUi.CurrentCursorPos;
        CopyMem (InlineBuf + PreStart, PreDisp, PreLen);
        PreEnd = PreStart + PreLen;
        if (TailLen > 0) {
          CopyMem (InlineBuf + PreEnd, mUi.CurrentInput + mUi.CurrentCursorPos, TailLen);
        }

        DrawLen            = PreEnd + TailLen;
        InlineBuf[DrawLen] = '\0';
        DrawCur            = PreEnd;
      } else {
        HasPreedit = FALSE;
        CopyMem (InlineBuf, mUi.CurrentInput, mUi.CurrentInputLen + 1);
        DrawLen = mUi.CurrentInputLen;
        DrawCur = mUi.CurrentCursorPos;
      }
    } else {
      CopyMem (InlineBuf, mUi.CurrentInput, mUi.CurrentInputLen + 1);
      DrawLen = mUi.CurrentInputLen;
      DrawCur = mUi.CurrentCursorPos;
    }

    if (mUi.InputViewOffset > DrawLen) {
      mUi.InputViewOffset = DrawLen;
    }

    while ((mUi.InputViewOffset > 0) && (((UINT8)InlineBuf[mUi.InputViewOffset] & 0xC0U) == 0x80U)) {
      mUi.InputViewOffset--;
    }

    if (DrawCur < mUi.InputViewOffset) {
      mUi.InputViewOffset = DrawCur;
    }

    while (mUi.InputViewOffset > 0) {
      UINTN  PrevOff = Utf8PrevCharPos (InlineBuf, mUi.InputViewOffset);
      if (UiMeasureTextRangePx (
            &mUi.FontPack,
            UI_FONT_REGULAR,
            InlineBuf + PrevOff,
            DrawCur - PrevOff
            ) > MaxTxtW)
      {
        break;
      }

      mUi.InputViewOffset = PrevOff;
    }

    while ((mUi.InputViewOffset < DrawCur) &&
           (UiMeasureTextRangePx (
              &mUi.FontPack,
              UI_FONT_REGULAR,
              InlineBuf + mUi.InputViewOffset,
              DrawCur - mUi.InputViewOffset
              ) > MaxTxtW))
    {
      mUi.InputViewOffset = Utf8NextCharPos (InlineBuf, DrawLen, mUi.InputViewOffset);
    }

    VisibleText = InlineBuf + mUi.InputViewOffset;
    if (HasPreedit && (PreEnd > mUi.InputViewOffset)) {
      INT32  SegX0 = CardX + 16;
      INT32  SegX1;
      UINTN  VisPreStart = (PreStart > mUi.InputViewOffset) ? PreStart : mUi.InputViewOffset;
      if (VisPreStart > mUi.InputViewOffset) {
        SegX0 += UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, InlineBuf + mUi.InputViewOffset, VisPreStart - mUi.InputViewOffset);
      }

      SegX1 = SegX0 + UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, InlineBuf + VisPreStart, PreEnd - VisPreStart);
      if (SegX1 > CardX + CardW - 16) {
        SegX1 = CardX + CardW - 16;
      }

      if (SegX1 > SegX0) {
        UiFillRoundedRectAA (Canvas, SegX0 - 1, CardY + 10, (SegX1 - SegX0) + 2, 21, 4, Theme->BgHover);
        UiFillRect (Canvas, SegX0, CardY + 30, SegX1 - SegX0, 2, Theme->Primary);
      }
    }

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CardX + 16, CardY + 12, VisibleText, MaxTxtW, Theme->TextPrimary);
    TextEndX = CardX + 16 + UiMeasureTextRangePx (
                             &mUi.FontPack,
                             UI_FONT_REGULAR,
                             InlineBuf + mUi.InputViewOffset,
                             DrawCur - mUi.InputViewOffset
                             );
  }

  if ((!mUi.KbFocus.Active) && (TextEndX <= CardX + CardW - 18)) {
    UiFillRect (Canvas, TextEndX + 1, CardY + 11, 2, 18, Theme->Primary);
  }

  // Bottom-left: Execution policy pill (+ optional read-only pill)
  {
    CONST CHAR8  *PolLbl = mUi.AutoApprove
                           ? AgentStr (STRING_TOKEN (STR_POLICY_AUTO))
                           : AgentStr (STRING_TOKEN (STR_POLICY_ASK));
    INT32        PolW   = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, PolLbl, AsciiStrLen (PolLbl)) + 32;
    INT32        PolX   = CardX + 12;
    BOOLEAN      Hover  = IsHoveredRect (PolX, CtrlY, PolW, 26, HIT_CONFIRM_TOGGLE, NULL);

    UiFillRoundedRectAA (Canvas, PolX, CtrlY, PolW, 26, 13, (Hover || mUi.AutoApprove) ? Theme->BgHover : Theme->BgInput);
    UiDrawRoundedBorderAA (Canvas, PolX, CtrlY, PolW, 26, 13, Theme->Border);
    UiFillCircleAA (Canvas, PolX + 12, CtrlY + 13, 3, mUi.AutoApprove ? Theme->AccentAmber : Theme->TextMuted);
    UiDrawText (
      Canvas,
      &mUi.FontPack,
      UI_FONT_REGULAR,
      PolX + 21,
      CtrlY + 5,
      PolLbl,
      PolW - 26,
      mUi.AutoApprove ? Theme->TextPrimary : Theme->TextSecondary
      );
    RegisterHitRect (PolX, CtrlY, PolW, 26, HIT_CONFIRM_TOGGLE, NULL);

    if (mUi.Config.ReadOnlyMode) {
      CONST CHAR8  *RoLbl  = AgentStr (STRING_TOKEN (STR_BADGE_RO));
      INT32        RoTxtW  = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, RoLbl, AsciiStrLen (RoLbl));
      INT32        RoX     = PolX + PolW + 8;
      INT32        RoW     = RoTxtW + 20;
      BOOLEAN      RoHover = IsHoveredRect (RoX, CtrlY, RoW, 26, HIT_RO_TOGGLE, NULL);
      UiFillRoundedRectAA (Canvas, RoX, CtrlY, RoW, 26, 13, RoHover ? Theme->BgHover : Theme->BgPill);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, RoX + 10, CtrlY + 5, RoLbl, RoTxtW + 2, Theme->TextSecondary);
      RegisterHitRect (RoX, CtrlY, RoW, 26, HIT_RO_TOGGLE, NULL);
      PolX = RoX;
      PolW = RoW;
    }

    if (mUi.HasQueuedPrompt && (mUi.QueuedPrompt[0] != '\0')) {
      CHAR8    Preview[32];
      CHAR8    QBuf[96];
      UINTN    PreLen;
      INT32    Qx = PolX + PolW + 8;
      INT32    MaxQw = (CardX + CardW - 220) - Qx;
      INT32    Qw;
      BOOLEAN  QHover;

      PreLen = AgentUtf8SafeTruncLen (mUi.QueuedPrompt, 18U);
      CopyMem (Preview, mUi.QueuedPrompt, PreLen);
      Preview[PreLen] = '\0';
      if (AsciiStrLen (mUi.QueuedPrompt) > PreLen) {
        AsciiSPrint (QBuf, sizeof (QBuf), AgentStr (STRING_TOKEN (STR_QUEUED_PREFIX_FMT)), Preview);
      } else {
        AsciiSPrint (QBuf, sizeof (QBuf), AgentStr (STRING_TOKEN (STR_QUEUED_PREFIX_FMT)), Preview);
      }

      if (MaxQw >= 70) {
        Qw = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, QBuf, AsciiStrLen (QBuf)) + 16;
        if (Qw > MaxQw) {
          Qw = MaxQw;
        }

        QHover = IsHoveredRect (Qx, CtrlY, Qw, 26, HIT_QUEUED_CANCEL, NULL);
        UiFillRoundedRectAA (Canvas, Qx, CtrlY, Qw, 26, 13, QHover ? Theme->BgHover : Theme->BgPill);
        UiDrawRoundedBorderAA (Canvas, Qx, CtrlY, Qw, 26, 13, Theme->AccentAmber);
        UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, Qx + 8, CtrlY + 5, QBuf, Qw - 14, Theme->AccentAmber);
        RegisterHitRect (Qx, CtrlY, Qw, 26, HIT_QUEUED_CANCEL, NULL);
      }
    }
  }

  // Bottom-right: Circular Send (up arrow) / Stop (square) button + Model picker pill
  {
    INT32        BtnSize  = 30;
    INT32        BtnX     = CardX + CardW - 12 - BtnSize;
    INT32        BtnY     = CardY + CardH - 10 - BtnSize;
    INT32        Cx       = BtnX + 15;
    INT32        Cy       = BtnY + 15;
    CONST CHAR8  *ModelName = mUi.Config.Model;
    CONST CHAR8  *ReasonLbl = AgentReasoningEffortLabel (mUi.Config.ReasoningEffort);
    INT32        NameW;
    INT32        ReasonW;
    INT32        MaxModelW;
    INT32        AvailNameW;
    INT32        DrawnNameEnd;
    INT32        ModelW;
    INT32        ModelX;
    BOOLEAN      ModHover;

    if (mUi.IsBusy) {
      BOOLEAN  StopHover = IsHoveredRect (BtnX, BtnY, BtnSize, BtnSize, HIT_BTN_STOP, NULL);
      UiFillCircleAA (Canvas, Cx, Cy, 15, Theme->AccentRed);
      if (StopHover) {
        UiDrawRoundedBorderAA (Canvas, BtnX - 1, BtnY - 1, BtnSize + 2, BtnSize + 2, 16, Theme->BorderStrong);
      }

      UiFillRoundedRectAA (Canvas, BtnX + 10, BtnY + 10, 10, 10, 2, Theme->PrimaryText);
      RegisterHitRect (BtnX, BtnY, BtnSize, BtnSize, HIT_BTN_STOP, NULL);
    } else {
      BOOLEAN                        SendHover = IsHoveredRect (BtnX, BtnY, BtnSize, BtnSize, HIT_BTN_SEND, NULL);
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL  BgCol     = (mUi.CurrentInputLen > 0)
                                                 ? (SendHover ? Theme->PrimaryHover : Theme->Primary)
                                                 : Theme->ToggleOff;
      UiFillCircleAA (Canvas, Cx, Cy, 15, BgCol);
      // Upward arrow drawn cleanly in pixels
      UiFillRect (Canvas, Cx - 1, Cy - 5, 2, 11, Theme->PrimaryText);
      UiFillRect (Canvas, Cx - 2, Cy - 4, 4, 2, Theme->PrimaryText);
      UiFillRect (Canvas, Cx - 4, Cy - 2, 2, 2, Theme->PrimaryText);
      UiFillRect (Canvas, Cx + 2, Cy - 2, 2, 2, Theme->PrimaryText);
      UiFillRect (Canvas, Cx - 5, Cy - 1, 2, 2, Theme->PrimaryText);
      UiFillRect (Canvas, Cx + 3, Cy - 1, 2, 2, Theme->PrimaryText);
      RegisterHitRect (BtnX, BtnY, BtnSize, BtnSize, HIT_BTN_SEND, NULL);
    }

    NameW     = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, ModelName, AsciiStrLen (ModelName));
    ReasonW   = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, ReasonLbl, AsciiStrLen (ReasonLbl));
    MaxModelW = (CardW * 55) / 100;
    ModelW    = NameW + 6 + ReasonW + 34;
    if (ModelW > MaxModelW) {
      ModelW = MaxModelW;
    }

    if (ModelW < ReasonW + 44) {
      ModelW = ReasonW + 44;
    }

    AvailNameW    = ModelW - 34 - 6 - ReasonW;
    if (AvailNameW < 20) {
      AvailNameW = 20;
    }

    ModelX        = BtnX - 10 - ModelW;
    mUi.ModelBtnX = ModelX;
    mUi.ModelBtnY = CtrlY;
    mUi.ModelBtnW = ModelW;
    ModHover      = mUi.ModelPopupOpen ||
                    IsHoveredRect (ModelX, CtrlY, ModelW, 26, HIT_MODEL_PICKER, NULL) ||
                    IsKbFocusTarget (HIT_MODEL_PICKER, 0, NULL);
    if (ModHover) {
      UiFillRoundedRectAA (Canvas, ModelX, CtrlY, ModelW, 26, 13, Theme->BgHover);
    }

    DrawnNameEnd = UiDrawTextRange (
                     Canvas,
                     &mUi.FontPack,
                     UI_FONT_REGULAR,
                     ModelX + 10,
                     CtrlY + 5,
                     ModelName,
                     AsciiStrLen (ModelName),
                     AvailNameW,
                     ModHover ? Theme->TextPrimary : Theme->TextSecondary
                     );
    UiDrawText (
      Canvas,
      &mUi.FontPack,
      UI_FONT_REGULAR,
      DrawnNameEnd + 6,
      CtrlY + 5,
      ReasonLbl,
      ReasonW + 4,
      Theme->TextMuted
      );
    DrawChevron (
      Canvas,
      ModelX + ModelW - 14,
      CtrlY + 13,
      mUi.ModelPopupOpen ? CHEVRON_UP : CHEVRON_DOWN,
      Theme->TextMuted
      );
    RegisterHitRect (ModelX, CtrlY, ModelW, 26, HIT_MODEL_PICKER, NULL);
  }
}

STATIC
VOID
RenderImePopup (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  INT32  CompX;
  INT32  CompY;
  INT32  CompW;
  INT32  PopX;
  INT32  PopY;
  INT32  PopW;
  INT32  PopH;
  INT32  Row1Y;
  INT32  Row2Y;
  INT32  BadgeW;
  INT32  PrevX;
  INT32  NextX;
  INT32        CandX;
  UINTN        Idx;
  UINTN        VisCount = 0;
  BOOLEAN      HasPrev;
  BOOLEAN      HasNext;
  CONST CHAR8  *PreDisp;
  CHAR8        PgBuf[24];
  INT32        PgW = 0;

  if (!mUi.Ime.Enabled || (mUi.Ime.PreeditLen == 0)) {
    mUi.ImePopW = 0;
    mUi.ImePopH = 0;
    return;
  }

  GetMainColumnBounds (&PopX, &PopW);
  CompY = (INT32)mUi.Height - UI_STATUS_H - UI_COMPOSER_H + 6;
  PopH  = 66;
  PopY  = CompY - PopH - 8;
  mUi.ImePopX = PopX;
  mUi.ImePopY = PopY;
  mUi.ImePopW = PopW;
  mUi.ImePopH = PopH;

  UiFillRoundedRectAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BgMain);
  UiDrawRoundedBorderAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BorderStrong);

  (VOID)CompX;
  (VOID)CompW;

  Row1Y = PopY + 7;
  Row2Y = PopY + 34;

  // Row 1: Segmented preedit pill + shortcut hint + page counter + page buttons
  PreDisp = (mUi.Ime.SegDisplay[0] != '\0') ? mUi.Ime.SegDisplay : mUi.Ime.Preedit;
  BadgeW  = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_BOLD, PreDisp, AsciiStrLen (PreDisp)) + 18;
  if (BadgeW < 44) {
    BadgeW = 44;
  }

  if (BadgeW > PopW / 2) {
    BadgeW = PopW / 2;
  }

  UiFillRoundedRectAA (Canvas, PopX + 10, Row1Y, BadgeW, 22, 6, Theme->Primary);
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + 19, Row1Y + 3, PreDisp, BadgeW - 14, Theme->PrimaryText);

  HasPrev = (mUi.Ime.PageStart > 0);
  HasNext = (mUi.Ime.PageStart + ((mUi.Ime.VisibleOnPage > 0) ? mUi.Ime.VisibleOnPage : UI_IME_PAGE_SIZE) < mUi.Ime.CandCount);

  NextX = PopX + PopW - 36;
  PrevX = NextX - 30;
  PgBuf[0] = '\0';
  if (mUi.Ime.CandCount > UI_IME_PAGE_SIZE) {
    UINTN  Step    = (mUi.Ime.VisibleOnPage > 0) ? mUi.Ime.VisibleOnPage : UI_IME_PAGE_SIZE;
    UINTN  CurPg   = mUi.Ime.PageStackDepth + 1U;
    UINTN  TotPg   = (mUi.Ime.CandCount + Step - 1U) / Step;
    if (TotPg < CurPg) { TotPg = CurPg; }
    AsciiSPrint (PgBuf, sizeof (PgBuf), "%u/%u", (UINT32)CurPg, (UINT32)TotPg);
    PgW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_MONO, PgBuf, AsciiStrLen (PgBuf)) + 8;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, PrevX - PgW - 2, Row1Y + 3, PgBuf, PgW, Theme->TextMuted);
  }

  {
    INT32  HintAvail = (PrevX - PgW - 10) - (PopX + 18 + BadgeW);
    if (HintAvail > 80) {
      UiDrawText (
        Canvas,
        &mUi.FontPack,
        UI_FONT_REGULAR,
        PopX + 18 + BadgeW,
        Row1Y + 3,
        AgentStr (STRING_TOKEN (STR_IME_HINT)),
        HintAvail,
        Theme->TextMuted
        );
    }
  }

  DrawChevronButton (
    Canvas,
    PrevX,
    Row1Y,
    26,
    22,
    CHEVRON_LEFT,
    HasPrev,
    IsHoveredRect (PrevX, Row1Y, 26, 22, HIT_IME_PREV_PAGE, NULL),
    FALSE,
    Theme
    );
  if (HasPrev) {
    RegisterHitRect (PrevX, Row1Y, 26, 22, HIT_IME_PREV_PAGE, NULL);
  }

  DrawChevronButton (
    Canvas,
    NextX,
    Row1Y,
    26,
    22,
    CHEVRON_RIGHT,
    HasNext,
    IsHoveredRect (NextX, Row1Y, 26, 22, HIT_IME_NEXT_PAGE, NULL),
    FALSE,
    Theme
    );
  if (HasNext) {
    RegisterHitRect (NextX, Row1Y, 26, 22, HIT_IME_NEXT_PAGE, NULL);
  }

  // Row 2: Clickable candidate chips (up to UI_IME_PAGE_SIZE per page)
  CandX = PopX + 10;
  if (mUi.Ime.CandCount == 0) {
    mUi.Ime.VisibleOnPage = 0;
    UiDrawText (
      Canvas,
      &mUi.FontPack,
      UI_FONT_REGULAR,
      CandX,
      Row2Y + 4,
      AgentStr (STRING_TOKEN (STR_IME_NO_MATCH)),
      PopW - 20,
      Theme->TextMuted
      );
    return;
  }

  if (mUi.Ime.PageStart >= mUi.Ime.CandCount) {
    mUi.Ime.PageStart = 0;
  }

  for (Idx = 0; Idx < UI_IME_PAGE_SIZE; Idx++) {
    UINTN                          CandIdx = mUi.Ime.PageStart + Idx;
    CHAR8                          Label[64];
    INT32                          Lw;
    INT32                          Cw;
    BOOLEAN                        IsSel;
    BOOLEAN                        Hover;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Bg;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Bdr;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fg;

    if (CandIdx >= mUi.Ime.CandCount) {
      break;
    }

    AsciiSPrint (Label, sizeof (Label), "%u.%a", (UINT32)(Idx + 1), mUi.Ime.Cands[CandIdx]);
    Lw = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, Label, AsciiStrLen (Label));
    Cw = Lw + 16;
    if ((Idx > 0) && (CandX + Cw > PopX + PopW - 10)) {
      break;
    }

    IsSel = (Idx == mUi.Ime.SelectedInPage);
    Hover = IsHoveredRect (CandX, Row2Y, Cw, 24, HIT_IME_CANDIDATE, NULL);
    Bg    = Hover ? Theme->PrimaryHover : (IsSel ? Theme->BgHover : Theme->BgCanvas);
    Bdr   = (Hover || IsSel) ? Theme->Primary : Theme->Border;
    Fg    = Hover ? Theme->PrimaryText : (IsSel ? Theme->Primary : Theme->TextPrimary);

    UiFillRoundedRectAA (Canvas, CandX, Row2Y, Cw, 24, 6, Bg);
    UiDrawRoundedBorderAA (Canvas, CandX, Row2Y, Cw, 24, 6, Bdr);
    UiDrawText (Canvas, &mUi.FontPack, IsSel ? UI_FONT_BOLD : UI_FONT_REGULAR, CandX + 8, Row2Y + 4, Label, Cw - 10, Fg);
    RegisterHitRectParam (CandX, Row2Y, Cw, 24, HIT_IME_CANDIDATE, NULL, (INT32)CandIdx);
    CandX += Cw + 6;
    VisCount++;
  }

  mUi.Ime.VisibleOnPage = (VisCount > 0) ? VisCount : 1;
  if (mUi.Ime.SelectedInPage >= mUi.Ime.VisibleOnPage) {
    mUi.Ime.SelectedInPage = mUi.Ime.VisibleOnPage - 1;
  }
}

STATIC
VOID
RenderSlashPopup (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  UINTN  Count;
  UINTN  VisRows;
  UINTN  Idx;
  INT32  CompX;
  INT32  CompY;
  INT32  CompW;
  INT32  PopX;
  INT32  PopY;
  INT32  PopW;
  INT32  PopH;
  INT32  HdrH;
  INT32  RowH;
  INT32  CurY;
  CHAR8  HdrText[96];

  if (mUi.IsBusy || mUi.ModelPopupOpen || mUi.SlashPopupDismissed || (mUi.CurrentInput[0] != '/')) {
    return;
  }

  Count = CollectSlashPopupItems (mUi.CurrentInput, mSlashPopupItems, UI_SLASH_MAX_ITEMS);
  if (Count == 0) {
    return;
  }

  if (mUi.SlashPopupSel >= Count) {
    mUi.SlashPopupSel = Count - 1U;
  }

  if (Count <= UI_SLASH_VISIBLE_ROWS) {
    mUi.SlashPopupScroll = 0;
  } else {
    if (mUi.SlashPopupSel < mUi.SlashPopupScroll) {
      mUi.SlashPopupScroll = mUi.SlashPopupSel;
    } else if (mUi.SlashPopupSel >= mUi.SlashPopupScroll + UI_SLASH_VISIBLE_ROWS) {
      mUi.SlashPopupScroll = mUi.SlashPopupSel - UI_SLASH_VISIBLE_ROWS + 1U;
    }

    if (mUi.SlashPopupScroll + UI_SLASH_VISIBLE_ROWS > Count) {
      mUi.SlashPopupScroll = Count - UI_SLASH_VISIBLE_ROWS;
    }
  }

  GetMainColumnBounds (&CompX, &CompW);
  CompY   = (INT32)mUi.Height - UI_STATUS_H - UI_COMPOSER_H + 6;
  PopW    = (CompW > 620) ? 620 : CompW;
  HdrH    = 26;
  RowH    = 26;
  VisRows = (Count < UI_SLASH_VISIBLE_ROWS) ? Count : UI_SLASH_VISIBLE_ROWS;
  PopH    = HdrH + (INT32)VisRows * RowH + 8;
  PopX    = CompX;
  PopY    = CompY - PopH - 8;

  UiFillRoundedRectAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BgMain);
  UiDrawRoundedBorderAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BorderStrong);

  AsciiSPrint (
    HdrText,
    sizeof (HdrText),
    AgentStr (STRING_TOKEN (STR_SLASH_HDR_FMT)),
    (UINT32)Count
    );
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 12, PopY + 5, HdrText, PopW - 84, Theme->TextMuted);

  if (Count > UI_SLASH_VISIBLE_ROWS) {
    BOOLEAN  HasPrev = (mUi.SlashPopupScroll > 0);
    BOOLEAN  HasNext = (mUi.SlashPopupScroll + UI_SLASH_VISIBLE_ROWS < Count);
    INT32    NextX   = PopX + PopW - 34;
    INT32    PrevX   = NextX - 28;

    DrawChevronButton (
      Canvas,
      PrevX,
      PopY + 3,
      24,
      20,
      CHEVRON_LEFT,
      HasPrev,
      IsHoveredRect (PrevX, PopY + 3, 24, 20, HIT_SLASH_PREV, NULL),
      FALSE,
      Theme
      );
    if (HasPrev) {
      RegisterHitRect (PrevX, PopY + 3, 24, 20, HIT_SLASH_PREV, NULL);
    }

    DrawChevronButton (
      Canvas,
      NextX,
      PopY + 3,
      24,
      20,
      CHEVRON_RIGHT,
      HasNext,
      IsHoveredRect (NextX, PopY + 3, 24, 20, HIT_SLASH_NEXT, NULL),
      FALSE,
      Theme
      );
    if (HasNext) {
      RegisterHitRect (NextX, PopY + 3, 24, 20, HIT_SLASH_NEXT, NULL);
    }
  }

  UiFillRect (Canvas, PopX + 8, PopY + HdrH, PopW - 16, 1, Theme->Border);

  CurY = PopY + HdrH + 4;
  for (Idx = mUi.SlashPopupScroll; Idx < mUi.SlashPopupScroll + VisRows; Idx++) {
    CONST UI_SLASH_POPUP_ITEM      *It    = &mSlashPopupItems[Idx];
    BOOLEAN                        IsSel  = (Idx == mUi.SlashPopupSel);
    BOOLEAN                        Hover  = IsHoveredRect (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_SLASH_ITEM, NULL);
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  RowBg  = (IsSel || Hover) ? Theme->PrimaryHover : Theme->BgMain;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  CmdFg  = (IsSel || Hover) ? Theme->PrimaryText : Theme->Primary;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  DescFg = (IsSel || Hover) ? Theme->PrimaryText : Theme->TextMuted;
    INT32                          CmdColW = 136;

    if (IsSel || Hover) {
      UiFillRoundedRectAA (Canvas, PopX + 6, CurY, PopW - 12, RowH - 2, 5, RowBg);
    }

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, PopX + 14, CurY + 4, It->DisplayCmd, CmdColW - 8, CmdFg);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 14 + CmdColW, CurY + 4, It->Desc, PopW - CmdColW - 28, DescFg);
    RegisterHitRectParam (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_SLASH_ITEM, NULL, (INT32)Idx);
    CurY += RowH;
  }
}

STATIC
VOID
RenderStatusBar (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  INT32        BarY = (INT32)mUi.Height - UI_STATUS_H;
  CHAR8        Buf[96];
  INT32        CurX = 26;
  INT32        Tw;
  INT32        RightX;
  CONST CHAR8  *RightHint;
  INT32        RightW;
  CONST CHAR8  *Sep = " | ";
  INT32        SepW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, Sep, 3);

  UiFillRect (Canvas, 0, BarY, (INT32)mUi.Width, UI_STATUS_H, Theme->BgSidebar);
  UiFillRect (Canvas, 0, BarY, (INT32)mUi.Width, 1, Theme->Border);

  UiFillCircleAA (Canvas, 16, BarY + 13, 4, mUi.IsBusy ? Theme->AccentAmber : Theme->AccentGreen);

  // Ready / Busy
  {
    CHAR8        BusyBuf[48];
    CONST CHAR8  *StLbl;
    if (mUi.IsBusy) {
      CHAR8  ElBuf[24];
      FormatElapsedSec (mUi.BusyElapsedSec, ElBuf, sizeof (ElBuf));
      AsciiSPrint (BusyBuf, sizeof (BusyBuf), "%a %a", AgentStr (STRING_TOKEN (STR_STATUS_BUSY)), ElBuf);
      StLbl = BusyBuf;
    } else {
      StLbl = AgentStr (STRING_TOKEN (STR_STATUS_READY));
    }

    Tw = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, StLbl, AsciiStrLen (StLbl));
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CurX, BarY + 5, StLbl, Tw + 4, mUi.IsBusy ? Theme->AccentAmber : Theme->TextMuted);
    CurX += Tw;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CurX, BarY + 5, Sep, SepW + 2, Theme->TextMuted);
    CurX += SepW;
  }

  // Clickable GOP Resolution / Scale pill (e.g. "1280x800 * 100%")
  if (mUi.UseGop) {
    UINT32   DispW   = (mUi.PhysWidth > 0) ? mUi.PhysWidth : mUi.Width;
    UINT32   DispH   = (mUi.PhysHeight > 0) ? mUi.PhysHeight : mUi.Height;
    UINT32   Pct     = (mUi.EffectiveScalePct > 0) ? mUi.EffectiveScalePct : 100U;
    INT32    PillX   = CurX - 4;
    INT32    PillW;
    BOOLEAN  Hover;
    BOOLEAN  Active;

    AsciiSPrint (Buf, sizeof (Buf), "%ux%u \xC2\xB7 %u%%", DispW, DispH, Pct);
    Tw     = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, Buf, AsciiStrLen (Buf));
    PillW  = Tw + 22;
    Active = mUi.DisplayPopupOpen || IsKbFocusTarget (HIT_DISPLAY_PICKER, 0, NULL);
    Hover  = IsHoveredRect (PillX, BarY + 2, PillW, UI_STATUS_H - 4, HIT_DISPLAY_PICKER, NULL);

    if (Hover || Active) {
      UiFillRoundedRectAA (Canvas, PillX, BarY + 2, PillW, UI_STATUS_H - 4, 5, Theme->BgHover);
    }

    UiDrawText (
      Canvas,
      &mUi.FontPack,
      UI_FONT_REGULAR,
      PillX + 6,
      BarY + 5,
      Buf,
      Tw + 2,
      (Hover || Active) ? Theme->Primary : Theme->TextSecondary
      );
    DrawChevron (
      Canvas,
      PillX + PillW - 9,
      BarY + (UI_STATUS_H / 2),
      mUi.DisplayPopupOpen ? CHEVRON_DOWN : CHEVRON_UP,
      (Hover || Active) ? Theme->Primary : Theme->TextMuted
      );
    RegisterHitRect (PillX, BarY + 2, PillW, UI_STATUS_H - 4, HIT_DISPLAY_PICKER, NULL);
    mUi.DispBtnX = PillX;
    mUi.DispBtnW = PillW;

    CurX = PillX + PillW;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CurX, BarY + 5, Sep, SepW + 2, Theme->TextMuted);
    CurX += SepW;
  }

  // Mouse / Touchpad / Keyboard indicator
  {
    CONST CHAR8  *PtrLbl = PadActive ()
                           ? AgentStr (STRING_TOKEN (STR_STATUS_TOUCHPAD))
                           : (mUi.HasMouse
                              ? AgentStr (STRING_TOKEN (STR_STATUS_MOUSE))
                              : AgentStr (STRING_TOKEN (STR_STATUS_KB_ONLY)));
    Tw = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, PtrLbl, AsciiStrLen (PtrLbl));
    if (CurX + Tw + 90 < (INT32)mUi.Width) {
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CurX, BarY + 5, PtrLbl, Tw + 4, Theme->TextMuted);
      CurX += Tw;
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CurX, BarY + 5, Sep, SepW + 2, Theme->TextMuted);
      CurX += SepW;
    }
  }

  // Clickable IME toggle
  {
    CONST CHAR8  *ImeLbl = mUi.Ime.Enabled
                           ? AgentStr (STRING_TOKEN (STR_STATUS_IME_ZH))
                           : AgentStr (STRING_TOKEN (STR_STATUS_IME_EN));
    INT32        ImeW    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, ImeLbl, AsciiStrLen (ImeLbl));
    BOOLEAN      Hover   = IsHoveredRect (CurX - 4, BarY + 2, ImeW + 8, UI_STATUS_H - 4, HIT_IME_TOGGLE, NULL);

    if (Hover) {
      UiFillRoundedRectAA (Canvas, CurX - 4, BarY + 2, ImeW + 8, UI_STATUS_H - 4, 5, Theme->BgHover);
    }

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CurX, BarY + 5, ImeLbl, ImeW + 4, Hover ? Theme->Primary : Theme->TextMuted);
    RegisterHitRect (CurX - 4, BarY + 2, ImeW + 8, UI_STATUS_H - 4, HIT_IME_TOGGLE, NULL);
    CurX += ImeW + 6;
  }

  // Right-side shortcut hint (only draw if it fits without overlapping left items)
  RightHint = AgentStr (STRING_TOKEN (STR_STATUS_HINT_FULL));
  RightW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, RightHint, AsciiStrLen (RightHint));
  RightX = (INT32)mUi.Width - RightW - 14;
  if (CurX + 16 < RightX) {
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, RightX, BarY + 5, RightHint, RightW + 8, Theme->TextMuted);
  } else {
    CONST CHAR8  *ShortHint = AgentStr (STRING_TOKEN (STR_STATUS_HINT_SHORT));
    RightW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, ShortHint, AsciiStrLen (ShortHint));
    RightX = (INT32)mUi.Width - RightW - 14;
    if (CurX + 14 < RightX) {
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, RightX, BarY + 5, ShortHint, RightW + 8, Theme->TextMuted);
    }
  }
}

STATIC
VOID
FreeFrameBuffers (
  VOID
  )
{
  if (mUi.BaseFb != NULL) {
    FreePool (mUi.BaseFb);
    mUi.BaseFb = NULL;
  }

  if (mUi.Fb != NULL) {
    FreePool (mUi.Fb);
    mUi.Fb = NULL;
  }

  if (mUi.PhysFb != NULL) {
    FreePool (mUi.PhysFb);
    mUi.PhysFb = NULL;
  }

  if (mUi.MapX0 != NULL) {
    FreePool (mUi.MapX0);
    mUi.MapX0 = NULL;
  }

  if (mUi.MapX1 != NULL) {
    FreePool (mUi.MapX1);
    mUi.MapX1 = NULL;
  }

  if (mUi.MapWx != NULL) {
    FreePool (mUi.MapWx);
    mUi.MapWx = NULL;
  }
}

/**
  Scale mUi.Fb (mUi.Width x mUi.Height) into mUi.PhysFb (mUi.PhysWidth x mUi.PhysHeight)
  using either exact 2x integer pixel doubling or pure-integer fixed-point linear/bilinear
  resampling for HiDPI and anamorphic aspect-ratio pre-compensation.
**/
STATIC
VOID
BlitScaledToPhysFb (
  VOID
  )
{
  UINT32  Y;
  UINT32  X;

  if ((mUi.Fb == NULL) || (mUi.PhysFb == NULL) || (mUi.Width == 0) || (mUi.Height == 0)) {
    return;
  }

  if (mUi.ScaleMode == 1) {
    for (Y = 0; Y < mUi.Height; Y++) {
      CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *SrcRow  = mUi.Fb + (UINTN)Y * mUi.Width;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL        *DstRow0 = mUi.PhysFb + ((UINTN)Y * 2U) * mUi.PhysWidth;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL        *DstRow1 = DstRow0 + mUi.PhysWidth;

      for (X = 0; X < mUi.Width; X++) {
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P = SrcRow[X];
        DstRow0[X * 2U]      = P;
        DstRow0[X * 2U + 1U] = P;
      }

      CopyMem (DstRow1, DstRow0, (UINTN)mUi.PhysWidth * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
    }

    return;
  }

  if (mUi.ScaleMode == 3) {
    for (Y = 0; Y < mUi.Height; Y++) {
      CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *SrcRow  = mUi.Fb + (UINTN)Y * mUi.Width;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL        *DstRow0 = mUi.PhysFb + ((UINTN)Y * 3U) * mUi.PhysWidth;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL        *DstRow1 = DstRow0 + mUi.PhysWidth;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL        *DstRow2 = DstRow1 + mUi.PhysWidth;

      for (X = 0; X < mUi.Width; X++) {
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P = SrcRow[X];
        DstRow0[X * 3U]      = P;
        DstRow0[X * 3U + 1U] = P;
        DstRow0[X * 3U + 2U] = P;
      }

      CopyMem (DstRow1, DstRow0, (UINTN)mUi.PhysWidth * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
      CopyMem (DstRow2, DstRow0, (UINTN)mUi.PhysWidth * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
    }

    return;
  }

  if ((mUi.MapX0 == NULL) || (mUi.MapX1 == NULL) || (mUi.MapWx == NULL)) {
    return;
  }

  if (mUi.Height == mUi.PhysHeight) {
    for (Y = 0; Y < mUi.PhysHeight; Y++) {
      CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *SrcRow = mUi.Fb + (UINTN)Y * mUi.Width;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL        *DstRow = mUi.PhysFb + (UINTN)Y * mUi.PhysWidth;

      for (X = 0; X < mUi.PhysWidth; X++) {
        UINT16                         X0 = mUi.MapX0[X];
        UINT16                         X1 = mUi.MapX1[X];
        UINT32                         Wx = mUi.MapWx[X];
        UINT32                         Ix = 256U - Wx;
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P0 = SrcRow[X0];
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P1 = SrcRow[X1];

        DstRow[X].Blue     = (UINT8)(((UINT32)P0.Blue * Ix + (UINT32)P1.Blue * Wx + 128U) >> 8);
        DstRow[X].Green    = (UINT8)(((UINT32)P0.Green * Ix + (UINT32)P1.Green * Wx + 128U) >> 8);
        DstRow[X].Red      = (UINT8)(((UINT32)P0.Red * Ix + (UINT32)P1.Red * Wx + 128U) >> 8);
        DstRow[X].Reserved = 0;
      }
    }

    return;
  }

  {
    UINT32  DenY = (mUi.PhysHeight > 1U) ? (mUi.PhysHeight - 1U) : 1U;
    UINT32  MaxY = (mUi.Height > 1U) ? (mUi.Height - 1U) : 0U;

    for (Y = 0; Y < mUi.PhysHeight; Y++) {
      UINT32                               Fy     = (UINT32)DivU64x32 (MultU64x32 ((UINT64)Y * (UINT64)MaxY, 65536U), DenY);
      UINT32                               Y0     = Fy >> 16;
      UINT32                               Y1     = (Y0 < MaxY) ? (Y0 + 1U) : MaxY;
      UINT32                               Wy     = (Fy >> 8) & 0xFFU;
      UINT32                               Iy     = 256U - Wy;
      CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Row0  = mUi.Fb + (UINTN)Y0 * mUi.Width;
      CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Row1  = mUi.Fb + (UINTN)Y1 * mUi.Width;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL        *DstRow = mUi.PhysFb + (UINTN)Y * mUi.PhysWidth;

      for (X = 0; X < mUi.PhysWidth; X++) {
        UINT16                         X0  = mUi.MapX0[X];
        UINT16                         X1  = mUi.MapX1[X];
        UINT32                         Wx  = mUi.MapWx[X];
        UINT32                         Ix  = 256U - Wx;
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P00 = Row0[X0];
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P01 = Row0[X1];
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P10 = Row1[X0];
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL  P11 = Row1[X1];
        UINT32                         T0B = ((UINT32)P00.Blue * Ix + (UINT32)P01.Blue * Wx + 128U) >> 8;
        UINT32                         T1B = ((UINT32)P10.Blue * Ix + (UINT32)P11.Blue * Wx + 128U) >> 8;
        UINT32                         T0G = ((UINT32)P00.Green * Ix + (UINT32)P01.Green * Wx + 128U) >> 8;
        UINT32                         T1G = ((UINT32)P10.Green * Ix + (UINT32)P11.Green * Wx + 128U) >> 8;
        UINT32                         T0R = ((UINT32)P00.Red * Ix + (UINT32)P01.Red * Wx + 128U) >> 8;
        UINT32                         T1R = ((UINT32)P10.Red * Ix + (UINT32)P11.Red * Wx + 128U) >> 8;

        DstRow[X].Blue     = (UINT8)((T0B * Iy + T1B * Wy + 128U) >> 8);
        DstRow[X].Green    = (UINT8)((T0G * Iy + T1G * Wy + 128U) >> 8);
        DstRow[X].Red      = (UINT8)((T0R * Iy + T1R * Wy + 128U) >> 8);
        DstRow[X].Reserved = 0;
      }
    }
  }
}

STATIC
VOID
PresentFrame (
  VOID
  )
{
  UI_CANVAS  Canvas;
  BOOLEAN    PrevInRender;

  if (!mUi.UseGop || (mUi.Gop == NULL) || (mUi.BaseFb == NULL) || (mUi.Fb == NULL)) {
    return;
  }

  PrevInRender = mUi.InRender;
  mUi.InRender = TRUE;

  CopyMem (mUi.Fb, mUi.BaseFb, (UINTN)mUi.Width * mUi.Height * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (mUi.HasMouse) {
    Canvas.Pixels = mUi.Fb;
    Canvas.Width  = mUi.Width;
    Canvas.Height = mUi.Height;
    UiDrawCursorArrow (&Canvas, mUi.MouseX, mUi.MouseY);
  }

  if ((mUi.ScaleMode != 0) && (mUi.PhysFb != NULL)) {
    BlitScaledToPhysFb ();
    mUi.Gop->Blt (
               mUi.Gop,
               mUi.PhysFb,
               EfiBltBufferToVideo,
               0,
               0,
               0,
               0,
               mUi.PhysWidth,
               mUi.PhysHeight,
               0
               );
  } else {
    mUi.Gop->Blt (
               mUi.Gop,
               mUi.Fb,
               EfiBltBufferToVideo,
               0,
               0,
               0,
               0,
               mUi.Width,
               mUi.Height,
               0
               );
  }

  mUi.InRender = PrevInRender;
}

STATIC
UINT32
AbsDiffU32 (
  IN UINT32  A,
  IN UINT32  B
  )
{
  return (A >= B) ? (A - B) : (B - A);
}

STATIC
BOOLEAN
TryParseEdidBlock (
  IN CONST UINT8  *Edid,
  IN UINT32       Size
  )
{
  STATIC CONST UINT8  ExpectedHdr[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
  UINT8               Sum;
  UINTN               Idx;
  UINT32              PhysWcm;
  UINT32              PhysHcm;
  UINT32              NatW    = 0;
  UINT32              NatH    = 0;
  UINT32              ImgWmm  = 0;
  UINT32              ImgHmm  = 0;
  UINT32              DtdAr   = 0;
  UINT32              MmAr    = 0;
  UINT32              CmAr    = 0;
  UINT32              BestAr  = 0;

  if ((Edid == NULL) || (Size < 128U)) {
    return FALSE;
  }

  if (CompareMem (Edid, ExpectedHdr, 8) != 0) {
    return FALSE;
  }

  Sum = 0;
  for (Idx = 0; Idx < 128U; Idx++) {
    Sum = (UINT8)(Sum + Edid[Idx]);
  }

  if (Sum != 0) {
    return FALSE;
  }

  PhysWcm = Edid[21];
  PhysHcm = Edid[22];

  for (Idx = 0; Idx < 4U; Idx++) {
    UINTN   Off = 54U + Idx * 18U;
    UINT32  PxClk;

    PxClk = (UINT32)Edid[Off] | ((UINT32)Edid[Off + 1] << 8);
    if (PxClk != 0) {
      NatW   = (UINT32)Edid[Off + 2] | (((UINT32)Edid[Off + 4] & 0xF0U) << 4);
      NatH   = (UINT32)Edid[Off + 5] | (((UINT32)Edid[Off + 7] & 0xF0U) << 4);
      ImgWmm = (UINT32)Edid[Off + 12] | (((UINT32)Edid[Off + 14] & 0xF0U) << 4);
      ImgHmm = (UINT32)Edid[Off + 13] | (((UINT32)Edid[Off + 14] & 0x0FU) << 8);
      break;
    }
  }

  if ((NatW >= 640U) && (NatW <= 7680U) && (NatH >= 480U) && (NatH <= 4320U)) {
    DtdAr = (UINT32)DivU64x32 (MultU64x32 ((UINT64)NatW, 1000U) + (UINT64)(NatH / 2U), NatH);
  } else {
    NatW = 0;
    NatH = 0;
  }

  if ((ImgWmm >= 100U) && (ImgHmm >= 100U)) {
    MmAr = (UINT32)DivU64x32 (MultU64x32 ((UINT64)ImgWmm, 1000U) + (UINT64)(ImgHmm / 2U), ImgHmm);
  }

  if ((PhysWcm >= 10U) && (PhysHcm >= 10U)) {
    CmAr = (UINT32)DivU64x32 (MultU64x32 ((UINT64)PhysWcm, 1000U) + (UINT64)(PhysHcm / 2U), PhysHcm);
  } else if ((PhysWcm > 0U) && (PhysHcm == 0U)) {
    CmAr = 1000U + PhysWcm * 10U;
  } else if ((PhysWcm == 0U) && (PhysHcm > 0U)) {
    CmAr = 100000U / (100U + PhysHcm);
  }

  if ((DtdAr >= 1000U) && (DtdAr <= 3500U) && ((MmAr == 0U) || (AbsDiffU32 (DtdAr, MmAr) <= 80U))) {
    BestAr = DtdAr;
  } else if ((MmAr >= 1000U) && (MmAr <= 3500U)) {
    BestAr = MmAr;
  } else if ((CmAr >= 1000U) && (CmAr <= 3500U)) {
    BestAr = CmAr;
  } else if ((DtdAr >= 1000U) && (DtdAr <= 3500U)) {
    BestAr = DtdAr;
  }

  if ((BestAr == 0U) && (NatW == 0U)) {
    return FALSE;
  }

  mUi.EdidValid      = TRUE;
  mUi.EdidNativeW    = NatW;
  mUi.EdidNativeH    = NatH;
  mUi.EdidPhysWcm    = PhysWcm;
  mUi.EdidPhysHcm    = PhysHcm;
  mUi.EdidAspect1000 = BestAr;
  return TRUE;
}

STATIC
BOOLEAN
TryReadEdidFromHandle (
  IN EFI_HANDLE  Handle
  )
{
  EFI_EDID_ACTIVE_PROTOCOL      *EdidAct  = NULL;
  EFI_EDID_DISCOVERED_PROTOCOL  *EdidDisc = NULL;

  if (Handle == NULL) {
    return FALSE;
  }

  if (!EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiEdidActiveProtocolGuid, (VOID **)&EdidAct)) &&
      (EdidAct != NULL) &&
      TryParseEdidBlock (EdidAct->Edid, EdidAct->SizeOfEdid))
  {
    return TRUE;
  }

  if (!EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiEdidDiscoveredProtocolGuid, (VOID **)&EdidDisc)) &&
      (EdidDisc != NULL) &&
      TryParseEdidBlock (EdidDisc->Edid, EdidDisc->SizeOfEdid))
  {
    return TRUE;
  }

  return FALSE;
}

STATIC
VOID
ProbeDisplayEdid (
  VOID
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN       Count    = 0;
  UINTN       Idx;

  mUi.EdidValid      = FALSE;
  mUi.EdidNativeW    = 0;
  mUi.EdidNativeH    = 0;
  mUi.EdidPhysWcm    = 0;
  mUi.EdidPhysHcm    = 0;
  mUi.EdidAspect1000 = 0;

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &Count, &Handles)) &&
      (Handles != NULL))
  {
    for (Idx = 0; Idx < Count; Idx++) {
      EFI_GRAPHICS_OUTPUT_PROTOCOL  *CandGop = NULL;
      if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiGraphicsOutputProtocolGuid, (VOID **)&CandGop)) &&
          (CandGop == mUi.Gop))
      {
        if (TryReadEdidFromHandle (Handles[Idx])) {
          FreePool (Handles);
          return;
        }
      }
    }

    FreePool (Handles);
    Handles = NULL;
  }

  Count = 0;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiEdidActiveProtocolGuid, NULL, &Count, &Handles)) &&
      (Handles != NULL))
  {
    for (Idx = 0; Idx < Count; Idx++) {
      if (TryReadEdidFromHandle (Handles[Idx])) {
        FreePool (Handles);
        return;
      }
    }

    FreePool (Handles);
    Handles = NULL;
  }

  Count = 0;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiEdidDiscoveredProtocolGuid, NULL, &Count, &Handles)) &&
      (Handles != NULL))
  {
    for (Idx = 0; Idx < Count; Idx++) {
      if (TryReadEdidFromHandle (Handles[Idx])) {
        FreePool (Handles);
        return;
      }
    }

    FreePool (Handles);
  }
}

STATIC
VOID
SelectAndApplyGopMode (
  VOID
  )
{
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *Info;
  UINTN                                 InfoSize;
  EFI_STATUS                            Status;
  UINT32                                ModeIdx;
  UINT32                                MaxMode;
  UINT32                                OrigW         = 0;
  UINT32                                OrigH         = 0;
  UINT32                                OrigAr1000    = 0;
  UINT32                                MaxAreaW      = 0;
  UINT32                                MaxAreaH      = 0;
  UINT32                                MaxAreaAr1000 = 0;
  UINT64                                MaxArea       = 0;
  UINT32                                BestMode;
  INT64                                 BestScore;
  BOOLEAN                               HasBest;

  if ((mUi.Gop == NULL) || (mUi.Gop->Mode == NULL)) {
    return;
  }

  MaxMode = mUi.Gop->Mode->MaxMode;
  for (ModeIdx = 0; ModeIdx < MaxMode; ModeIdx++) {
    Info     = NULL;
    InfoSize = 0;
    Status   = mUi.Gop->QueryMode (mUi.Gop, ModeIdx, &InfoSize, &Info);
    if (!EFI_ERROR (Status) && (Info != NULL)) {
      UINT32  W  = Info->HorizontalResolution;
      UINT32  H  = Info->VerticalResolution;
      UINT32  Ar = (H > 0U) ? (UINT32)DivU64x32 (MultU64x32 ((UINT64)W, 1000U) + (UINT64)(H / 2U), H) : 0U;

      if (ModeIdx == mUi.OrigGopMode) {
        OrigW      = W;
        OrigH      = H;
        OrigAr1000 = Ar;
      }

      if ((W >= 800U) && (H >= 600U) && (W <= 4096U) && (H <= 2560U)) {
        UINT64  Area = MultU64x32 ((UINT64)W, H);
        if (Area > MaxArea) {
          MaxArea       = Area;
          MaxAreaW      = W;
          MaxAreaH      = H;
          MaxAreaAr1000 = Ar;
        }
      }

      FreePool (Info);
    }
  }

  if (mUi.AspectOverride1000 != 0U) {
    mUi.PanelAspect1000 = mUi.AspectOverride1000;
    mUi.PanelArSource   = "config";
  } else if (mUi.EdidValid && (mUi.EdidAspect1000 >= 1000U)) {
    mUi.PanelAspect1000 = mUi.EdidAspect1000;
    mUi.PanelArSource   = "edid";
  } else if ((OrigW >= 1280U) && (OrigH >= 720U) && (OrigAr1000 >= 1450U)) {
    mUi.PanelAspect1000 = OrigAr1000;
    mUi.PanelArSource   = "orig-mode";
  } else if ((MaxAreaW >= 1280U) && (MaxAreaH >= 720U) && (MaxAreaAr1000 >= 1450U)) {
    mUi.PanelAspect1000 = MaxAreaAr1000;
    mUi.PanelArSource   = "max-mode";
  } else {
    mUi.PanelAspect1000 = (OrigAr1000 > 0U) ? OrigAr1000 : 1778U;
    mUi.PanelArSource   = "gop";
  }

  BestMode  = mUi.Gop->Mode->Mode;
  BestScore = 0;
  HasBest   = FALSE;

  if ((mUi.ModeOverride >= 0) && ((UINT32)mUi.ModeOverride < MaxMode)) {
    BestMode = (UINT32)mUi.ModeOverride;
    HasBest  = TRUE;
  } else {
    for (ModeIdx = 0; ModeIdx < MaxMode; ModeIdx++) {
      Info     = NULL;
      InfoSize = 0;
      Status   = mUi.Gop->QueryMode (mUi.Gop, ModeIdx, &InfoSize, &Info);
      if (!EFI_ERROR (Status) && (Info != NULL)) {
        UINT32  W = Info->HorizontalResolution;
        UINT32  H = Info->VerticalResolution;

        if ((W >= 800U) && (H >= 600U) && (W <= 4096U) && (H <= 2560U)) {
          UINT32  ModeAr = (UINT32)DivU64x32 (MultU64x32 ((UINT64)W, 1000U) + (UINT64)(H / 2U), H);
          UINT32  ArDiff = AbsDiffU32 (ModeAr, mUi.PanelAspect1000);
          INT64   Score  = 0;

          if (mUi.EdidValid && (W == mUi.EdidNativeW) && (H == mUi.EdidNativeH)) {
            Score += 1000000;
          }

          if (!mUi.EdidValid && (ModeIdx == mUi.OrigGopMode) && (W >= 1280U) && (H >= 720U) && (ArDiff <= 30U)) {
            Score += 500000;
          }

          if (ArDiff <= 25U) {
            Score += (INT64)200000 - (INT64)ArDiff * 200;
          } else if (ArDiff <= 60U) {
            Score += (INT64)80000 - (INT64)ArDiff * 400;
          } else {
            Score -= (INT64)100000 + (INT64)ArDiff * 100;
          }

          if ((W >= 1280U) && (W <= 1920U) && (H >= 720U) && (H <= 1200U)) {
            Score += (INT64)50000 + (INT64)W * 5;
          } else if (W > 1920U) {
            Score += (INT64)20000 + (INT64)W;
          } else {
            Score += (INT64)W * 2;
          }

          if (Info->PixelFormat != PixelBltOnly) {
            Score += 10;
          }

          if (!HasBest || (Score > BestScore)) {
            BestScore = Score;
            BestMode  = ModeIdx;
            HasBest   = TRUE;
          }
        }

        FreePool (Info);
      }
    }
  }

  if (BestMode != mUi.Gop->Mode->Mode) {
    mUi.Gop->SetMode (mUi.Gop, BestMode);
    if (gST->ConOut != NULL) {
      gST->ConOut->EnableCursor (gST->ConOut, FALSE);
    }
  }

  mUi.ActiveGopMode = mUi.Gop->Mode->Mode;
  if (mUi.Gop->Mode->Info != NULL) {
    mUi.PhysWidth  = mUi.Gop->Mode->Info->HorizontalResolution;
    mUi.PhysHeight = mUi.Gop->Mode->Info->VerticalResolution;
  }
}

STATIC
UINT32
ComputeAutoScalePct (
  IN UINT32  PhysW,
  IN UINT32  PhysH
  )
{
  if (mUi.EdidValid && (mUi.EdidPhysWcm >= 15U) && (mUi.EdidPhysWcm <= 180U)) {
    UINT32  Dpi = (UINT32)DivU64x32 (MultU64x32 ((UINT64)PhysW, 254U), mUi.EdidPhysWcm * 100U);
    if (Dpi >= 230U) {
      return 250U;
    }

    if (Dpi >= 175U) {
      return 200U;
    }

    if (Dpi >= 135U) {
      return 150U;
    }

    if (Dpi >= 115U) {
      return 125U;
    }

    return 100U;
  }

  if ((PhysW >= 3600U) || (PhysH >= 2000U)) {
    return 250U;
  }

  if ((PhysW >= 2560U) || (PhysH >= 1500U)) {
    return 200U;
  }

  if ((PhysW >= 2048U) || (PhysH >= 1300U)) {
    return 150U;
  }

  if ((PhysW >= 1920U) && (PhysH >= 1080U)) {
    return 125U;
  }

  return 100U;
}

STATIC
UINT32
ComputeMaxScalePct (
  IN UINT32  PhysW,
  IN UINT32  PhysH
  )
{
  UINT32  MinVirtW = (PhysW >= 800U) ? 800U : PhysW;
  UINT32  MinVirtH = (PhysH >= 520U) ? 520U : PhysH;
  UINT32  MaxW     = (MinVirtW > 0U) ? ((PhysW * 100U) / MinVirtW) : 100U;
  UINT32  MaxH     = (MinVirtH > 0U) ? ((PhysH * 100U) / MinVirtH) : 100U;
  UINT32  MaxS     = (MaxW < MaxH) ? MaxW : MaxH;

  if (MaxS > 300U) {
    MaxS = 300U;
  }

  if (MaxS < 100U) {
    MaxS = 100U;
  }

  return MaxS;
}

STATIC
BOOLEAN
ConfigureVirtualCanvas (
  VOID
  )
{
  UINT32  PhysW = mUi.PhysWidth;
  UINT32  PhysH = mUi.PhysHeight;
  UINT32  OldW  = mUi.Width;
  UINT32  OldH  = mUi.Height;
  UINT32  GopAr1000;
  UINT32  ArDiff;
  UINT32  AutoScale;
  UINT32  MaxScale;
  UINT32  ScalePct;
  UINT32  VirtW;
  UINT32  VirtH;
  UINT32  MinVirtW;
  UINT32  MinVirtH;
  UINTN   VirtBytes;
  UINTN   PhysBytes;
  UINT32  ScaleMode;
  UINT32  X;

  if ((PhysW < 640U) || (PhysH < 480U)) {
    return FALSE;
  }

  GopAr1000 = (UINT32)DivU64x32 (MultU64x32 ((UINT64)PhysW, 1000U) + (UINT64)(PhysH / 2U), PhysH);
  ArDiff    = AbsDiffU32 (mUi.PanelAspect1000, GopAr1000);
  AutoScale = ComputeAutoScalePct (PhysW, PhysH);
  MaxScale  = ComputeMaxScalePct (PhysW, PhysH);
  if (AutoScale > MaxScale) {
    AutoScale = MaxScale;
  }

  mUi.AutoScalePct = AutoScale;

  if ((mUi.ScaleOverridePct >= 100U) && (mUi.ScaleOverridePct <= 300U)) {
    ScalePct = mUi.ScaleOverridePct;
  } else {
    ScalePct = AutoScale;
  }

  // Clamp scale before computing logical size so aspect ratio is preserved cleanly
  if (ScalePct > MaxScale) {
    ScalePct = MaxScale;
  }

  if (ScalePct < 100U) {
    ScalePct = 100U;
  }

  mUi.EffectiveScalePct = ScalePct;

  VirtW = (PhysW * 100U + ScalePct / 2U) / ScalePct;
  VirtH = (PhysH * 100U + ScalePct / 2U) / ScalePct;

  if ((ArDiff > 80U) && (mUi.PanelAspect1000 >= 1000U) && (mUi.PanelAspect1000 <= 3500U)) {
    if (mUi.PanelAspect1000 > GopAr1000) {
      VirtW = (VirtH * mUi.PanelAspect1000 + 500U) / 1000U;
    } else {
      VirtH = (VirtW * 1000U + mUi.PanelAspect1000 / 2U) / mUi.PanelAspect1000;
    }
  }

  MinVirtW = (PhysW >= 800U) ? 800U : PhysW;
  MinVirtH = (PhysH >= 520U) ? 520U : PhysH;
  if (VirtW < MinVirtW) {
    VirtW = MinVirtW;
  } else if (VirtW > 2560U) {
    VirtW = 2560U;
  }

  if (VirtH < MinVirtH) {
    VirtH = MinVirtH;
  } else if (VirtH > 1600U) {
    VirtH = 1600U;
  }

  if ((VirtW == PhysW) && (VirtH == PhysH)) {
    ScaleMode = 0;
  } else if ((PhysW == VirtW * 2U) && (PhysH == VirtH * 2U)) {
    ScaleMode = 1;
  } else if ((PhysW == VirtW * 3U) && (PhysH == VirtH * 3U)) {
    ScaleMode = 3;
  } else {
    ScaleMode = 2;
  }

  FreeFrameBuffers ();

  VirtBytes  = (UINTN)VirtW * VirtH * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
  mUi.BaseFb = AllocateZeroPool (VirtBytes);
  mUi.Fb     = AllocateZeroPool (VirtBytes);
  if ((mUi.BaseFb == NULL) || (mUi.Fb == NULL)) {
    FreeFrameBuffers ();
    return FALSE;
  }

  if (ScaleMode != 0U) {
    PhysBytes  = (UINTN)PhysW * PhysH * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
    mUi.PhysFb = AllocateZeroPool (PhysBytes);
    if (mUi.PhysFb == NULL) {
      ScaleMode = 0U;
    } else if (ScaleMode == 2U) {
      mUi.MapX0 = AllocateZeroPool ((UINTN)PhysW * sizeof (UINT16));
      mUi.MapX1 = AllocateZeroPool ((UINTN)PhysW * sizeof (UINT16));
      mUi.MapWx = AllocateZeroPool ((UINTN)PhysW * sizeof (UINT8));
      if ((mUi.MapX0 == NULL) || (mUi.MapX1 == NULL) || (mUi.MapWx == NULL)) {
        FreePool (mUi.PhysFb);
        mUi.PhysFb = NULL;
        if (mUi.MapX0 != NULL) { FreePool (mUi.MapX0); mUi.MapX0 = NULL; }
        if (mUi.MapX1 != NULL) { FreePool (mUi.MapX1); mUi.MapX1 = NULL; }
        if (mUi.MapWx != NULL) { FreePool (mUi.MapWx); mUi.MapWx = NULL; }
        ScaleMode = 0U;
      } else {
        UINT32  DenX = (PhysW > 1U) ? (PhysW - 1U) : 1U;
        UINT32  MaxX = (VirtW > 1U) ? (VirtW - 1U) : 0U;
        for (X = 0; X < PhysW; X++) {
          UINT32  Fx = (UINT32)DivU64x32 (MultU64x32 ((UINT64)X * (UINT64)MaxX, 65536U), DenX);
          UINT32  X0 = Fx >> 16;
          UINT32  X1 = (X0 < MaxX) ? (X0 + 1U) : MaxX;
          mUi.MapX0[X] = (UINT16)X0;
          mUi.MapX1[X] = (UINT16)X1;
          mUi.MapWx[X] = (UINT8)((Fx >> 8) & 0xFFU);
        }
      }
    }

    if (ScaleMode == 0U) {
      VirtW = PhysW;
      VirtH = PhysH;
      FreeFrameBuffers ();
      VirtBytes  = (UINTN)VirtW * VirtH * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
      mUi.BaseFb = AllocateZeroPool (VirtBytes);
      mUi.Fb     = AllocateZeroPool (VirtBytes);
      if ((mUi.BaseFb == NULL) || (mUi.Fb == NULL)) {
        FreeFrameBuffers ();
        return FALSE;
      }
    }
  }

  mUi.Width     = VirtW;
  mUi.Height    = VirtH;
  mUi.ScaleMode = ScaleMode;

  if (mUi.HasMouse) {
    if ((mUi.MouseX <= 0) && (mUi.MouseY <= 0)) {
      mUi.MouseX = (INT32)(VirtW / 2U);
      mUi.MouseY = (INT32)(VirtH / 2U);
    } else if ((OldW > 0U) && (OldH > 0U) && ((OldW != VirtW) || (OldH != VirtH))) {
      mUi.MouseX = (INT32)DivU64x32 (MultU64x32 ((UINT64)mUi.MouseX, VirtW), OldW);
      mUi.MouseY = (INT32)DivU64x32 (MultU64x32 ((UINT64)mUi.MouseY, VirtH), OldH);
    }

    if (mUi.MouseX < 0) {
      mUi.MouseX = 0;
    } else if (mUi.MouseX >= (INT32)VirtW) {
      mUi.MouseX = (INT32)VirtW - 1;
    }

    if (mUi.MouseY < 0) {
      mUi.MouseY = 0;
    } else if (mUi.MouseY >= (INT32)VirtH) {
      mUi.MouseY = (INT32)VirtH - 1;
    }
  }

  DEBUG ((
    DEBUG_INFO,
    "UefiAiAgent: Display Mode=%u Phys=%ux%u Virt=%ux%u PanelAR=%u(%a) Edid=%u ScaleMode=%u\n",
    mUi.ActiveGopMode,
    mUi.PhysWidth,
    mUi.PhysHeight,
    mUi.Width,
    mUi.Height,
    mUi.PanelAspect1000,
    (mUi.PanelArSource != NULL) ? mUi.PanelArSource : "none",
    mUi.EdidValid ? 1U : 0U,
    mUi.ScaleMode
    ));

  return TRUE;
}

EFI_STATUS
AgentUiInit (
  IN CONST AGENT_CONFIG  *Config
  )
{
  EFI_STATUS  Status;

  ZeroMem (&mUi, sizeof (mUi));
  mUi.ModeOverride = -1;
  if (Config != NULL) {
    CopyMem (&mUi.Config, Config, sizeof (AGENT_CONFIG));
    mUi.AutoApprove        = Config->AutoApprove;
    mUi.ModeOverride          = Config->DisplayMode;
    mUi.AspectOverride1000    = Config->DisplayAspect1000;
    mUi.ScaleOverridePct      = Config->DisplayScalePct;
    mUi.TouchpadNaturalScroll = Config->TouchpadNaturalScroll;
  } else {
    mUi.TouchpadNaturalScroll = TRUE;
  }

  mUi.DarkMode   = FALSE; // Light theme by default
  mUi.HoveredIdx         = -1;
  mUi.ExpandAnchorMsgIdx = -1;
  AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "READY");
  mUi.Initialized = TRUE;

  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&mUi.Gop);
  if (!EFI_ERROR (Status) && (mUi.Gop != NULL) && (mUi.Gop->Mode != NULL)) {
    mUi.OrigGopMode    = mUi.Gop->Mode->Mode;
    mUi.HasOrigGopMode = TRUE;
    if ((gST->ConOut != NULL) && (gST->ConOut->Mode != NULL)) {
      mUi.OrigConOutMode    = gST->ConOut->Mode->Mode;
      mUi.HasOrigConOutMode = TRUE;
    }

    ProbeDisplayEdid ();
    SelectAndApplyGopMode ();
    if (ConfigureVirtualCanvas ()) {
      mUi.UseGop = TRUE;
      if (gST->ConOut != NULL) {
        gST->ConOut->EnableCursor (gST->ConOut, FALSE);
      }
    }
  }

  if (mUi.UseGop) {
    UiFontLoad (L"\\EFI\\AiAgent\\uifont.bin", &mUi.FontPack);
    UiImeInit (L"\\EFI\\AiAgent\\pinyin.bin", &mUi.Ime);
    UiImeLoadMru (&mUi.Ime, L"\\EFI\\AiAgent\\pinyin_mru.dat");
    InitPointers ();
  }

  if ((gST->ConsoleInHandle != NULL) &&
      EFI_ERROR (gBS->HandleProtocol (gST->ConsoleInHandle, &gEfiSimpleTextInputExProtocolGuid, (VOID **)&mUi.ConInEx)))
  {
    mUi.ConInEx = NULL;
  }

  if (mUi.ConInEx == NULL) {
    gBS->LocateProtocol (&gEfiSimpleTextInputExProtocolGuid, NULL, (VOID **)&mUi.ConInEx);
  }

  if (!mUi.UseGop && (gST->ConOut != NULL)) {
    gST->ConOut->ClearScreen (gST->ConOut);
    AsciiPrint ("=== UEFI AI AGENT (Console Fallback) ===\r\n");
  }

  AgentUiRender ();
  return EFI_SUCCESS;
}

VOID
AgentUiRefreshPointers (
  VOID
  )
{
  if (!mUi.UseGop) {
    return;
  }

  if (!mUi.HasMouse) {
    InitPointers ();
    return;
  }

  if (!PadActive () && !mUi.PadTriedAfterNet) {
    PAD_CONFIG  PadCfg;
    mUi.PadTriedAfterNet = TRUE;
    ZeroMem (&PadCfg, sizeof (PadCfg));
    PointerAcpiDetect (&PadCfg);
    PadStart (&PadCfg);
    if (PadBindingsChanged ()) {
      BindConsolePointers ();
    }

    if (PadActive ()) {
      StartPadTickTimerIfNeeded ();
      mUi.HasMouse = TRUE;
    }
  }
}

VOID
AgentUiShutdown (
  VOID
  )
{
  UINTN  Idx;

  AgentUiSetBusyPump (FALSE);
  if (mUi.BusyPumpTimer != NULL) {
    gBS->CloseEvent (mUi.BusyPumpTimer);
    mUi.BusyPumpTimer = NULL;
  }

  if (mUi.PadTickTimer != NULL) {
    gBS->SetTimer (mUi.PadTickTimer, TimerCancel, 0);
    gBS->CloseEvent (mUi.PadTickTimer);
    mUi.PadTickTimer = NULL;
  }

  PadStop ();

  if (mUi.UsbTablet.UsbIo != NULL) {
    mUi.UsbTablet.UsbIo->UsbAsyncInterruptTransfer (
                           mUi.UsbTablet.UsbIo,
                           mUi.UsbTablet.EndpointAddr,
                           FALSE,
                           0,
                           0,
                           NULL,
                           NULL
                           );
    mUi.UsbTablet.UsbIo = NULL;
  }

  for (Idx = 0; Idx < mUi.MessageCount; Idx++) {
    if (mUi.Messages[Idx].Text != NULL) {
      FreePool (mUi.Messages[Idx].Text);
      mUi.Messages[Idx].Text = NULL;
    }
  }

  mUi.MessageCount = 0;

  for (Idx = 0; Idx < mUi.HistoryCount; Idx++) {
    if (mUi.History[Idx] != NULL) {
      FreePool (mUi.History[Idx]);
      mUi.History[Idx] = NULL;
    }
  }

  mUi.HistoryCount = 0;
  UiImeSaveMru (&mUi.Ime, L"\\EFI\\AiAgent\\pinyin_mru.dat");
  UiImeFree (&mUi.Ime);
  UiFontFree (&mUi.FontPack);
  FreeFrameBuffers ();

  if (mUi.UseGop && mUi.HasOrigGopMode && (mUi.Gop != NULL) && (mUi.Gop->Mode != NULL) &&
      (mUi.Gop->Mode->Mode != mUi.OrigGopMode))
  {
    mUi.Gop->SetMode (mUi.Gop, mUi.OrigGopMode);
  }

  if (gST->ConOut != NULL) {
    gST->ConOut->Reset (gST->ConOut, FALSE);
    if (mUi.HasOrigConOutMode && (mUi.OrigConOutMode >= 0)) {
      gST->ConOut->SetMode (gST->ConOut, (UINTN)mUi.OrigConOutMode);
    }

    gST->ConOut->SetAttribute (gST->ConOut, EFI_TEXT_ATTR (EFI_LIGHTGRAY, EFI_BLACK));
    gST->ConOut->ClearScreen (gST->ConOut);
    gST->ConOut->EnableCursor (gST->ConOut, TRUE);
    AsciiPrint ("UefiAiAgent exited cleanly.\r\n");
  }

  if (gST->ConIn != NULL) {
    gST->ConIn->Reset (gST->ConIn, FALSE);
  }

  mUi.Initialized = FALSE;
}

#define UI_MODEL_PAGE_SIZE  10

STATIC
VOID
RenderModelPopup (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  INT32  PopX;
  INT32  PopY;
  INT32  PopW;
  INT32  PopH;
  INT32  CurY;

  if (!mUi.ModelPopupOpen) {
    return;
  }

  if (mUi.ModelPopupView == MODEL_POPUP_ROOT) {
    INT32        RowH       = 38;
    CONST CHAR8  *ReasonLbl = AgentReasoningEffortLabel (mUi.Config.ReasoningEffort);
    INT32        ModelValW;
    INT32        ReasonValW;
    BOOLEAN      Row0Hover;
    BOOLEAN      Row1Hover;

    PopW = 268;
    if (PopW > (INT32)mUi.Width - 28) {
      PopW = (INT32)mUi.Width - 28;
    }

    PopH = RowH * 2 + 16;
    PopX = mUi.ModelBtnX + mUi.ModelBtnW - PopW;
    if (PopX < GetSidebarWidth () + 12) {
      PopX = GetSidebarWidth () + 12;
    }

    if (PopX + PopW > (INT32)mUi.Width - 14) {
      PopX = (INT32)mUi.Width - PopW - 14;
    }

    PopY = mUi.ModelBtnY - PopH - 8;
    if (PopY < UI_HEADER_H + 6) {
      PopY = UI_HEADER_H + 6;
    }

    UiFillRoundedRectAA (Canvas, PopX, PopY, PopW, PopH, 12, Theme->BgMain);
    UiDrawRoundedBorderAA (Canvas, PopX, PopY, PopW, PopH, 12, Theme->BorderStrong);

    // Row 0: Model
    CurY      = PopY + 8;
    Row0Hover = IsHoveredRect (PopX + 6, CurY, PopW - 12, RowH, HIT_MODEL_MENU_MODELS, NULL);
    Row1Hover = IsHoveredRect (PopX + 6, CurY + RowH, PopW - 12, RowH, HIT_MODEL_MENU_REASONING, NULL);

    if (Row0Hover || (!Row1Hover && (mUi.ModelPopupSel == 0))) {
      UiFillRoundedRectAA (Canvas, PopX + 6, CurY, PopW - 12, RowH, 8, Theme->BgHover);
    }

    ModelValW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, mUi.Config.Model, AsciiStrLen (mUi.Config.Model));
    if (ModelValW > PopW - 104) {
      ModelValW = PopW - 104;
    }

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 16, CurY + 11, AgentStr (STRING_TOKEN (STR_POP_MODEL)), 64, Theme->TextPrimary);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + PopW - 28 - ModelValW, CurY + 11, mUi.Config.Model, ModelValW + 2, Theme->TextMuted);
    DrawChevron (Canvas, PopX + PopW - 18, CurY + RowH / 2, CHEVRON_RIGHT, Theme->TextMuted);
    RegisterHitRect (PopX + 6, CurY, PopW - 12, RowH, HIT_MODEL_MENU_MODELS, NULL);

    // Row 1: Reasoning effort
    CurY += RowH;
    if (Row1Hover || (!Row0Hover && (mUi.ModelPopupSel == 1))) {
      UiFillRoundedRectAA (Canvas, PopX + 6, CurY, PopW - 12, RowH, 8, Theme->BgHover);
    }

    ReasonValW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, ReasonLbl, AsciiStrLen (ReasonLbl));
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 16, CurY + 11, AgentStr (STRING_TOKEN (STR_POP_REASONING)), 88, Theme->TextPrimary);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + PopW - 28 - ReasonValW, CurY + 11, ReasonLbl, ReasonValW + 4, Theme->TextMuted);
    DrawChevron (Canvas, PopX + PopW - 18, CurY + RowH / 2, CHEVRON_RIGHT, Theme->TextMuted);
    RegisterHitRect (PopX + 6, CurY, PopW - 12, RowH, HIT_MODEL_MENU_REASONING, NULL);
    return;
  }

  if (mUi.ModelPopupView == MODEL_POPUP_REASONING) {
    INT32    HdrH    = 32;
    INT32    RowH    = 36;
    UINTN    Idx;
    BOOLEAN  AnyHover = FALSE;
    BOOLEAN  BackHover;

    PopW = 216;
    if (PopW > (INT32)mUi.Width - 28) {
      PopW = (INT32)mUi.Width - 28;
    }

    PopH = HdrH + 4 * RowH + 12;
    PopX = mUi.ModelBtnX + mUi.ModelBtnW - PopW;
    if (PopX < GetSidebarWidth () + 12) {
      PopX = GetSidebarWidth () + 12;
    }

    if (PopX + PopW > (INT32)mUi.Width - 14) {
      PopX = (INT32)mUi.Width - PopW - 14;
    }

    PopY = mUi.ModelBtnY - PopH - 8;
    if (PopY < UI_HEADER_H + 6) {
      PopY = UI_HEADER_H + 6;
    }

    UiFillRoundedRectAA (Canvas, PopX, PopY, PopW, PopH, 12, Theme->BgMain);
    UiDrawRoundedBorderAA (Canvas, PopX, PopY, PopW, PopH, 12, Theme->BorderStrong);

    BackHover = IsHoveredRect (PopX + 6, PopY + 4, PopW - 12, HdrH - 6, HIT_MODEL_BACK, NULL);
    if (BackHover) {
      UiFillRoundedRectAA (Canvas, PopX + 6, PopY + 4, PopW - 12, HdrH - 6, 6, Theme->BgHover);
    }

    DrawChevron (Canvas, PopX + 18, PopY + HdrH / 2, CHEVRON_LEFT, BackHover ? Theme->TextPrimary : Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + 28, PopY + 8, AgentStr (STRING_TOKEN (STR_POP_REASONING)), PopW - 44, Theme->TextPrimary);
    RegisterHitRectParam (PopX + 6, PopY + 4, PopW - 12, HdrH - 6, HIT_MODEL_BACK, NULL, 1);
    UiFillRect (Canvas, PopX + 1, PopY + HdrH, PopW - 2, 1, Theme->Border);

    for (Idx = 0; Idx < 4; Idx++) {
      if (IsHoveredRect (PopX + 6, PopY + HdrH + 6 + (INT32)Idx * RowH, PopW - 12, RowH, HIT_REASONING_ITEM, NULL)) {
        AnyHover = TRUE;
        break;
      }
    }

    CurY = PopY + HdrH + 6;
    for (Idx = 0; Idx < 4; Idx++) {
      CONST CHAR8  *Lbl   = AgentReasoningEffortLabel ((UINT8)Idx);
      BOOLEAN      IsCur  = (Idx == (UINTN)mUi.Config.ReasoningEffort);
      BOOLEAN      Hover  = IsHoveredRect (PopX + 6, CurY, PopW - 12, RowH, HIT_REASONING_ITEM, NULL);
      BOOLEAN      Highlt = Hover || (!AnyHover && (mUi.ModelPopupSel == Idx));

      if (Highlt) {
        UiFillRoundedRectAA (Canvas, PopX + 6, CurY, PopW - 12, RowH, 8, Theme->BgHover);
      }

      UiDrawText (
        Canvas,
        &mUi.FontPack,
        IsCur ? UI_FONT_BOLD : UI_FONT_REGULAR,
        PopX + 16,
        CurY + 10,
        Lbl,
        PopW - 48,
        Theme->TextPrimary
        );
      if (IsCur) {
        DrawCheckmark (Canvas, PopX + PopW - 22, CurY + RowH / 2, Theme->TextPrimary);
      }

      RegisterHitRectParam (PopX + 6, CurY, PopW - 12, RowH, HIT_REASONING_ITEM, NULL, (INT32)Idx);
      CurY += RowH;
    }

    return;
  }

  // MODEL_POPUP_MODELS (paginated model picker with back button)
  {
    INT32    RowH = 28;
    INT32    HdrH = 34;
    UINTN    Total;
    UINTN    PageCnt;
    UINTN    StartIdx;
    UINTN    EndIdx;
    UINTN    RowsOnPage;
    UINTN    Idx;
    CHAR8    TitleBuf[64];
    INT32    PrevX;
    INT32    NextX;
    BOOLEAN  BackHover;
    BOOLEAN  AnyHover = FALSE;

    Total   = (mUi.Config.ModelCount > 0) ? mUi.Config.ModelCount : 1;
    PageCnt = (Total + UI_MODEL_PAGE_SIZE - 1) / UI_MODEL_PAGE_SIZE;
    if (mUi.ModelPopupPage >= PageCnt) {
      mUi.ModelPopupPage = PageCnt - 1;
    }

    StartIdx   = mUi.ModelPopupPage * UI_MODEL_PAGE_SIZE;
    EndIdx     = StartIdx + UI_MODEL_PAGE_SIZE;
    if (EndIdx > Total) {
      EndIdx = Total;
    }

    RowsOnPage = EndIdx - StartIdx;
    PopW       = 420;
    if (PopW > (INT32)mUi.Width - 28) {
      PopW = (INT32)mUi.Width - 28;
    }

    PopH = HdrH + (INT32)RowsOnPage * RowH + 8;
    PopX = mUi.ModelBtnX + mUi.ModelBtnW - PopW;
    if (PopX < GetSidebarWidth () + 12) {
      PopX = GetSidebarWidth () + 12;
    }

    if (PopX + PopW > (INT32)mUi.Width - 14) {
      PopX = (INT32)mUi.Width - PopW - 14;
    }

    PopY = mUi.ModelBtnY - PopH - 8;
    if (PopY < UI_HEADER_H + 6) {
      PopY = UI_HEADER_H + 6;
    }

    UiFillRoundedRectAA (Canvas, PopX, PopY, PopW, PopH, 12, Theme->BgMain);
    UiDrawRoundedBorderAA (Canvas, PopX, PopY, PopW, PopH, 12, Theme->BorderStrong);

    // Header bar with "< Back" button
    {
      CONST CHAR8  *BackLbl = AgentStr (STRING_TOKEN (STR_BTN_BACK));
      INT32        BackTxtW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, BackLbl, AsciiStrLen (BackLbl));
      INT32        BackBtnW = BackTxtW + 24;
      UiFillRect (Canvas, PopX + 1, PopY + HdrH, PopW - 2, 1, Theme->Border);
      BackHover = IsHoveredRect (PopX + 6, PopY + 6, BackBtnW, 22, HIT_MODEL_BACK, NULL);
      if (BackHover) {
        UiFillRoundedRectAA (Canvas, PopX + 6, PopY + 6, BackBtnW, 22, 6, Theme->BgHover);
      }

      DrawChevron (Canvas, PopX + 16, PopY + 17, CHEVRON_LEFT, BackHover ? Theme->TextPrimary : Theme->TextMuted);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 24, PopY + 9, BackLbl, BackTxtW + 2, BackHover ? Theme->TextPrimary : Theme->TextSecondary);
      RegisterHitRectParam (PopX + 6, PopY + 6, BackBtnW, 22, HIT_MODEL_BACK, NULL, 0);

      AsciiSPrint (
        TitleBuf,
        sizeof (TitleBuf),
        AgentStr (STRING_TOKEN (STR_POP_MODELS_HDR_FMT)),
        (UINT32)(mUi.ModelPopupPage + 1),
        (UINT32)PageCnt,
        (UINT32)Total
        );
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + BackBtnW + 12, PopY + 9, TitleBuf, PopW - BackBtnW - 92, Theme->TextPrimary);
    }

    NextX = PopX + PopW - 34;
    PrevX = NextX - 30;
    DrawChevronButton (
      Canvas,
      PrevX,
      PopY + 6,
      26,
      22,
      CHEVRON_LEFT,
      (mUi.ModelPopupPage > 0),
      IsHoveredRect (PrevX, PopY + 6, 26, 22, HIT_MODEL_PREV, NULL),
      FALSE,
      Theme
      );
    if (mUi.ModelPopupPage > 0) {
      RegisterHitRect (PrevX, PopY + 6, 26, 22, HIT_MODEL_PREV, NULL);
    }

    DrawChevronButton (
      Canvas,
      NextX,
      PopY + 6,
      26,
      22,
      CHEVRON_RIGHT,
      (mUi.ModelPopupPage + 1 < PageCnt),
      IsHoveredRect (NextX, PopY + 6, 26, 22, HIT_MODEL_NEXT, NULL),
      FALSE,
      Theme
      );
    if (mUi.ModelPopupPage + 1 < PageCnt) {
      RegisterHitRect (NextX, PopY + 6, 26, 22, HIT_MODEL_NEXT, NULL);
    }

    CurY = PopY + HdrH + 4;
    if (mUi.Config.ModelCount == 0) {
      BOOLEAN  Hover = IsHoveredRect (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_MODEL_ITEM, NULL);
      if (Hover || (mUi.ModelPopupSel == 0)) {
        UiFillRoundedRectAA (Canvas, PopX + 6, CurY, PopW - 12, RowH - 2, 6, Theme->BgHover);
      }

      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + 14, CurY + 5, mUi.Config.Model, PopW - 50, Theme->TextPrimary);
      DrawCheckmark (Canvas, PopX + PopW - 22, CurY + (RowH - 2) / 2, Theme->TextPrimary);
      RegisterHitRectParam (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_MODEL_ITEM, NULL, -1);
      return;
    }

    for (Idx = StartIdx; Idx < EndIdx; Idx++) {
      if (IsHoveredRect (PopX + 6, CurY + (INT32)(Idx - StartIdx) * RowH, PopW - 12, RowH - 2, HIT_MODEL_ITEM, NULL)) {
        AnyHover = TRUE;
        break;
      }
    }

    for (Idx = StartIdx; Idx < EndIdx; Idx++) {
      CONST AGENT_MODEL_PROFILE  *P      = &mUi.Config.Models[Idx];
      BOOLEAN                    IsCur   = (Idx == mUi.Config.ActiveModelIdx);
      BOOLEAN                    Hover   = IsHoveredRect (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_MODEL_ITEM, NULL);
      BOOLEAN                    Highlt  = Hover || (!AnyHover && (mUi.ModelPopupSel == (Idx - StartIdx)));
      CHAR8                      Left[96];
      CHAR8                      Tag[40];
      INT32                      TagW;

      if (Highlt) {
        UiFillRoundedRectAA (Canvas, PopX + 6, CurY, PopW - 12, RowH - 2, 6, Theme->BgHover);
      }

      AsciiSPrint (Left, sizeof (Left), "%u. %a", (UINT32)(Idx + 1), P->Model);
      AsciiSPrint (Tag, sizeof (Tag), "%a \xC2\xB7 %a", P->Provider, (AgentAsciiStrniCmp (P->ApiUrl, "http://", 7) == 0) ? "HTTP" : "HTTPS");
      TagW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_MONO, Tag, AsciiStrLen (Tag));

      UiDrawText (Canvas, &mUi.FontPack, IsCur ? UI_FONT_BOLD : UI_FONT_REGULAR, PopX + 14, CurY + 5, Left, PopW - TagW - 58, Theme->TextPrimary);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, PopX + PopW - TagW - 34, CurY + 5, Tag, TagW + 4, Theme->TextMuted);
      if (IsCur) {
        DrawCheckmark (Canvas, PopX + PopW - 20, CurY + (RowH - 2) / 2, Theme->TextPrimary);
      }

      RegisterHitRectParam (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_MODEL_ITEM, NULL, (INT32)Idx);
      CurY += RowH;
    }
  }
}

#define UI_DISP_MODE_PAGE_SIZE  8

STATIC CONST UINT32  mDisplayScalePresets[] = { 100U, 125U, 150U, 175U, 200U, 250U, 300U };

typedef struct {
  INT32   ModeIdx; // -1 = Auto
  UINT32  W;
  UINT32  H;
} UI_DISP_MODE_ENTRY;

STATIC
UINTN
CollectDisplayScaleItems (
  OUT UINT32  *OutPcts,
  IN  UINTN   MaxItems
  )
{
  UINT32  PhysW = (mUi.PhysWidth > 0U) ? mUi.PhysWidth : mUi.Width;
  UINT32  PhysH = (mUi.PhysHeight > 0U) ? mUi.PhysHeight : mUi.Height;
  UINT32  MaxS  = ComputeMaxScalePct (PhysW, PhysH);
  UINTN   Count = 0;
  UINTN   Idx;

  if (MaxItems == 0) {
    return 0;
  }

  // Entry 0 is always Auto (0)
  OutPcts[Count++] = 0U;
  for (Idx = 0; (Idx < (sizeof (mDisplayScalePresets) / sizeof (mDisplayScalePresets[0]))) && (Count < MaxItems); Idx++) {
    if (mDisplayScalePresets[Idx] <= MaxS) {
      OutPcts[Count++] = mDisplayScalePresets[Idx];
    }
  }

  return Count;
}

STATIC
UINTN
CollectValidDisplayModes (
  OUT UI_DISP_MODE_ENTRY  *OutModes,
  IN  UINTN               MaxModes
  )
{
  UINTN                                 Count = 0;
  UINT32                                ModeIdx;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *Info;
  UINTN                                 InfoSize;

  if ((OutModes == NULL) || (MaxModes == 0)) {
    return 0;
  }

  // Entry 0 is always Auto (-1)
  OutModes[Count].ModeIdx = -1;
  OutModes[Count].W       = 0;
  OutModes[Count].H       = 0;
  Count++;

  if ((mUi.Gop == NULL) || (mUi.Gop->Mode == NULL)) {
    return Count;
  }

  for (ModeIdx = 0; (ModeIdx < mUi.Gop->Mode->MaxMode) && (Count < MaxModes); ModeIdx++) {
    Info     = NULL;
    InfoSize = 0;
    if (!EFI_ERROR (mUi.Gop->QueryMode (mUi.Gop, ModeIdx, &InfoSize, &Info)) && (Info != NULL)) {
      if ((Info->HorizontalResolution >= 640U) && (Info->VerticalResolution >= 480U)) {
        OutModes[Count].ModeIdx = (INT32)ModeIdx;
        OutModes[Count].W       = Info->HorizontalResolution;
        OutModes[Count].H       = Info->VerticalResolution;
        Count++;
      }

      FreePool (Info);
    }
  }

  return Count;
}

STATIC
VOID
RenderDisplayPopup (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  INT32  BarY = (INT32)mUi.Height - UI_STATUS_H;
  INT32  PopX;
  INT32  PopY;
  INT32  PopW;
  INT32  PopH;
  INT32  CurY;

  if (!mUi.DisplayPopupOpen || !mUi.UseGop) {
    return;
  }

  if (mUi.DisplayPopupView == DISPLAY_POPUP_ROOT) {
    UINT32   ScaleItems[10];
    UINTN    ScaleCnt   = CollectDisplayScaleItems (ScaleItems, 10);
    BOOLEAN  ShowModes  = (mUi.Gop != NULL) && (mUi.Gop->Mode != NULL) && (mUi.Gop->Mode->MaxMode > 1U);
    UINTN    TotalRows  = ScaleCnt + (ShowModes ? 1U : 0U);
    INT32    HdrH       = 30;
    INT32    RowH       = 30;
    UINT32   PhysW      = (mUi.PhysWidth > 0U) ? mUi.PhysWidth : mUi.Width;
    UINT32   PhysH      = (mUi.PhysHeight > 0U) ? mUi.PhysHeight : mUi.Height;
    UINTN    Idx;
    CHAR8    HdrBuf[64];
    BOOLEAN  AnyHover   = FALSE;

    if (mUi.DisplayPopupSel >= TotalRows) {
      mUi.DisplayPopupSel = 0;
    }

    PopW = 248;
    if (PopW > (INT32)mUi.Width - 24) {
      PopW = (INT32)mUi.Width - 24;
    }

    PopH = HdrH + (INT32)ScaleCnt * RowH + (ShowModes ? (RowH + 9) : 0) + 10;
    PopX = (mUi.DispBtnX > 0) ? mUi.DispBtnX : 12;
    if (PopX + PopW > (INT32)mUi.Width - 12) {
      PopX = (INT32)mUi.Width - PopW - 12;
    }

    if (PopX < 10) {
      PopX = 10;
    }

    PopY = BarY - PopH - 6;
    if (PopY < UI_HEADER_H + 6) {
      PopY = UI_HEADER_H + 6;
    }

    UiFillRoundedRectAA (Canvas, PopX, PopY, PopW, PopH, 12, Theme->BgMain);
    UiDrawRoundedBorderAA (Canvas, PopX, PopY, PopW, PopH, 12, Theme->BorderStrong);

    AsciiSPrint (
      HdrBuf,
      sizeof (HdrBuf),
      AgentStr (STRING_TOKEN (STR_DISP_HDR_FMT)),
      PhysW,
      PhysH,
      mUi.Width,
      mUi.Height
      );
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 14, PopY + 7, HdrBuf, PopW - 28, Theme->TextMuted);
    UiFillRect (Canvas, PopX + 1, PopY + HdrH, PopW - 2, 1, Theme->Border);

    for (Idx = 0; Idx < ScaleCnt; Idx++) {
      if (IsHoveredRect (PopX + 6, PopY + HdrH + 5 + (INT32)Idx * RowH, PopW - 12, RowH - 2, HIT_DISPLAY_SCALE_ITEM, NULL)) {
        AnyHover = TRUE;
        break;
      }
    }

    if (ShowModes && IsHoveredRect (PopX + 6, PopY + HdrH + 5 + (INT32)ScaleCnt * RowH + 9, PopW - 12, RowH - 2, HIT_DISPLAY_MENU_MODES, NULL)) {
      AnyHover = TRUE;
    }

    CurY = PopY + HdrH + 5;
    for (Idx = 0; Idx < ScaleCnt; Idx++) {
      UINT32   PctVal   = ScaleItems[Idx];
      UINT32   EffPct   = (PctVal == 0U) ? mUi.AutoScalePct : PctVal;
      UINT32   PrevW    = (PhysW * 100U + EffPct / 2U) / EffPct;
      UINT32   PrevH    = (PhysH * 100U + EffPct / 2U) / EffPct;
      BOOLEAN  IsCur    = (PctVal == 0U) ? (mUi.ScaleOverridePct == 0U) : (mUi.ScaleOverridePct == PctVal);
      BOOLEAN  Hover    = IsHoveredRect (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_DISPLAY_SCALE_ITEM, NULL);
      BOOLEAN  Highlt   = Hover || (!AnyHover && (mUi.DisplayPopupSel == Idx));
      CHAR8    Lbl[40];
      CHAR8    Res[32];
      INT32    ResW;

      if (Highlt) {
        UiFillRoundedRectAA (Canvas, PopX + 6, CurY, PopW - 12, RowH - 2, 7, Theme->BgHover);
      }

      if (PctVal == 0U) {
        AsciiSPrint (Lbl, sizeof (Lbl), AgentStr (STRING_TOKEN (STR_DISP_SCALE_AUTO_FMT)), mUi.AutoScalePct);
      } else {
        AsciiSPrint (Lbl, sizeof (Lbl), "%u%%", PctVal);
      }

      AsciiSPrint (Res, sizeof (Res), "%ux%u", PrevW, PrevH);
      ResW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_MONO, Res, AsciiStrLen (Res));

      UiDrawText (Canvas, &mUi.FontPack, IsCur ? UI_FONT_BOLD : UI_FONT_REGULAR, PopX + 14, CurY + 6, Lbl, PopW - ResW - 48, Theme->TextPrimary);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, PopX + PopW - 30 - ResW, CurY + 6, Res, ResW + 2, Theme->TextMuted);
      if (IsCur) {
        DrawCheckmark (Canvas, PopX + PopW - 18, CurY + (RowH - 2) / 2, Theme->TextPrimary);
      }

      RegisterHitRectParam (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_DISPLAY_SCALE_ITEM, NULL, (INT32)PctVal);
      CurY += RowH;
    }

    if (ShowModes) {
      BOOLEAN  Hover;
      BOOLEAN  Highlt;
      CHAR8    ModeVal[32];
      INT32    ModeValW;

      CurY += 4;
      UiFillRect (Canvas, PopX + 10, CurY, PopW - 20, 1, Theme->Border);
      CurY += 5;

      Hover  = IsHoveredRect (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_DISPLAY_MENU_MODES, NULL);
      Highlt = Hover || (!AnyHover && (mUi.DisplayPopupSel == ScaleCnt));
      if (Highlt) {
        UiFillRoundedRectAA (Canvas, PopX + 6, CurY, PopW - 12, RowH - 2, 7, Theme->BgHover);
      }

      AsciiSPrint (ModeVal, sizeof (ModeVal), "%ux%u", PhysW, PhysH);
      ModeValW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_MONO, ModeVal, AsciiStrLen (ModeVal));
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 14, CurY + 6, AgentStr (STRING_TOKEN (STR_DISP_RESOLUTION)), 88, Theme->TextPrimary);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, PopX + PopW - 26 - ModeValW, CurY + 6, ModeVal, ModeValW + 2, Theme->TextMuted);
      DrawChevron (Canvas, PopX + PopW - 16, CurY + (RowH - 2) / 2, CHEVRON_RIGHT, Theme->TextMuted);
      RegisterHitRect (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_DISPLAY_MENU_MODES, NULL);
    }

    return;
  }

  // DISPLAY_POPUP_MODES (paginated GOP resolution picker)
  {
    UI_DISP_MODE_ENTRY  Modes[48];
    UINTN               Total    = CollectValidDisplayModes (Modes, 48);
    UINTN               PageCnt  = (Total + UI_DISP_MODE_PAGE_SIZE - 1U) / UI_DISP_MODE_PAGE_SIZE;
    UINTN               StartIdx;
    UINTN               EndIdx;
    UINTN               RowsOnPage;
    UINTN               Idx;
    INT32               HdrH     = 34;
    INT32               RowH     = 28;
    INT32               PrevX;
    INT32               NextX;
    BOOLEAN             BackHover;
    BOOLEAN             AnyHover = FALSE;
    CONST CHAR8         *BackLbl = AgentStr (STRING_TOKEN (STR_BTN_BACK));
    INT32               BackTxtW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, BackLbl, AsciiStrLen (BackLbl));
    INT32               BackBtnW = BackTxtW + 24;
    CHAR8               TitleBuf[64];

    if (PageCnt == 0) {
      PageCnt = 1;
    }

    if (mUi.DisplayPopupPage >= PageCnt) {
      mUi.DisplayPopupPage = PageCnt - 1U;
    }

    StartIdx   = mUi.DisplayPopupPage * UI_DISP_MODE_PAGE_SIZE;
    EndIdx     = StartIdx + UI_DISP_MODE_PAGE_SIZE;
    if (EndIdx > Total) {
      EndIdx = Total;
    }

    RowsOnPage = EndIdx - StartIdx;
    if (mUi.DisplayPopupSel >= RowsOnPage) {
      mUi.DisplayPopupSel = 0;
    }

    PopW = 280;
    if (PopW > (INT32)mUi.Width - 24) {
      PopW = (INT32)mUi.Width - 24;
    }

    PopH = HdrH + (INT32)RowsOnPage * RowH + 10;
    PopX = (mUi.DispBtnX > 0) ? mUi.DispBtnX : 12;
    if (PopX + PopW > (INT32)mUi.Width - 12) {
      PopX = (INT32)mUi.Width - PopW - 12;
    }

    if (PopX < 10) {
      PopX = 10;
    }

    PopY = BarY - PopH - 6;
    if (PopY < UI_HEADER_H + 6) {
      PopY = UI_HEADER_H + 6;
    }

    UiFillRoundedRectAA (Canvas, PopX, PopY, PopW, PopH, 12, Theme->BgMain);
    UiDrawRoundedBorderAA (Canvas, PopX, PopY, PopW, PopH, 12, Theme->BorderStrong);

    UiFillRect (Canvas, PopX + 1, PopY + HdrH, PopW - 2, 1, Theme->Border);
    BackHover = IsHoveredRect (PopX + 6, PopY + 6, BackBtnW, 22, HIT_DISPLAY_BACK, NULL);
    if (BackHover) {
      UiFillRoundedRectAA (Canvas, PopX + 6, PopY + 6, BackBtnW, 22, 6, Theme->BgHover);
    }

    DrawChevron (Canvas, PopX + 16, PopY + 17, CHEVRON_LEFT, BackHover ? Theme->TextPrimary : Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 24, PopY + 9, BackLbl, BackTxtW + 2, BackHover ? Theme->TextPrimary : Theme->TextSecondary);
    RegisterHitRect (PopX + 6, PopY + 6, BackBtnW, 22, HIT_DISPLAY_BACK, NULL);

    AsciiSPrint (
      TitleBuf,
      sizeof (TitleBuf),
      AgentStr (STRING_TOKEN (STR_DISP_MODES_HDR_FMT)),
      (UINT32)(mUi.DisplayPopupPage + 1U),
      (UINT32)PageCnt
      );
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + BackBtnW + 10, PopY + 9, TitleBuf, PopW - BackBtnW - 84, Theme->TextPrimary);

    NextX = PopX + PopW - 32;
    PrevX = NextX - 28;
    DrawChevronButton (
      Canvas,
      PrevX,
      PopY + 6,
      24,
      22,
      CHEVRON_LEFT,
      (mUi.DisplayPopupPage > 0),
      IsHoveredRect (PrevX, PopY + 6, 24, 22, HIT_DISPLAY_MODE_PREV, NULL),
      FALSE,
      Theme
      );
    if (mUi.DisplayPopupPage > 0) {
      RegisterHitRect (PrevX, PopY + 6, 24, 22, HIT_DISPLAY_MODE_PREV, NULL);
    }

    DrawChevronButton (
      Canvas,
      NextX,
      PopY + 6,
      24,
      22,
      CHEVRON_RIGHT,
      (mUi.DisplayPopupPage + 1U < PageCnt),
      IsHoveredRect (NextX, PopY + 6, 24, 22, HIT_DISPLAY_MODE_NEXT, NULL),
      FALSE,
      Theme
      );
    if (mUi.DisplayPopupPage + 1U < PageCnt) {
      RegisterHitRect (NextX, PopY + 6, 24, 22, HIT_DISPLAY_MODE_NEXT, NULL);
    }

    CurY = PopY + HdrH + 5;
    for (Idx = StartIdx; Idx < EndIdx; Idx++) {
      if (IsHoveredRect (PopX + 6, CurY + (INT32)(Idx - StartIdx) * RowH, PopW - 12, RowH - 2, HIT_DISPLAY_MODE_ITEM, NULL)) {
        AnyHover = TRUE;
        break;
      }
    }

    for (Idx = StartIdx; Idx < EndIdx; Idx++) {
      BOOLEAN  IsCur  = (Modes[Idx].ModeIdx == -1)
                        ? (mUi.ModeOverride < 0)
                        : ((mUi.ModeOverride >= 0) && ((UINT32)Modes[Idx].ModeIdx == mUi.ActiveGopMode));
      BOOLEAN  Hover  = IsHoveredRect (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_DISPLAY_MODE_ITEM, NULL);
      BOOLEAN  Highlt = Hover || (!AnyHover && (mUi.DisplayPopupSel == (Idx - StartIdx)));
      CHAR8    Lbl[48];
      CHAR8    Tag[24];

      if (Highlt) {
        UiFillRoundedRectAA (Canvas, PopX + 6, CurY, PopW - 12, RowH - 2, 6, Theme->BgHover);
      }

      if (Modes[Idx].ModeIdx == -1) {
        AsciiSPrint (Lbl, sizeof (Lbl), "%a", AgentStr (STRING_TOKEN (STR_DISP_MODE_AUTO)));
        Tag[0] = '\0';
      } else {
        AsciiSPrint (Lbl, sizeof (Lbl), "%ux%u", Modes[Idx].W, Modes[Idx].H);
        AsciiSPrint (Tag, sizeof (Tag), "#%d", Modes[Idx].ModeIdx);
      }

      UiDrawText (Canvas, &mUi.FontPack, IsCur ? UI_FONT_BOLD : UI_FONT_REGULAR, PopX + 14, CurY + 5, Lbl, PopW - 76, Theme->TextPrimary);
      if (Tag[0] != '\0') {
        INT32  Tw = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_MONO, Tag, AsciiStrLen (Tag));
        UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, PopX + PopW - 30 - Tw, CurY + 5, Tag, Tw + 2, Theme->TextMuted);
      }

      if (IsCur) {
        DrawCheckmark (Canvas, PopX + PopW - 18, CurY + (RowH - 2) / 2, Theme->TextPrimary);
      }

      RegisterHitRectParam (PopX + 6, CurY, PopW - 12, RowH - 2, HIT_DISPLAY_MODE_ITEM, NULL, Modes[Idx].ModeIdx);
      CurY += RowH;
    }
  }
}

VOID
AgentUiUpdateConfig (
  IN CONST AGENT_CONFIG  *Config
  )
{
  if (Config != NULL) {
    CopyMem (&mUi.Config, Config, sizeof (AGENT_CONFIG));
    mUi.Config.AutoApprove    = mUi.AutoApprove;
    mUi.TouchpadNaturalScroll = Config->TouchpadNaturalScroll;
    AsciiSPrint (mUi.Config.Language, sizeof (mUi.Config.Language), "%a", AgentStrGetLanguage ());
    mUi.ModelPopupOpen     = FALSE;
    mUi.DisplayPopupOpen   = FALSE;
    AgentUiRender ();
  }
}

VOID
AgentUiSetTelemetry (
  IN CONST AGENT_TELEMETRY  *Telemetry
  )
{
  if (Telemetry != NULL) {
    CopyMem (&mUi.Telemetry, Telemetry, sizeof (AGENT_TELEMETRY));
  }
}

VOID
AgentUiSetSessions (
  IN CONST AGENT_SESSION_SLOT_INFO  *Slots,
  IN UINTN                          SlotCount,
  IN UINTN                          ActiveSlot,
  IN CONST CHAR8                    *ActiveTitle OPTIONAL
  )
{
  UINTN  Count = (SlotCount > AGENT_SESSION_MAX_SLOTS) ? AGENT_SESSION_MAX_SLOTS : SlotCount;

  ZeroMem (mUi.Sessions, sizeof (mUi.Sessions));
  if ((Slots != NULL) && (Count > 0)) {
    CopyMem (mUi.Sessions, Slots, Count * sizeof (AGENT_SESSION_SLOT_INFO));
  }

  mUi.SessionCount      = Count;
  mUi.ActiveSessionSlot = ActiveSlot;
  if ((ActiveTitle != NULL) && (ActiveTitle[0] != '\0')) {
    UINTN  Len = AgentUtf8SafeTruncLen (ActiveTitle, sizeof (mUi.ActiveSessionTitle) - 1U);
    CopyMem (mUi.ActiveSessionTitle, ActiveTitle, Len);
    mUi.ActiveSessionTitle[Len] = '\0';
  } else {
    mUi.ActiveSessionTitle[0] = '\0';
  }
}

VOID
AgentUiUpdateNetworkTelemetry (
  IN CONST CHAR8  *Ipv4Addr OPTIONAL,
  IN BOOLEAN      LinkUp
  )
{
  mUi.Telemetry.LinkUp = LinkUp;
  if (Ipv4Addr != NULL) {
    AsciiSPrint (mUi.Telemetry.Ipv4Addr, sizeof (mUi.Telemetry.Ipv4Addr), "%a", Ipv4Addr);
  } else {
    mUi.Telemetry.Ipv4Addr[0] = '\0';
  }
}

VOID
AgentUiSetStatus (
  IN CONST CHAR8  *StatusText,
  IN BOOLEAN      IsBusy
  )
{
  BOOLEAN  PrevBusy = mUi.IsBusy;

  if (!IsBusy || (!PrevBusy && IsBusy)) {
    mUi.CancelRequested = FALSE;
  }

  if (!PrevBusy && IsBusy) {
    mUi.BusyTickAccumMs     = 0;
    mUi.BusyElapsedSec      = 0;
    mUi.BusyLastRenderedSec = 0;
    ZeroMem (&mUi.BusyStartTime, sizeof (mUi.BusyStartTime));
    mUi.BusyStartValid = !EFI_ERROR (gRT->GetTime (&mUi.BusyStartTime, NULL));
  } else if (!IsBusy) {
    mUi.BusyTickAccumMs     = 0;
    mUi.BusyElapsedSec      = 0;
    mUi.BusyLastRenderedSec = 0;
    mUi.BusyStartValid      = FALSE;
  }

  mUi.IsBusy = IsBusy;
  if (StatusText != NULL) {
    if (IsBusy && mUi.CancelRequested) {
      AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "Stopping...");
    } else {
      AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "%a", StatusText);
    }
  }
}

VOID
AgentUiSetActiveTool (
  IN CONST CHAR8  *ToolName OPTIONAL
  )
{
  if ((ToolName == NULL) || (*ToolName == '\0')) {
    mUi.ActiveTool[0] = '\0';
  } else {
    AsciiSPrint (mUi.ActiveTool, sizeof (mUi.ActiveTool), "%a", ToolName);
  }
}

VOID
AgentUiAppendMessage (
  IN AGENT_MSG_ROLE  Role,
  IN CONST CHAR8     *Title,
  IN CONST CHAR8     *Text
  )
{
  UINTN  Idx;

  if (mUi.MessageCount >= UI_MAX_MESSAGES) {
    if (mUi.Messages[0].Text != NULL) {
      FreePool (mUi.Messages[0].Text);
    }

    for (Idx = 0; Idx + 1 < mUi.MessageCount; Idx++) {
      mUi.Messages[Idx] = mUi.Messages[Idx + 1];
    }

    mUi.MessageCount--;
  }

  mUi.Messages[mUi.MessageCount].Role      = Role;
  mUi.Messages[mUi.MessageCount].Collapsed =
    (Role == MSG_REASONING) || (Role == MSG_TOOL_CALL) || (Role == MSG_TOOL_RESULT);
  AsciiSPrint (
    mUi.Messages[mUi.MessageCount].Title,
    sizeof (mUi.Messages[mUi.MessageCount].Title),
    "%a",
    (Title != NULL) ? Title : ""
    );
  mUi.Messages[mUi.MessageCount].Text = AgentAsciiStrDup ((Text != NULL) ? Text : "");
  mUi.MessageCount++;
  mUi.ScrollLinesFromBottom = 0;

  if (!mUi.UseGop) {
    AsciiPrint ("\r\n[%a] %a\r\n", (Title != NULL) ? Title : "", (Text != NULL) ? Text : "");
  } else {
    AgentUiRender ();
  }
}

VOID
AgentUiUpdateLastMessage (
  IN AGENT_MSG_ROLE  Role,
  IN CONST CHAR8     *Title,
  IN CONST CHAR8     *Text
  )
{
  UINTN  Step;

  for (Step = 0; (Step < 2U) && (Step < mUi.MessageCount); Step++) {
    UI_MESSAGE  *M = &mUi.Messages[mUi.MessageCount - 1U - Step];
    if (M->Role == Role) {
      if (Title != NULL) {
        AsciiSPrint (M->Title, sizeof (M->Title), "%a", Title);
      }

      if (M->Text != NULL) {
        FreePool (M->Text);
      }

      M->Text = AgentAsciiStrDup ((Text != NULL) ? Text : "");
      mUi.ScrollLinesFromBottom = 0;
      return;
    }

    if ((M->Role != MSG_REASONING) && (M->Role != MSG_AI)) {
      break;
    }
  }

  AgentUiAppendMessage (Role, Title, Text);
}

VOID
AgentUiCollapseLastByRole (
  IN AGENT_MSG_ROLE  Role,
  IN UINTN           MinLines
  )
{
  UINTN        Lines = 1;
  CONST CHAR8  *P;
  UI_MESSAGE   *M;

  if (mUi.MessageCount == 0) {
    return;
  }

  M = &mUi.Messages[mUi.MessageCount - 1U];
  if ((M->Role != Role) || (M->Text == NULL)) {
    return;
  }

  for (P = M->Text; *P != '\0'; P++) {
    if (*P == '\n') {
      Lines++;
    }
  }

  if (Lines >= MinLines) {
    M->Collapsed = TRUE;
  }
}

BOOLEAN
AgentUiIsLastRoleCollapsed (
  IN AGENT_MSG_ROLE  Role
  )
{
  UINTN  Step;

  for (Step = 0; (Step < 2U) && (Step < mUi.MessageCount); Step++) {
    UI_MESSAGE  *M = &mUi.Messages[mUi.MessageCount - 1U - Step];
    if (M->Role == Role) {
      return M->Collapsed;
    }

    if ((M->Role != MSG_REASONING) && (M->Role != MSG_AI)) {
      break;
    }
  }

  return FALSE;
}

VOID
AgentUiSearchMessages (
  IN  CONST CHAR8   *Keyword OPTIONAL,
  OUT AGENT_STRBUF  *OutSummary OPTIONAL
  )
{
  UINTN  Idx;
  UINTN  Matches = 0;
  UINTN  LastIdx = 0;

  if ((Keyword == NULL) || (*Keyword == '\0')) {
    mUi.SearchQuery[0] = '\0';
    if (OutSummary != NULL) {
      AgentStrBufAppend (OutSummary, "Search filter cleared.");
    }

    return;
  }

  AsciiSPrint (mUi.SearchQuery, sizeof (mUi.SearchQuery), "%a", Keyword);
  for (Idx = 0; Idx < mUi.MessageCount; Idx++) {
    BOOLEAN  Hit = (AgentAsciiStriStr (mUi.Messages[Idx].Title, mUi.SearchQuery) != NULL) ||
                   ((mUi.Messages[Idx].Text != NULL) && (AgentAsciiStriStr (mUi.Messages[Idx].Text, mUi.SearchQuery) != NULL));
    if (Hit) {
      mUi.Messages[Idx].Collapsed = FALSE;
      Matches++;
      LastIdx = Idx;
      if ((OutSummary != NULL) && (Matches <= 8)) {
        AgentStrBufAppendFmt (OutSummary, "- [%u] %a\n", (UINT32)(Idx + 1U), mUi.Messages[Idx].Title);
      }
    }
  }

  if (OutSummary != NULL) {
    if (Matches == 0) {
      AgentStrBufAppendFmt (OutSummary, "No messages matched '%a'.", mUi.SearchQuery);
    } else {
      AgentStrBufAppendFmt (OutSummary, "Matched %u message(s) for '%a' (highlighted in amber). Use '/find' with no arg to clear.", (UINT32)Matches, mUi.SearchQuery);
    }
  }

  (VOID)LastIdx;
  mUi.ScrollLinesFromBottom = 0;
}

VOID
AgentUiClearMessages (
  VOID
  )
{
  UINTN  Idx;

  for (Idx = 0; Idx < mUi.MessageCount; Idx++) {
    if (mUi.Messages[Idx].Text != NULL) {
      FreePool (mUi.Messages[Idx].Text);
      mUi.Messages[Idx].Text = NULL;
    }
  }

  mUi.MessageCount          = 0;
  mUi.ScrollLinesFromBottom = 0;
  mUi.ExpandAnchorMsgIdx    = -1;
  AgentUiRender ();
}

STATIC
VOID
RenderBrandMenuPopup (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  INT32  SideW;
  INT32  H;
  INT32  FooterY;
  INT32  PopX;
  INT32  PopY;
  INT32  PopW;
  INT32  PopH;
  INT32  RowH = 34;

  if (!mUi.BrandMenuOpen || mUi.SidebarCollapsed) {
    return;
  }

  SideW   = GetSidebarWidth ();
  H       = (INT32)mUi.Height - UI_STATUS_H;
  FooterY = H - 46;
  PopW    = SideW - 16;
  if (PopW < 184) {
    PopW = 184;
  }

  PopX = 8;

  if (mUi.BrandMenuView == BRAND_MENU_LANG) {
    UINTN        LangCnt  = AgentStrGetLanguageCount ();
    UINTN        ActIdx   = AgentStrGetActiveLanguageIndex ();
    UINTN        Idx;
    INT32        HdrH     = 32;
    INT32        CurY;
    BOOLEAN      BackHover;
    BOOLEAN      AnyHover = FALSE;
    CONST CHAR8  *BackLbl = AgentStr (STRING_TOKEN (STR_BTN_BACK));
    INT32        BackTxtW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, BackLbl, AsciiStrLen (BackLbl));
    INT32        BackBtnW = BackTxtW + 22;

    if (LangCnt == 0) {
      LangCnt = 1;
    }

    if (mUi.BrandMenuSel >= LangCnt) {
      mUi.BrandMenuSel = 0;
    }

    PopH = HdrH + (INT32)LangCnt * RowH + 12;
    PopY = FooterY - PopH - 6;
    if (PopY < 8) {
      PopY = 8;
    }

    UiFillRoundedRectAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BgMain);
    UiDrawRoundedBorderAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BorderStrong);

    UiFillRect (Canvas, PopX + 1, PopY + HdrH, PopW - 2, 1, Theme->Border);
    BackHover = IsHoveredRect (PopX + 6, PopY + 5, BackBtnW, 22, HIT_BRAND_BACK, NULL);
    if (BackHover) {
      UiFillRoundedRectAA (Canvas, PopX + 6, PopY + 5, BackBtnW, 22, 6, Theme->BgHover);
    }

    DrawChevron (Canvas, PopX + 15, PopY + 16, CHEVRON_LEFT, BackHover ? Theme->TextPrimary : Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 23, PopY + 8, BackLbl, BackTxtW + 2, BackHover ? Theme->TextPrimary : Theme->TextSecondary);
    RegisterHitRect (PopX + 6, PopY + 5, BackBtnW, 22, HIT_BRAND_BACK, NULL);

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + BackBtnW + 10, PopY + 8, AgentStr (STRING_TOKEN (STR_MENU_LANGUAGE)), PopW - BackBtnW - 20, Theme->TextPrimary);

    for (Idx = 0; Idx < LangCnt; Idx++) {
      if (IsHoveredRect (PopX + 6, PopY + HdrH + 6 + (INT32)Idx * RowH, PopW - 12, RowH, HIT_BRAND_LANG_ITEM, NULL)) {
        AnyHover = TRUE;
        break;
      }
    }

    CurY = PopY + HdrH + 6;
    for (Idx = 0; Idx < LangCnt; Idx++) {
      CONST CHAR8  *Name   = AgentStrGetLanguageDisplayName (Idx);
      CONST CHAR8  *Tag    = AgentStrGetLanguageTag (Idx);
      BOOLEAN      IsCur   = (Idx == ActIdx);
      BOOLEAN      Hover   = IsHoveredRect (PopX + 6, CurY, PopW - 12, RowH, HIT_BRAND_LANG_ITEM, NULL);
      BOOLEAN      Highlt  = Hover || (!AnyHover && (mUi.BrandMenuSel == Idx));
      INT32        TagW    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_MONO, Tag, AsciiStrLen (Tag));

      if (Highlt) {
        UiFillRoundedRectAA (Canvas, PopX + 6, CurY, PopW - 12, RowH, 7, Theme->BgHover);
      }

      UiDrawText (Canvas, &mUi.FontPack, IsCur ? UI_FONT_BOLD : UI_FONT_REGULAR, PopX + 14, CurY + 9, Name, PopW - TagW - 48, Theme->TextPrimary);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, PopX + PopW - 30 - TagW, CurY + 9, Tag, TagW + 2, Theme->TextMuted);
      if (IsCur) {
        DrawCheckmark (Canvas, PopX + PopW - 18, CurY + RowH / 2, Theme->TextPrimary);
      }

      RegisterHitRectParam (PopX + 6, CurY, PopW - 12, RowH, HIT_BRAND_LANG_ITEM, NULL, (INT32)Idx);
      CurY += RowH;
    }

    return;
  }

  // BRAND_MENU_ROOT: 0 = Language, 1 = Help, 2 = About
  {
    BOOLEAN      LangHover;
    BOOLEAN      HelpHover;
    BOOLEAN      AboutHover;
    BOOLEAN      AnyHover;
    CONST CHAR8  *CurLangName = AgentStrGetLanguageDisplayName (AgentStrGetActiveLanguageIndex ());
    INT32        CurLangW     = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, CurLangName, AsciiStrLen (CurLangName));
    INT32        RowY;

    PopH = RowH * 3 + 16;
    PopY = FooterY - PopH - 6;
    if (PopY < 8) {
      PopY = 8;
    }

    UiFillRoundedRectAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BgMain);
    UiDrawRoundedBorderAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BorderStrong);

    LangHover  = IsHoveredRect (PopX + 6, PopY + 8, PopW - 12, RowH, HIT_BRAND_LANG_MENU, NULL);
    HelpHover  = IsHoveredRect (PopX + 6, PopY + 8 + RowH, PopW - 12, RowH, HIT_BRAND_HELP, NULL);
    AboutHover = IsHoveredRect (PopX + 6, PopY + 8 + RowH * 2, PopW - 12, RowH, HIT_BRAND_ABOUT, NULL);
    AnyHover   = LangHover || HelpHover || AboutHover;

    // Row 0: Language >
    RowY = PopY + 8;
    if (LangHover || (!AnyHover && (mUi.BrandMenuSel == 0))) {
      UiFillRoundedRectAA (Canvas, PopX + 6, RowY, PopW - 12, RowH, 7, Theme->BgHover);
    }

    UiDrawRoundedBorderAA (Canvas, PopX + 16, RowY + RowH / 2 - 8, 17, 17, 8, Theme->TextSecondary);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + 20, RowY + 9, "A", 12, Theme->TextPrimary);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 40, RowY + 9, AgentStr (STRING_TOKEN (STR_MENU_LANGUAGE)), PopW - CurLangW - 72, Theme->TextPrimary);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + PopW - 26 - CurLangW, RowY + 9, CurLangName, CurLangW + 2, Theme->TextMuted);
    DrawChevron (Canvas, PopX + PopW - 16, RowY + RowH / 2, CHEVRON_RIGHT, Theme->TextMuted);
    RegisterHitRect (PopX + 6, RowY, PopW - 12, RowH, HIT_BRAND_LANG_MENU, NULL);

    // Row 1: Help
    RowY = PopY + 8 + RowH;
    if (HelpHover || (!AnyHover && (mUi.BrandMenuSel == 1))) {
      UiFillRoundedRectAA (Canvas, PopX + 6, RowY, PopW - 12, RowH, 7, Theme->BgHover);
    }

    UiDrawRoundedBorderAA (Canvas, PopX + 16, RowY + RowH / 2 - 8, 17, 17, 8, Theme->TextSecondary);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + 21, RowY + 9, "?", 12, Theme->TextPrimary);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 40, RowY + 9, AgentStr (STRING_TOKEN (STR_MENU_HELP)), PopW - 56, Theme->TextPrimary);
    RegisterHitRect (PopX + 6, RowY, PopW - 12, RowH, HIT_BRAND_HELP, NULL);

    // Row 2: About
    RowY = PopY + 8 + RowH * 2;
    if (AboutHover || (!AnyHover && (mUi.BrandMenuSel == 2))) {
      UiFillRoundedRectAA (Canvas, PopX + 6, RowY, PopW - 12, RowH, 7, Theme->BgHover);
    }

    UiDrawRoundedBorderAA (Canvas, PopX + 16, RowY + RowH / 2 - 8, 17, 17, 8, Theme->TextSecondary);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + 22, RowY + 9, "i", 12, Theme->TextPrimary);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 40, RowY + 9, AgentStr (STRING_TOKEN (STR_MENU_ABOUT)), PopW - 56, Theme->TextPrimary);
    RegisterHitRect (PopX + 6, RowY, PopW - 12, RowH, HIT_BRAND_ABOUT, NULL);
  }
}

typedef struct {
  UI_CTX_ACTION  Action;
  UINT16         StrId;
  BOOLEAN        Checked;
  BOOLEAN        Enabled;
} UI_CTX_ENTRY;

STATIC
UINTN
BuildContextMenuItems (
  OUT UI_CTX_ENTRY  *Items,
  IN  UINTN         MaxItems
  )
{
  UINTN  N = 0;

  if ((Items == NULL) || (MaxItems == 0)) {
    return 0;
  }

  if (mUi.CtxMenuTarget == CTX_TARGET_INPUT) {
    if (N < MaxItems) {
      Items[N].Action  = CTX_ACT_PASTE;
      Items[N].StrId   = STRING_TOKEN (STR_CTX_PASTE);
      Items[N].Checked = FALSE;
      Items[N].Enabled = (mUi.Clipboard[0] != '\0');
      N++;
    }

    if (N < MaxItems) {
      Items[N].Action  = CTX_ACT_COPY_INPUT;
      Items[N].StrId   = STRING_TOKEN (STR_CTX_COPY_INPUT);
      Items[N].Checked = FALSE;
      Items[N].Enabled = (mUi.CurrentInputLen > 0);
      N++;
    }

    if (N < MaxItems) {
      Items[N].Action  = CTX_ACT_CLEAR_INPUT;
      Items[N].StrId   = STRING_TOKEN (STR_CTX_CLEAR_INPUT);
      Items[N].Checked = FALSE;
      Items[N].Enabled = (mUi.CurrentInputLen > 0);
      N++;
    }

    if (N < MaxItems) {
      Items[N].Action  = CTX_ACT_TOGGLE_IME;
      Items[N].StrId   = STRING_TOKEN (STR_CTX_TOGGLE_IME);
      Items[N].Checked = mUi.Ime.Enabled;
      Items[N].Enabled = TRUE;
      N++;
    }
  } else {
    if ((mUi.CtxMenuMsgIdx >= 0) && ((UINTN)mUi.CtxMenuMsgIdx < mUi.MessageCount) && (N < MaxItems)) {
      Items[N].Action  = CTX_ACT_COPY_MSG;
      Items[N].StrId   = STRING_TOKEN (STR_CTX_COPY_MSG);
      Items[N].Checked = FALSE;
      Items[N].Enabled = (mUi.Messages[mUi.CtxMenuMsgIdx].Text != NULL);
      N++;
    }

    if ((mUi.ScrollLinesFromBottom > 0) && (N < MaxItems)) {
      Items[N].Action  = CTX_ACT_SCROLL_BOTTOM;
      Items[N].StrId   = STRING_TOKEN (STR_CTX_SCROLL_BOTTOM);
      Items[N].Checked = FALSE;
      Items[N].Enabled = TRUE;
      N++;
    }

    if (N < MaxItems) {
      Items[N].Action  = CTX_ACT_NATURAL_SCROLL;
      Items[N].StrId   = STRING_TOKEN (STR_CTX_NATURAL_SCROLL);
      Items[N].Checked = mUi.TouchpadNaturalScroll;
      Items[N].Enabled = TRUE;
      N++;
    }

    if (N < MaxItems) {
      Items[N].Action  = CTX_ACT_TOGGLE_THEME;
      Items[N].StrId   = STRING_TOKEN (STR_CTX_THEME);
      Items[N].Checked = mUi.DarkMode;
      Items[N].Enabled = TRUE;
      N++;
    }

    if (N < MaxItems) {
      Items[N].Action  = CTX_ACT_EXPORT;
      Items[N].StrId   = STRING_TOKEN (STR_CTX_EXPORT);
      Items[N].Checked = FALSE;
      Items[N].Enabled = TRUE;
      N++;
    }

    if (N < MaxItems) {
      Items[N].Action  = CTX_ACT_CLEAR_CHAT;
      Items[N].StrId   = STRING_TOKEN (STR_CTX_CLEAR_CHAT);
      Items[N].Checked = FALSE;
      Items[N].Enabled = TRUE;
      N++;
    }
  }

  return N;
}

STATIC
INT32
FindMsgIdxAtY (
  IN INT32  MouseY
  )
{
  UINTN  Idx;

  for (Idx = 0; Idx < mUi.MsgHitCount; Idx++) {
    if ((MouseY >= mUi.MsgHits[Idx].YTop) && (MouseY < mUi.MsgHits[Idx].YBot)) {
      return mUi.MsgHits[Idx].MsgIdx;
    }
  }

  return -1;
}

STATIC
VOID
RenderContextMenu (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  UI_CTX_ENTRY  Items[8];
  UINTN         Count;
  UINTN         Idx;
  INT32         MenuW = 192;
  INT32         RowH  = 28;
  INT32         MenuH;
  INT32         Mx;
  INT32         My;
  INT32         CurY;

  if (!mUi.CtxMenuOpen) {
    return;
  }

  Count = BuildContextMenuItems (Items, 8);
  if (Count == 0) {
    mUi.CtxMenuOpen = FALSE;
    return;
  }

  if (mUi.CtxMenuSel >= Count) {
    mUi.CtxMenuSel = Count - 1;
  }

  for (Idx = 0; Idx < Count; Idx++) {
    CONST CHAR8  *Lbl = AgentStr (Items[Idx].StrId);
    INT32        W    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, Lbl, AsciiStrLen (Lbl)) + 44;
    if (W > MenuW) {
      MenuW = W;
    }
  }

  MenuH = (INT32)Count * RowH + 12;
  Mx    = mUi.CtxMenuX;
  My    = mUi.CtxMenuY;
  if (Mx + MenuW + 6 > (INT32)mUi.Width) {
    Mx = (INT32)mUi.Width - MenuW - 6;
  }

  if (My + MenuH + 6 > (INT32)mUi.Height - UI_STATUS_H) {
    My = (INT32)mUi.Height - UI_STATUS_H - MenuH - 6;
  }

  if (Mx < 4) Mx = 4;
  if (My < 4) My = 4;

  UiFillRoundedRectAA (Canvas, Mx + 2, My + 3, MenuW, MenuH, 10, Theme->BgCanvas);
  UiFillRoundedRectAA (Canvas, Mx, My, MenuW, MenuH, 10, Theme->BgMain);
  UiDrawRoundedBorderAA (Canvas, Mx, My, MenuW, MenuH, 10, Theme->BorderStrong);

  CurY = My + 6;
  for (Idx = 0; Idx < Count; Idx++) {
    CONST CHAR8  *Lbl   = AgentStr (Items[Idx].StrId);
    BOOLEAN      Hover  = IsHoveredRect (Mx + 6, CurY, MenuW - 12, RowH - 2, HIT_CTX_ITEM, NULL);
    BOOLEAN      IsSel  = (Idx == mUi.CtxMenuSel);
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fg;

    if (Hover || IsSel) {
      if (Hover) {
        mUi.CtxMenuSel = Idx;
      }

      UiFillRoundedRectAA (Canvas, Mx + 6, CurY, MenuW - 12, RowH - 2, 6, Theme->BgHover);
    }

    Fg = Items[Idx].Enabled ? Theme->TextPrimary : Theme->TextMuted;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, Mx + 14, CurY + 5, Lbl, MenuW - 40, Fg);
    if (Items[Idx].Checked) {
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, Mx + MenuW - 24, CurY + 5, "v", 16, Theme->Primary);
    }

    RegisterHitRectParam (Mx + 6, CurY, MenuW - 12, RowH - 2, HIT_CTX_ITEM, NULL, (INT32)Items[Idx].Action);
    CurY += RowH;
  }
}

STATIC
VOID
RenderInfoModal (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  UINTN    TotalPx;
  UINTN    Idx;
  INT32    DlgW;
  INT32    DlgH;
  INT32    DlgX;
  INT32    DlgY;
  INT32    CloseX;
  INT32    CloseY;
  INT32    Y;
  BOOLEAN  CloseHover;
  CHAR8    Line[160];

  if (mUi.InfoModalKind == UI_INFO_MODAL_NONE) {
    return;
  }

  TotalPx = (UINTN)mUi.Width * mUi.Height;
  for (Idx = 0; Idx < TotalPx; Idx++) {
    mUi.BaseFb[Idx].Red   = (UINT8)(((UINT32)mUi.BaseFb[Idx].Red * 5U) / 8U);
    mUi.BaseFb[Idx].Green = (UINT8)(((UINT32)mUi.BaseFb[Idx].Green * 5U) / 8U);
    mUi.BaseFb[Idx].Blue  = (UINT8)(((UINT32)mUi.BaseFb[Idx].Blue * 5U) / 8U);
  }

  // Block clicks to background UI while modal is open.
  mUi.HitCount = 0;
  RegisterHitRect (0, 0, (INT32)mUi.Width, (INT32)mUi.Height, HIT_MODAL_BACKDROP, NULL);

  if (mUi.InfoModalKind == UI_INFO_MODAL_HELP) {
    DlgW = 640;
    DlgH = 504;
  } else {
    DlgW = 540;
    DlgH = 392;
  }

  if (DlgW > (INT32)mUi.Width - 36) {
    DlgW = (INT32)mUi.Width - 36;
  }

  if (DlgH > (INT32)mUi.Height - 36) {
    DlgH = (INT32)mUi.Height - 36;
  }

  DlgX = ((INT32)mUi.Width - DlgW) / 2;
  DlgY = ((INT32)mUi.Height - DlgH) / 2;

  UiFillRoundedRectAA (Canvas, DlgX, DlgY, DlgW, DlgH, 12, Theme->BgMain);
  UiDrawRoundedBorderAA (Canvas, DlgX, DlgY, DlgW, DlgH, 12, Theme->BorderStrong);
  RegisterHitRect (DlgX, DlgY, DlgW, DlgH, HIT_MODAL_BODY, NULL);

  // Header & close button
  UiFillRect (Canvas, DlgX + 1, DlgY + 46, DlgW - 2, 1, Theme->Border);
  UiDrawText (
    Canvas,
    &mUi.FontPack,
    UI_FONT_BOLD,
    DlgX + 20,
    DlgY + 15,
    (mUi.InfoModalKind == UI_INFO_MODAL_HELP)
      ? AgentStr (STRING_TOKEN (STR_MODAL_HELP_TITLE))
      : AgentStr (STRING_TOKEN (STR_MODAL_ABOUT_TITLE)),
    DlgW - 110,
    Theme->TextPrimary
    );

  {
    CONST CHAR8  *CloseLbl = AgentStr (STRING_TOKEN (STR_BTN_CLOSE));
    INT32        CloseW    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, CloseLbl, AsciiStrLen (CloseLbl)) + 20;
    if (CloseW < 52) { CloseW = 52; }
    CloseX     = DlgX + DlgW - CloseW - 16;
    CloseY     = DlgY + 10;
    CloseHover = IsHoveredRect (CloseX, CloseY, CloseW, 26, HIT_MODAL_CLOSE, NULL);
    UiDrawButton (Canvas, &mUi.FontPack, CloseX, CloseY, CloseW, 26, CloseLbl, FALSE, FALSE, CloseHover, Theme);
    RegisterHitRect (CloseX, CloseY, CloseW, 26, HIT_MODAL_CLOSE, NULL);
  }

  Y = DlgY + 60;
  if (mUi.InfoModalKind == UI_INFO_MODAL_HELP) {
    STATIC CONST struct {
      CONST CHAR8    *Cmd;
      EFI_STRING_ID  CmdId;
      EFI_STRING_ID  DescId;
    } mHelpRows[] = {
      { "/new  /resume  /save  /compact",      0,                                  STRING_TOKEN (STR_HELP_CMD_1) },
      { "/model  /models  /config  /status",   0,                                  STRING_TOKEN (STR_HELP_CMD_2) },
      { "/reasoning [off|low|medium|high]",    0,                                  STRING_TOKEN (STR_HELP_CMD_3) },
      { "/lang [zh-CN|en-US|auto|list]",       0,                                  STRING_TOKEN (STR_HELP_CMD_4) },
      { NULL,                                  STRING_TOKEN (STR_HELP_CMD_5_SYN),  STRING_TOKEN (STR_HELP_CMD_5) },
      { NULL,                                  STRING_TOKEN (STR_HELP_CMD_6_SYN),  STRING_TOKEN (STR_HELP_CMD_6) },
      { "/policy  /audit  /rollback  /ro",     0,                                  STRING_TOKEN (STR_HELP_CMD_7) },
      { "/net  /reconnect  /testapi  /export", 0,                                  STRING_TOKEN (STR_HELP_CMD_8) }
    };

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_HELP_SEC_CTRL)), DlgW - 40, Theme->TextPrimary);
    Y += 23;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_HELP_CTRL_1)), DlgW - 40, Theme->TextSecondary);
    Y += 20;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_HELP_CTRL_2)), DlgW - 40, Theme->TextSecondary);
    Y += 20;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_HELP_CTRL_3)), DlgW - 40, Theme->TextSecondary);
    Y += 20;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_HELP_CTRL_4)), DlgW - 40, Theme->TextSecondary);
    Y += 28;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_HELP_SEC_CMDS)), DlgW - 40, Theme->TextPrimary);
    Y += 23;
    for (Idx = 0; Idx < (sizeof (mHelpRows) / sizeof (mHelpRows[0])); Idx++) {
      CONST CHAR8  *CmdText = (mHelpRows[Idx].Cmd != NULL) ? mHelpRows[Idx].Cmd : AgentStr (mHelpRows[Idx].CmdId);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, DlgX + 20, Y, CmdText, 316, Theme->TextPrimary);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 340, Y, AgentStr (mHelpRows[Idx].DescId), DlgW - 358, Theme->TextSecondary);
      Y += 22;
    }

    Y += 8;
    UiFillRect (Canvas, DlgX + 20, Y, DlgW - 40, 1, Theme->Border);
    Y += 12;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_HELP_SEC_LUA)), DlgW - 40, Theme->TextPrimary);
    Y += 22;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_HELP_LUA_1)), DlgW - 40, Theme->TextSecondary);
    Y += 20;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_HELP_LUA_2)), DlgW - 40, Theme->TextSecondary);
  } else {
    INT32  ValX = DlgX + 108;

    UiFillRoundedRectAA (Canvas, DlgX + 20, Y + 2, 26, 26, 7, Theme->TextPrimary);
    UiFillCircleAA (Canvas, DlgX + 33, Y + 15, 5, Theme->BgMain);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 56, Y + 7, "UEFI Native AI Agent  v2.3", DlgW - 76, Theme->TextPrimary);
    Y += 38;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_ABOUT_DESC1)), DlgW - 40, Theme->TextSecondary);
    Y += 20;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_ABOUT_DESC2)), DlgW - 40, Theme->TextMuted);
    Y += 28;

    UiFillRect (Canvas, DlgX + 20, Y, DlgW - 40, 1, Theme->Border);
    Y += 16;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_ABOUT_LBL_AUTHOR)), 80, Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, ValX, Y, "bin", DlgW - 128, Theme->TextPrimary);
    Y += 24;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_ABOUT_LBL_WECHAT)), 80, Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, ValX, Y, AgentStr (STRING_TOKEN (STR_ABOUT_WECHAT_NAME)), DlgW - 128, Theme->TextPrimary);
    Y += 24;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_ABOUT_LBL_BLOG)), 80, Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, ValX, Y, "https://ay123.net", DlgW - 128, Theme->Primary);
    Y += 24;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_ABOUT_LBL_LICENSE)), 80, Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, ValX, Y, "Copyright (c) 2026 bin. BSD-2-Clause-Patent.", DlgW - 128, Theme->TextSecondary);
    Y += 24;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_ABOUT_LBL_RUNTIME)), 80, Theme->TextMuted);
    AsciiSPrint (
      Line,
      sizeof (Line),
      AgentStr (STRING_TOKEN (STR_ABOUT_RUNTIME_FMT)),
      mUi.Telemetry.UefiVersion,
      (UINT32)AgentToolsCount (),
      (mUi.PhysWidth > 0U) ? mUi.PhysWidth : mUi.Width,
      (mUi.PhysHeight > 0U) ? mUi.PhysHeight : mUi.Height
      );
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, ValX, Y, Line, DlgW - 128, Theme->TextSecondary);
    Y += 30;

    UiFillRect (Canvas, DlgX + 20, Y, DlgW - 40, 1, Theme->Border);
    Y += 12;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_ABOUT_FOOT1)), DlgW - 40, Theme->TextMuted);
    Y += 19;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, AgentStr (STRING_TOKEN (STR_ABOUT_FOOT2)), DlgW - 40, Theme->TextMuted);
  }

  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, DlgY + DlgH - 28, AgentStr (STRING_TOKEN (STR_MODAL_CLOSE_HINT)), DlgW - 40, Theme->TextMuted);
}

VOID
AgentUiRender (
  VOID
  )
{
  UI_CANVAS       Canvas;
  CONST UI_THEME  *Theme;

  if (!mUi.UseGop || (mUi.Gop == NULL) || (mUi.BaseFb == NULL) || (mUi.Fb == NULL)) {
    return;
  }

  mUi.InRender  = TRUE;
  Theme         = CurrentTheme ();
  Canvas.Pixels = mUi.BaseFb;
  Canvas.Width  = mUi.Width;
  Canvas.Height = mUi.Height;
  mUi.HitCount  = 0;

  RenderHeader (&Canvas, Theme);
  RenderSidebar (&Canvas, Theme);
  RenderChatArea (&Canvas, Theme);
  RenderComposer (&Canvas, Theme);
  RenderStatusBar (&Canvas, Theme);
  RenderKbFocusRing (&Canvas, Theme);
  RenderImePopup (&Canvas, Theme);
  RenderSlashPopup (&Canvas, Theme);
  RenderModelPopup (&Canvas, Theme);
  RenderDisplayPopup (&Canvas, Theme);
  RenderBrandMenuPopup (&Canvas, Theme);
  RenderInfoModal (&Canvas, Theme);
  RenderContextMenu (&Canvas, Theme);

  mUi.HoveredIdx = mUi.HasMouse ? FindHitRectAt (mUi.MouseX, mUi.MouseY) : -1;
  PresentFrame ();
  mUi.InRender = FALSE;
}

STATIC
VOID
PushCommandHistory (
  IN CONST CHAR8  *Line
  )
{
  UINTN  Idx;

  if ((Line == NULL) || (*Line == '\0')) {
    return;
  }

  if (mUi.HistoryCount >= UI_HISTORY_SIZE) {
    if (mUi.History[0] != NULL) {
      FreePool (mUi.History[0]);
    }

    for (Idx = 0; Idx + 1 < mUi.HistoryCount; Idx++) {
      mUi.History[Idx] = mUi.History[Idx + 1];
    }

    mUi.HistoryCount--;
  }

  mUi.History[mUi.HistoryCount++] = AgentAsciiStrDup (Line);
}

STATIC
VOID
PopulateToolTemplate (
  IN CONST CHAR8  *ToolName
  )
{
  if (AgentAsciiStriCmp (ToolName, "sys_info") == 0 ||
      AgentAsciiStriCmp (ToolName, "mem_map") == 0 ||
      AgentAsciiStriCmp (ToolName, "acpi_list") == 0 ||
      AgentAsciiStriCmp (ToolName, "pci_scan") == 0 ||
      AgentAsciiStriCmp (ToolName, "disk_list") == 0 ||
      AgentAsciiStriCmp (ToolName, "net_status") == 0 ||
      AgentAsciiStriCmp (ToolName, "nvram_list") == 0 ||
      AgentAsciiStriCmp (ToolName, "fs_list") == 0)
  {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run %a", ToolName);
  } else if (AgentAsciiStriCmp (ToolName, "io_read") == 0) {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run io_read {\"port\":\"0x80\",\"width\":8}");
  } else if (AgentAsciiStriCmp (ToolName, "io_write") == 0) {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run io_write {\"port\":\"0x80\",\"width\":8,\"value\":\"0x42\"}");
  } else if (AgentAsciiStriCmp (ToolName, "mem_read") == 0) {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run mem_read {\"address\":\"0xFEE00020\",\"width\":32,\"count\":2}");
  } else if (AgentAsciiStriCmp (ToolName, "cpu_cpuid") == 0) {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run cpu_cpuid {\"leaf\":0}");
  } else if (AgentAsciiStriCmp (ToolName, "msr_read") == 0) {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run msr_read {\"msr\":\"0x1B\"}");
  } else if (AgentAsciiStriCmp (ToolName, "cmos_read") == 0) {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run cmos_read {\"offset\":0,\"length\":16}");
  } else if (AgentAsciiStriCmp (ToolName, "pci_cfg_read") == 0) {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run pci_cfg_read {\"bus\":0,\"dev\":0,\"func\":0,\"offset\":0,\"width\":32,\"count\":4}");
  } else if (AgentAsciiStriCmp (ToolName, "disk_read_lba") == 0) {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run disk_read_lba {\"disk_index\":0,\"lba\":0,\"preview_bytes\":64}");
  } else if (AgentAsciiStriCmp (ToolName, "fs_read") == 0) {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run fs_read {\"path\":\"\\\\startup.nsh\"}");
  } else if (AgentAsciiStriCmp (ToolName, "lua_exec") == 0) {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run lua_exec {\"code\":\"print(efi.info().vendor)\",\"read_only\":true}");
  } else {
    AsciiSPrint (mUi.CurrentInput, sizeof (mUi.CurrentInput), "/run %a ", ToolName);
  }

  mUi.CurrentInputLen  = AsciiStrLen (mUi.CurrentInput);
  mUi.CurrentCursorPos = mUi.CurrentInputLen;
  mUi.InputViewOffset  = 0;
}

STATIC
BOOLEAN
HandleCommonUiHit (
  IN CONST UI_HIT_RECT  *Hr
  )
{
  if (Hr == NULL) {
    return FALSE;
  }

  switch (Hr->Action) {
    case HIT_THEME_TOGGLE:
      mUi.DarkMode = !mUi.DarkMode;
      return TRUE;

    case HIT_SIDEBAR_TOGGLE:
      mUi.SidebarCollapsed = !mUi.SidebarCollapsed;
      if (mUi.SidebarCollapsed) {
        mUi.BrandMenuOpen = FALSE;
      }

      return TRUE;

    case HIT_SIDEBAR_TOOLS_TOGGLE:
      mUi.SidebarToolsOpen = !mUi.SidebarToolsOpen;
      return TRUE;

    case HIT_SIDEBAR_SYS_TOGGLE:
      mUi.SidebarSysOpen = !mUi.SidebarSysOpen;
      return TRUE;

    case HIT_RAW_TOGGLE:
      AgentUiSetRawMode (!AgentUiGetRawMode ());
      return TRUE;

    case HIT_CONFIRM_TOGGLE:
      AgentUiSetAutoApprove (!mUi.AutoApprove);
      return TRUE;

    case HIT_SCROLL_BOTTOM:
      mUi.ScrollLinesFromBottom = 0;
      return TRUE;

    case HIT_BTN_STOP:
      if (mUi.IsBusy) {
        mUi.CancelRequested = TRUE;
        AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "%a", AgentStr (STRING_TOKEN (STR_STATUS_STOPPING)));
        return TRUE;
      }

      return FALSE;

    case HIT_TOOL_PREV_PAGE:
      if (mUi.ToolGridPage > 0) {
        mUi.ToolGridPage--;
        return TRUE;
      }

      return FALSE;

    case HIT_TOOL_NEXT_PAGE:
      mUi.ToolGridPage++;
      return TRUE;

    case HIT_CARD_TOGGLE:
      if ((Hr->Param >= 0) && ((UINTN)Hr->Param < mUi.MessageCount)) {
        mUi.Messages[Hr->Param].Collapsed = !mUi.Messages[Hr->Param].Collapsed;
        mUi.ExpandAnchorMsgIdx            = mUi.Messages[Hr->Param].Collapsed ? -1 : Hr->Param;
        return TRUE;
      }

      return FALSE;

    case HIT_CARD_COPY:
      if ((Hr->Param >= 0) && ((UINTN)Hr->Param < mUi.MessageCount) && (mUi.Messages[Hr->Param].Text != NULL)) {
        CONST CHAR8  *Src = mUi.Messages[Hr->Param].Text;
        CONST CHAR8  *Hex = AgentAsciiStriStr (Src, "0x");
        CHAR8        Clip[65];
        UINTN        Len = 0;

        if (Hex != NULL) {
          Clip[Len++] = Hex[0];
          Clip[Len++] = Hex[1];
          Hex += 2;
          while ((Len + 1 < sizeof (Clip)) &&
                 (((*Hex >= '0') && (*Hex <= '9')) ||
                  ((*Hex >= 'a') && (*Hex <= 'f')) ||
                  ((*Hex >= 'A') && (*Hex <= 'F'))))
          {
            Clip[Len++] = *Hex++;
          }
        } else {
          while ((*Src == ' ') || (*Src == '\r') || (*Src == '\n')) {
            Src++;
          }

          while ((*Src != '\0') && (*Src != '\r') && (*Src != '\n') && (Len + 1 < sizeof (Clip))) {
            Clip[Len++] = *Src++;
          }
        }

        Clip[Len] = '\0';
        if (Len > 0) {
          CopyUtf8Safe (mUi.Clipboard, sizeof (mUi.Clipboard), Clip);
          InputInsertBytesAtCursor (Clip, Len);
          AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "%a", AgentStr (STRING_TOKEN (STR_STATUS_COPIED)));
        }

        return TRUE;
      }

      return FALSE;

    default:
      return FALSE;
  }
}

STATIC
BOOLEAN
IsNoArgAutoRunTool (
  IN CONST CHAR8  *ToolName
  )
{
  return (AgentAsciiStriCmp (ToolName, "sys_info") == 0) ||
         (AgentAsciiStriCmp (ToolName, "mem_map") == 0) ||
         (AgentAsciiStriCmp (ToolName, "acpi_list") == 0) ||
         (AgentAsciiStriCmp (ToolName, "pci_scan") == 0) ||
         (AgentAsciiStriCmp (ToolName, "disk_list") == 0) ||
         (AgentAsciiStriCmp (ToolName, "net_status") == 0) ||
         (AgentAsciiStriCmp (ToolName, "nvram_list") == 0) ||
         (AgentAsciiStriCmp (ToolName, "fs_list") == 0);
}

STATIC
BOOLEAN
DispatchUiHitAction (
  IN  CONST UI_HIT_RECT  *Hr,
  OUT CHAR8              *OutBuffer,
  IN  UINTN              BufferSize,
  OUT BOOLEAN            *QuitRequested
  )
{
  if (Hr == NULL) {
    return FALSE;
  }

  if (Hr->Action == HIT_SLASH_PREV) {
    if (mUi.SlashPopupScroll >= UI_SLASH_VISIBLE_ROWS) {
      mUi.SlashPopupScroll -= UI_SLASH_VISIBLE_ROWS;
    } else {
      mUi.SlashPopupScroll = 0;
    }

    mUi.SlashPopupSel       = mUi.SlashPopupScroll;
    mUi.SlashPopupNavigated = TRUE;
    AgentUiRender ();
  } else if (Hr->Action == HIT_SLASH_NEXT) {
    UINTN  SlashCnt = CollectSlashPopupItems (mUi.CurrentInput, mSlashPopupItems, UI_SLASH_MAX_ITEMS);
    if (mUi.SlashPopupScroll + UI_SLASH_VISIBLE_ROWS < SlashCnt) {
      mUi.SlashPopupScroll += UI_SLASH_VISIBLE_ROWS;
      mUi.SlashPopupSel     = mUi.SlashPopupScroll;
      mUi.SlashPopupNavigated = TRUE;
      AgentUiRender ();
    }
  } else if (Hr->Action == HIT_SLASH_ITEM) {
    UINTN  SlashCnt = CollectSlashPopupItems (mUi.CurrentInput, mSlashPopupItems, UI_SLASH_MAX_ITEMS);
    if ((Hr->Param >= 0) && ((UINTN)Hr->Param < SlashCnt)) {
      CONST CHAR8  *SelText = mSlashPopupItems[Hr->Param].InsertText;
      UINTN        SelLen   = AsciiStrLen (SelText);
      if ((SelLen > 0) && (SelText[SelLen - 1U] == ' ')) {
        InputSetText (SelText);
        AgentUiRender ();
      } else {
        AsciiSPrint (OutBuffer, BufferSize, "%a", SelText);
        PushCommandHistory (OutBuffer);
        InputReset ();
        mUi.KbFocus.Active = FALSE;
        AgentUiRender ();
        return TRUE;
      }
    }
  } else if (Hr->Action == HIT_BRAND_MENU) {
    mUi.BrandMenuOpen = !mUi.BrandMenuOpen;
    if (mUi.BrandMenuOpen) {
      mUi.ModelPopupOpen   = FALSE;
      mUi.DisplayPopupOpen = FALSE;
      mUi.BrandMenuView    = BRAND_MENU_ROOT;
      mUi.BrandMenuSel     = 0;
      mUi.KbFocus.Active   = FALSE;
    }

    AgentUiRender ();
  } else if (Hr->Action == HIT_BRAND_LANG_MENU) {
    mUi.BrandMenuView = BRAND_MENU_LANG;
    mUi.BrandMenuSel  = AgentStrGetActiveLanguageIndex ();
    AgentUiRender ();
  } else if (Hr->Action == HIT_BRAND_BACK) {
    mUi.BrandMenuView = BRAND_MENU_ROOT;
    mUi.BrandMenuSel  = 0;
    AgentUiRender ();
  } else if (Hr->Action == HIT_BRAND_LANG_ITEM) {
    if (Hr->Param >= 0) {
      AgentUiSetLanguage (AgentStrGetLanguageTag ((UINTN)Hr->Param));
    }

    mUi.BrandMenuOpen  = FALSE;
    mUi.BrandMenuView  = BRAND_MENU_ROOT;
    mUi.KbFocus.Active = FALSE;
    AgentUiRender ();
  } else if (Hr->Action == HIT_BRAND_HELP) {
    mUi.BrandMenuOpen  = FALSE;
    mUi.InfoModalKind  = UI_INFO_MODAL_HELP;
    mUi.KbFocus.Active = FALSE;
    AgentUiRender ();
  } else if (Hr->Action == HIT_BRAND_ABOUT) {
    mUi.BrandMenuOpen  = FALSE;
    mUi.InfoModalKind  = UI_INFO_MODAL_ABOUT;
    mUi.KbFocus.Active = FALSE;
    AgentUiRender ();
  } else if (Hr->Action == HIT_DISPLAY_PICKER) {
    mUi.DisplayPopupOpen = !mUi.DisplayPopupOpen;
    if (mUi.DisplayPopupOpen) {
      mUi.ModelPopupOpen   = FALSE;
      mUi.BrandMenuOpen    = FALSE;
      mUi.DisplayPopupView = DISPLAY_POPUP_ROOT;
      mUi.DisplayPopupSel  = 0;
      mUi.DisplayPopupPage = 0;
      mUi.KbFocus.Active   = FALSE;
    }

    AgentUiRender ();
  } else if (Hr->Action == HIT_DISPLAY_MENU_MODES) {
    mUi.DisplayPopupView = DISPLAY_POPUP_MODES;
    mUi.DisplayPopupPage = 0;
    mUi.DisplayPopupSel  = 0;
    AgentUiRender ();
  } else if (Hr->Action == HIT_DISPLAY_BACK) {
    mUi.DisplayPopupView = DISPLAY_POPUP_ROOT;
    mUi.DisplayPopupSel  = 0;
    AgentUiRender ();
  } else if (Hr->Action == HIT_DISPLAY_MODE_PREV) {
    if (mUi.DisplayPopupPage > 0) {
      mUi.DisplayPopupPage--;
      mUi.DisplayPopupSel = 0;
      AgentUiRender ();
    }
  } else if (Hr->Action == HIT_DISPLAY_MODE_NEXT) {
    UI_DISP_MODE_ENTRY  Modes[48];
    UINTN               Total   = CollectValidDisplayModes (Modes, 48);
    UINTN               PageCnt = (Total + UI_DISP_MODE_PAGE_SIZE - 1U) / UI_DISP_MODE_PAGE_SIZE;
    if (mUi.DisplayPopupPage + 1U < PageCnt) {
      mUi.DisplayPopupPage++;
      mUi.DisplayPopupSel = 0;
      AgentUiRender ();
    }
  } else if (Hr->Action == HIT_DISPLAY_SCALE_ITEM) {
    mUi.DisplayPopupOpen = FALSE;
    mUi.KbFocus.Active   = FALSE;
    mUi.ScaleOverridePct = (Hr->Param >= 0) ? (UINT32)Hr->Param : 0U;
    ConfigureVirtualCanvas ();
    AgentUiRender ();
  } else if (Hr->Action == HIT_DISPLAY_MODE_ITEM) {
    mUi.DisplayPopupOpen = FALSE;
    mUi.KbFocus.Active   = FALSE;
    mUi.ModeOverride     = Hr->Param;
    if (!mUi.EdidValid) {
      ProbeDisplayEdid ();
    }

    SelectAndApplyGopMode ();
    ConfigureVirtualCanvas ();
    AgentUiRender ();
  } else if (Hr->Action == HIT_MODEL_PICKER) {
    mUi.ModelPopupOpen = !mUi.ModelPopupOpen;
    if (mUi.ModelPopupOpen) {
      mUi.BrandMenuOpen    = FALSE;
      mUi.DisplayPopupOpen = FALSE;
      mUi.ModelPopupView   = MODEL_POPUP_ROOT;
      mUi.ModelPopupSel    = 0;
      mUi.ModelPopupPage   = mUi.Config.ActiveModelIdx / UI_MODEL_PAGE_SIZE;
      mUi.KbFocus.Active   = FALSE;
    }

    AgentUiRender ();
  } else if (Hr->Action == HIT_MODEL_MENU_MODELS) {
    mUi.ModelPopupView = MODEL_POPUP_MODELS;
    mUi.ModelPopupPage = (mUi.Config.ModelCount > 0) ? (mUi.Config.ActiveModelIdx / UI_MODEL_PAGE_SIZE) : 0;
    mUi.ModelPopupSel  = (mUi.Config.ModelCount > 0) ? (mUi.Config.ActiveModelIdx % UI_MODEL_PAGE_SIZE) : 0;
    AgentUiRender ();
  } else if (Hr->Action == HIT_MODEL_MENU_REASONING) {
    mUi.ModelPopupView = MODEL_POPUP_REASONING;
    mUi.ModelPopupSel  = (UINTN)mUi.Config.ReasoningEffort;
    AgentUiRender ();
  } else if (Hr->Action == HIT_MODEL_BACK) {
    mUi.ModelPopupView = MODEL_POPUP_ROOT;
    mUi.ModelPopupSel  = (Hr->Param == 1) ? 1U : 0U;
    AgentUiRender ();
  } else if (Hr->Action == HIT_REASONING_ITEM) {
    mUi.ModelPopupOpen = FALSE;
    mUi.KbFocus.Active = FALSE;
    if ((Hr->Param >= 0) && (Hr->Param <= AGENT_REASONING_HIGH)) {
      STATIC CONST CHAR8  *Names[4] = { "off", "low", "medium", "high" };
      AsciiSPrint (OutBuffer, BufferSize, "/reasoning %a --quiet", Names[Hr->Param]);
      return TRUE;
    }

    AgentUiRender ();
  } else if (Hr->Action == HIT_MODEL_PREV) {
    if (mUi.ModelPopupPage > 0) {
      mUi.ModelPopupPage--;
      mUi.ModelPopupSel = 0;
      AgentUiRender ();
    }
  } else if (Hr->Action == HIT_MODEL_NEXT) {
    UINTN  PageCnt = (mUi.Config.ModelCount + UI_MODEL_PAGE_SIZE - 1) / UI_MODEL_PAGE_SIZE;
    if (mUi.ModelPopupPage + 1 < PageCnt) {
      mUi.ModelPopupPage++;
      mUi.ModelPopupSel = 0;
      AgentUiRender ();
    }
  } else if (Hr->Action == HIT_MODEL_ITEM) {
    mUi.ModelPopupOpen = FALSE;
    mUi.KbFocus.Active = FALSE;
    if (Hr->Param >= 0) {
      AsciiSPrint (OutBuffer, BufferSize, "/model %d", Hr->Param + 1);
      return TRUE;
    }

    AgentUiRender ();
  } else if (Hr->Action == HIT_CTX_ITEM) {
    UI_CTX_ACTION  Act = (UI_CTX_ACTION)Hr->Param;
    mUi.CtxMenuOpen    = FALSE;
    mUi.KbFocus.Active = FALSE;
    switch (Act) {
      case CTX_ACT_COPY_MSG:
        if ((mUi.CtxMenuMsgIdx >= 0) &&
            ((UINTN)mUi.CtxMenuMsgIdx < mUi.MessageCount) &&
            (mUi.Messages[mUi.CtxMenuMsgIdx].Text != NULL))
        {
          CopyUtf8Safe (mUi.Clipboard, sizeof (mUi.Clipboard), mUi.Messages[mUi.CtxMenuMsgIdx].Text);
          AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "%a", AgentStr (STRING_TOKEN (STR_STATUS_MSG_COPIED)));
        }

        AgentUiRender ();
        break;

      case CTX_ACT_COPY_INPUT:
        if (mUi.CurrentInputLen > 0) {
          CopyUtf8Safe (mUi.Clipboard, sizeof (mUi.Clipboard), mUi.CurrentInput);
          AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "%a", AgentStr (STRING_TOKEN (STR_STATUS_COPIED)));
        }

        AgentUiRender ();
        break;

      case CTX_ACT_PASTE:
        if (mUi.Clipboard[0] != '\0') {
          InputInsertBytesAtCursor (mUi.Clipboard, AsciiStrLen (mUi.Clipboard));
          AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "%a", AgentStr (STRING_TOKEN (STR_STATUS_PASTED)));
        } else {
          AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "%a", AgentStr (STRING_TOKEN (STR_STATUS_CLIP_EMPTY)));
        }

        AgentUiRender ();
        break;

      case CTX_ACT_CLEAR_INPUT:
        UiImeResetPreedit (&mUi.Ime);
        InputReset ();
        AgentUiRender ();
        break;

      case CTX_ACT_TOGGLE_IME:
        if (mUi.Ime.Enabled && (mUi.Ime.PreeditLen > 0)) {
          UiImeCommitRawPreedit (&mUi.Ime, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
        }

        UiImeToggle (&mUi.Ime);
        AgentUiRender ();
        break;

      case CTX_ACT_SCROLL_BOTTOM:
        mUi.ScrollLinesFromBottom = 0;
        AgentUiRender ();
        break;

      case CTX_ACT_NATURAL_SCROLL:
        mUi.TouchpadNaturalScroll        = !mUi.TouchpadNaturalScroll;
        mUi.Config.TouchpadNaturalScroll = mUi.TouchpadNaturalScroll;
        AgentUiRender ();
        break;

      case CTX_ACT_TOGGLE_THEME:
        mUi.DarkMode = !mUi.DarkMode;
        AgentUiRender ();
        break;

      case CTX_ACT_EXPORT:
        AsciiSPrint (OutBuffer, BufferSize, "/export");
        return TRUE;

      case CTX_ACT_CLEAR_CHAT:
        AsciiSPrint (OutBuffer, BufferSize, "/clear");
        return TRUE;

      default:
        AgentUiRender ();
        break;
    }
  } else if (Hr->Action == HIT_IME_TOGGLE) {
    if (mUi.Ime.Enabled && (mUi.Ime.PreeditLen > 0)) {
      UiImeCommitRawPreedit (&mUi.Ime, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
    }

    UiImeToggle (&mUi.Ime);
    AgentUiRender ();
  } else if (Hr->Action == HIT_IME_PREV_PAGE) {
    UiImePagePrev (&mUi.Ime);
    AgentUiRender ();
  } else if (Hr->Action == HIT_IME_NEXT_PAGE) {
    UiImePageNext (&mUi.Ime);
    AgentUiRender ();
  } else if (Hr->Action == HIT_IME_CANDIDATE) {
    if (Hr->Param >= 0) {
      UiImeCommitCandidate (
        &mUi.Ime,
        (UINTN)Hr->Param,
        mUi.CurrentInput,
        &mUi.CurrentInputLen,
        &mUi.CurrentCursorPos,
        sizeof (mUi.CurrentInput)
        );
      AgentUiRender ();
    }
  } else if (Hr->Action == HIT_QUEUED_CANCEL) {
    if (mUi.HasQueuedPrompt) {
      if (mUi.CurrentInputLen == 0) {
        InputSetText (mUi.QueuedPrompt);
      }

      mUi.HasQueuedPrompt = FALSE;
      mUi.QueuedPrompt[0] = '\0';
      AgentUiRender ();
    }
  } else if (Hr->Action == HIT_INPUT_BOX) {
    INT32  RelX = mUi.MouseX - mUi.InputTextX;
    UINTN  Pos  = (mUi.InputViewOffset <= mUi.CurrentInputLen) ? mUi.InputViewOffset : 0;
    if (RelX <= 0) {
      mUi.CurrentCursorPos = Pos;
    } else {
      while (Pos < mUi.CurrentInputLen) {
        UINTN  NextPos = Utf8NextCharPos (mUi.CurrentInput, mUi.CurrentInputLen, Pos);
        INT32  W0      = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, mUi.CurrentInput + mUi.InputViewOffset, Pos - mUi.InputViewOffset);
        INT32  W1      = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, mUi.CurrentInput + mUi.InputViewOffset, NextPos - mUi.InputViewOffset);
        if (RelX < ((W0 + W1) / 2)) {
          break;
        }

        Pos = NextPos;
      }

      mUi.CurrentCursorPos = Pos;
    }

    AgentUiRender ();
  } else if (HandleCommonUiHit (Hr)) {
    AgentUiRender ();
  } else if (Hr->Action == HIT_BTN_EXPORT) {
    AsciiSPrint (OutBuffer, BufferSize, "/export");
    mUi.KbFocus.Active = FALSE;
    return TRUE;
  } else if (Hr->Action == HIT_BTN_CLEAR) {
    AsciiSPrint (OutBuffer, BufferSize, "/clear");
    mUi.KbFocus.Active = FALSE;
    return TRUE;
  } else if (Hr->Action == HIT_BTN_NEW_SESSION) {
    AsciiSPrint (OutBuffer, BufferSize, "/new");
    mUi.KbFocus.Active = FALSE;
    return TRUE;
  } else if (Hr->Action == HIT_BTN_RESUME_MODAL) {
    AsciiSPrint (OutBuffer, BufferSize, "/resume");
    mUi.KbFocus.Active = FALSE;
    return TRUE;
  } else if (Hr->Action == HIT_RO_TOGGLE) {
    AsciiSPrint (OutBuffer, BufferSize, "/ro");
    return TRUE;
  } else if (Hr->Action == HIT_SESSION_ITEM) {
    if (Hr->Param >= 0) {
      AsciiSPrint (OutBuffer, BufferSize, "/resume %d", Hr->Param + 1);
      mUi.KbFocus.Active = FALSE;
      return TRUE;
    }
  } else if (Hr->Action == HIT_BTN_QUIT) {
    *QuitRequested = TRUE;
    return TRUE;
  } else if ((Hr->Action == HIT_TOOL_CHIP) && (Hr->Payload != NULL)) {
    UiImeResetPreedit (&mUi.Ime);
    mUi.KbFocus.Active = FALSE;
    if (IsNoArgAutoRunTool (Hr->Payload)) {
      AsciiSPrint (OutBuffer, BufferSize, "/run %a", Hr->Payload);
      return TRUE;
    } else {
      PopulateToolTemplate (Hr->Payload);
      AgentUiRender ();
    }
  } else if ((Hr->Action == HIT_WELCOME_PROMPT) && (Hr->Payload != NULL)) {
    UiImeResetPreedit (&mUi.Ime);
    mUi.KbFocus.Active = FALSE;
    AsciiSPrint (OutBuffer, BufferSize, "%a", Hr->Payload);
    PushCommandHistory (OutBuffer);
    return TRUE;
  } else if (Hr->Action == HIT_BTN_SEND) {
    mUi.KbFocus.Active = FALSE;
    if (mUi.Ime.PreeditLen > 0) {
      UiImeCommitRawPreedit (&mUi.Ime, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
    }

    if (mUi.CurrentInputLen > 0) {
      UINTN  CopyLen = mUi.CurrentInputLen;
      if (CopyLen >= BufferSize) {
        CopyLen = BufferSize - 1;
      }

      CopyMem (OutBuffer, mUi.CurrentInput, CopyLen);
      OutBuffer[CopyLen] = '\0';
      PushCommandHistory (OutBuffer);
      InputReset ();
      AgentUiRender ();
      return TRUE;
    } else {
      AgentUiRender ();
    }
  }

  return FALSE;
}

EFI_STATUS
AgentUiReadLine (
  OUT CHAR8    *OutBuffer,
  IN  UINTN    BufferSize,
  OUT BOOLEAN  *QuitRequested
  )
{
  EFI_KEY_DATA   KeyData;
  EFI_INPUT_KEY  Key;
  EFI_STATUS     Status;
  UINTN          EventIdx;
  INTN           HistBrowseIdx;
  EFI_EVENT      Events[2];
  EFI_EVENT      TickTimer = NULL;
  EFI_EVENT      KeyWaitEvent;

  if ((OutBuffer == NULL) || (BufferSize < 2) || (QuitRequested == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  AgentUiSetBusyPump (FALSE);
  *QuitRequested = FALSE;

  if (mUi.QuitAfterBusy) {
    mUi.QuitAfterBusy = FALSE;
    *QuitRequested    = TRUE;
    return EFI_SUCCESS;
  }

  if (mUi.HasQueuedPrompt && (mUi.QueuedPrompt[0] != '\0')) {
    CopyUtf8Safe (OutBuffer, BufferSize, mUi.QueuedPrompt);
    mUi.HasQueuedPrompt = FALSE;
    mUi.QueuedPrompt[0] = '\0';
    PushCommandHistory (OutBuffer);
    if (mUi.UseGop) {
      AgentUiRender ();
    }

    return EFI_SUCCESS;
  }

  // Preserve any text the user started pre-typing while the agent was busy.
  HistBrowseIdx       = (INTN)mUi.HistoryCount;
  KeyWaitEvent        = (mUi.ConInEx != NULL) ? mUi.ConInEx->WaitForKeyEx : gST->ConIn->WaitForKey;

  if (!mUi.UseGop) {
    AsciiPrint ("\r\n> ");
  } else {
    AgentUiRender ();
  }

  if (mUi.UseGop && mUi.HasMouse) {
    Status = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &TickTimer);
    if (!EFI_ERROR (Status) && (TickTimer != NULL)) {
      gBS->SetTimer (TickTimer, TimerPeriodic, 160000); // ~16ms
    }
  }

  while (TRUE) {
    if (TickTimer != NULL) {
      Events[0] = KeyWaitEvent;
      Events[1] = TickTimer;
      gBS->WaitForEvent (2, Events, &EventIdx);
    } else {
      gBS->WaitForEvent (1, &KeyWaitEvent, &EventIdx);
      EventIdx = 0;
    }

    if (mUi.UseGop && mUi.HasMouse) {
      BOOLEAN  Moved   = FALSE;
      BOOLEAN  Clicked = FALSE;
      BOOLEAN  RClick  = FALSE;
      INT32    Wheel   = 0;
      PollPointers (TRUE, &Moved, &Clicked, &RClick, &Wheel);

      if (RClick) {
        mUi.KbFocus.Active = FALSE;
        if (mUi.CtxMenuOpen) {
          mUi.CtxMenuOpen = FALSE;
          AgentUiRender ();
          continue;
        }

        if (mUi.InfoModalKind != UI_INFO_MODAL_NONE) {
          mUi.InfoModalKind = UI_INFO_MODAL_NONE;
          AgentUiRender ();
          continue;
        }

        if (mUi.BrandMenuOpen || mUi.DisplayPopupOpen || mUi.ModelPopupOpen) {
          mUi.BrandMenuOpen    = FALSE;
          mUi.BrandMenuView    = BRAND_MENU_ROOT;
          mUi.DisplayPopupOpen = FALSE;
          mUi.ModelPopupOpen   = FALSE;
          AgentUiRender ();
          continue;
        }

        mUi.CtxMenuOpen   = TRUE;
        mUi.CtxMenuX      = mUi.MouseX;
        mUi.CtxMenuY      = mUi.MouseY;
        mUi.CtxMenuSel    = 0;
        if ((mUi.MouseX >= mUi.CompX) && (mUi.MouseX < mUi.CompX + mUi.CompW) &&
            (mUi.MouseY >= mUi.CompY) && (mUi.MouseY < mUi.CompY + mUi.CompH))
        {
          mUi.CtxMenuTarget = CTX_TARGET_INPUT;
          mUi.CtxMenuMsgIdx = -1;
        } else {
          mUi.CtxMenuTarget = CTX_TARGET_CHAT;
          mUi.CtxMenuMsgIdx = FindMsgIdxAtY (mUi.MouseY);
        }

        AgentUiRender ();
        continue;
      }

      if (Wheel != 0) {
        if (mUi.Ime.Enabled && (mUi.Ime.PreeditLen > 0) &&
            (mUi.ImePopW > 0) &&
            (mUi.MouseX >= mUi.ImePopX) && (mUi.MouseX < mUi.ImePopX + mUi.ImePopW) &&
            (mUi.MouseY >= mUi.ImePopY) && (mUi.MouseY < mUi.ImePopY + mUi.ImePopH))
        {
          if (Wheel > 0) {
            UiImePagePrev (&mUi.Ime);
          } else {
            UiImePageNext (&mUi.Ime);
          }
        } else if (mUi.DisplayPopupOpen) {
          if (mUi.DisplayPopupView == DISPLAY_POPUP_MODES) {
            UI_DISP_MODE_ENTRY  Modes[48];
            UINTN               Total   = CollectValidDisplayModes (Modes, 48);
            UINTN               PageCnt = (Total + UI_DISP_MODE_PAGE_SIZE - 1U) / UI_DISP_MODE_PAGE_SIZE;
            if ((Wheel > 0) && (mUi.DisplayPopupPage > 0)) {
              mUi.DisplayPopupPage--;
            } else if ((Wheel < 0) && (mUi.DisplayPopupPage + 1U < PageCnt)) {
              mUi.DisplayPopupPage++;
            }
          }
        } else if (mUi.ModelPopupOpen) {
          UINTN  PageCnt = (mUi.Config.ModelCount + UI_MODEL_PAGE_SIZE - 1) / UI_MODEL_PAGE_SIZE;
          if ((Wheel > 0) && (mUi.ModelPopupPage > 0)) {
            mUi.ModelPopupPage--;
          } else if ((Wheel < 0) && (mUi.ModelPopupPage + 1 < PageCnt)) {
            mUi.ModelPopupPage++;
          }
        } else if (!mUi.SlashPopupDismissed && (mUi.CurrentInput[0] == '/')) {
          INTN   HoverIdx = FindHitRectAt (mUi.MouseX, mUi.MouseY);
          UINTN  SlashCnt = CollectSlashPopupItems (mUi.CurrentInput, mSlashPopupItems, UI_SLASH_MAX_ITEMS);
          if ((SlashCnt > 0) &&
              (HoverIdx >= 0) &&
              ((mUi.HitRects[HoverIdx].Action == HIT_SLASH_ITEM) ||
               (mUi.HitRects[HoverIdx].Action == HIT_SLASH_PREV) ||
               (mUi.HitRects[HoverIdx].Action == HIT_SLASH_NEXT)))
          {
            if (Wheel > 0) {
              mUi.SlashPopupSel = (mUi.SlashPopupSel > 0) ? (mUi.SlashPopupSel - 1U) : (SlashCnt - 1U);
            } else {
              mUi.SlashPopupSel = (mUi.SlashPopupSel + 1U) % SlashCnt;
            }

            mUi.SlashPopupNavigated = TRUE;
          } else {
            mUi.ScrollLinesFromBottom += Wheel;
            if (mUi.ScrollLinesFromBottom < 0) {
              mUi.ScrollLinesFromBottom = 0;
            }
          }
        } else {
          mUi.ScrollLinesFromBottom += Wheel;
          if (mUi.ScrollLinesFromBottom < 0) {
            mUi.ScrollLinesFromBottom = 0;
          }
        }

        AgentUiRender ();
      } else if (Clicked) {
        INTN  HitIdx = FindHitRectAt (mUi.MouseX, mUi.MouseY);
        mUi.KbFocus.Active = FALSE;
        if (mUi.CtxMenuOpen) {
          if ((HitIdx >= 0) && (mUi.HitRects[HitIdx].Action == HIT_CTX_ITEM)) {
            UI_HIT_RECT  Hr = mUi.HitRects[HitIdx];
            if (DispatchUiHitAction (&Hr, OutBuffer, BufferSize, QuitRequested)) {
              if (TickTimer != NULL) {
                gBS->SetTimer (TickTimer, TimerCancel, 0);
                gBS->CloseEvent (TickTimer);
              }

              return EFI_SUCCESS;
            }
          } else {
            mUi.CtxMenuOpen = FALSE;
            AgentUiRender ();
          }

          continue;
        }

        if (mUi.InfoModalKind != UI_INFO_MODAL_NONE) {
          if ((HitIdx < 0) ||
              (mUi.HitRects[HitIdx].Action == HIT_MODAL_BACKDROP) ||
              (mUi.HitRects[HitIdx].Action == HIT_MODAL_CLOSE))
          {
            mUi.InfoModalKind = UI_INFO_MODAL_NONE;
            AgentUiRender ();
          }

          continue;
        }

        if (mUi.BrandMenuOpen &&
            ((HitIdx < 0) ||
             ((mUi.HitRects[HitIdx].Action != HIT_BRAND_MENU) &&
              (mUi.HitRects[HitIdx].Action != HIT_BRAND_LANG_MENU) &&
              (mUi.HitRects[HitIdx].Action != HIT_BRAND_BACK) &&
              (mUi.HitRects[HitIdx].Action != HIT_BRAND_LANG_ITEM) &&
              (mUi.HitRects[HitIdx].Action != HIT_BRAND_HELP) &&
              (mUi.HitRects[HitIdx].Action != HIT_BRAND_ABOUT))))
        {
          mUi.BrandMenuOpen = FALSE;
          mUi.BrandMenuView = BRAND_MENU_ROOT;
          AgentUiRender ();
          continue;
        }

        if (mUi.DisplayPopupOpen &&
            ((HitIdx < 0) ||
             ((mUi.HitRects[HitIdx].Action != HIT_DISPLAY_PICKER) &&
              (mUi.HitRects[HitIdx].Action != HIT_DISPLAY_SCALE_ITEM) &&
              (mUi.HitRects[HitIdx].Action != HIT_DISPLAY_MENU_MODES) &&
              (mUi.HitRects[HitIdx].Action != HIT_DISPLAY_BACK) &&
              (mUi.HitRects[HitIdx].Action != HIT_DISPLAY_MODE_ITEM) &&
              (mUi.HitRects[HitIdx].Action != HIT_DISPLAY_MODE_PREV) &&
              (mUi.HitRects[HitIdx].Action != HIT_DISPLAY_MODE_NEXT))))
        {
          mUi.DisplayPopupOpen = FALSE;
          AgentUiRender ();
          continue;
        }

        if (mUi.ModelPopupOpen &&
            ((HitIdx < 0) ||
             ((mUi.HitRects[HitIdx].Action != HIT_MODEL_PICKER) &&
              (mUi.HitRects[HitIdx].Action != HIT_MODEL_MENU_MODELS) &&
              (mUi.HitRects[HitIdx].Action != HIT_MODEL_MENU_REASONING) &&
              (mUi.HitRects[HitIdx].Action != HIT_MODEL_BACK) &&
              (mUi.HitRects[HitIdx].Action != HIT_REASONING_ITEM) &&
              (mUi.HitRects[HitIdx].Action != HIT_MODEL_ITEM) &&
              (mUi.HitRects[HitIdx].Action != HIT_MODEL_PREV) &&
              (mUi.HitRects[HitIdx].Action != HIT_MODEL_NEXT))))
        {
          mUi.ModelPopupOpen = FALSE;
          AgentUiRender ();
          continue;
        }

        if (!mUi.SlashPopupDismissed && (mUi.CurrentInput[0] == '/') &&
            ((HitIdx < 0) ||
             ((mUi.HitRects[HitIdx].Action != HIT_SLASH_ITEM) &&
              (mUi.HitRects[HitIdx].Action != HIT_SLASH_PREV) &&
              (mUi.HitRects[HitIdx].Action != HIT_SLASH_NEXT) &&
              (mUi.HitRects[HitIdx].Action != HIT_INPUT_BOX))))
        {
          mUi.SlashPopupDismissed = TRUE;
        }

        if (HitIdx >= 0) {
          UI_HIT_RECT  Hr = mUi.HitRects[HitIdx];
          if (DispatchUiHitAction (&Hr, OutBuffer, BufferSize, QuitRequested)) {
            if (TickTimer != NULL) {
              gBS->SetTimer (TickTimer, TimerCancel, 0);
              gBS->CloseEvent (TickTimer);
            }

            return EFI_SUCCESS;
          }
        }
      } else if (Moved) {
        INTN  NewHover = FindHitRectAt (mUi.MouseX, mUi.MouseY);
        if (NewHover != mUi.HoveredIdx) {
          mUi.HoveredIdx = NewHover;
          AgentUiRender ();
        } else {
          PresentFrame ();
        }
      }
    }

    ZeroMem (&KeyData, sizeof (KeyData));
    if (mUi.ConInEx != NULL) {
      Status = mUi.ConInEx->ReadKeyStrokeEx (mUi.ConInEx, &KeyData);
      Key    = KeyData.Key;
    } else {
      Status = gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
    }

    if (EFI_ERROR (Status)) {
      continue;
    }

    if (mUi.InfoModalKind != UI_INFO_MODAL_NONE) {
      if ((Key.ScanCode == SCAN_ESC) ||
          (Key.UnicodeChar == L'\r') ||
          (Key.UnicodeChar == L'\n') ||
          (Key.UnicodeChar == L' '))
      {
        mUi.InfoModalKind = UI_INFO_MODAL_NONE;
        AgentUiRender ();
      }

      continue;
    }

    // F2, Ctrl+Space, or Shift+Space toggles English / Chinese Pinyin IME
    if ((Key.ScanCode == SCAN_F2) ||
        ((Key.UnicodeChar == L' ') &&
         ((KeyData.KeyState.KeyShiftState & EFI_SHIFT_STATE_VALID) != 0) &&
         ((KeyData.KeyState.KeyShiftState & (EFI_LEFT_CONTROL_PRESSED | EFI_RIGHT_CONTROL_PRESSED |
                                             EFI_LEFT_SHIFT_PRESSED | EFI_RIGHT_SHIFT_PRESSED)) != 0)))
    {
      if (mUi.UseGop) {
        if (mUi.Ime.Enabled && (mUi.Ime.PreeditLen > 0)) {
          UiImeCommitRawPreedit (&mUi.Ime, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
        }

        UiImeToggle (&mUi.Ime);
        AgentUiRender ();
      }

      continue;
    }

    // Ctrl+V pastes from internal clipboard
    if ((Key.UnicodeChar == 0x16) ||
        (((Key.UnicodeChar == L'v') || (Key.UnicodeChar == L'V')) &&
         ((KeyData.KeyState.KeyShiftState & EFI_SHIFT_STATE_VALID) != 0) &&
         ((KeyData.KeyState.KeyShiftState & (EFI_LEFT_CONTROL_PRESSED | EFI_RIGHT_CONTROL_PRESSED)) != 0)))
    {
      if (mUi.Clipboard[0] != '\0') {
        if (mUi.Ime.Enabled && (mUi.Ime.PreeditLen > 0)) {
          UiImeCommitRawPreedit (&mUi.Ime, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
        }

        InputInsertBytesAtCursor (mUi.Clipboard, AsciiStrLen (mUi.Clipboard));
        AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "%a", AgentStr (STRING_TOKEN (STR_STATUS_PASTED)));
        AgentUiRender ();
      }

      continue;
    }

    // Keyboard navigation inside right-click context menu
    if (mUi.CtxMenuOpen) {
      UI_CTX_ENTRY  Items[8];
      UINTN         CtxCnt = BuildContextMenuItems (Items, 8);
      if ((Key.ScanCode == SCAN_ESC) || (CtxCnt == 0)) {
        mUi.CtxMenuOpen = FALSE;
        AgentUiRender ();
      } else if (Key.ScanCode == SCAN_UP) {
        mUi.CtxMenuSel = (mUi.CtxMenuSel + CtxCnt - 1U) % CtxCnt;
        AgentUiRender ();
      } else if ((Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'\t')) {
        mUi.CtxMenuSel = (mUi.CtxMenuSel + 1U) % CtxCnt;
        AgentUiRender ();
      } else if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n') || (Key.UnicodeChar == L' ')) {
        UI_HIT_RECT  Synth;
        ZeroMem (&Synth, sizeof (Synth));
        Synth.Action = HIT_CTX_ITEM;
        Synth.Param  = (INT32)Items[mUi.CtxMenuSel % CtxCnt].Action;
        if (DispatchUiHitAction (&Synth, OutBuffer, BufferSize, QuitRequested)) {
          if (TickTimer != NULL) {
            gBS->SetTimer (TickTimer, TimerCancel, 0);
            gBS->CloseEvent (TickTimer);
          }

          return EFI_SUCCESS;
        }
      }

      continue;
    }

    // Keyboard navigation inside the sidebar "More" menu
    if (mUi.BrandMenuOpen) {
      BOOLEAN  IsShiftTab = ((KeyData.KeyState.KeyShiftState & EFI_SHIFT_STATE_VALID) != 0) &&
                            ((KeyData.KeyState.KeyShiftState & (EFI_LEFT_SHIFT_PRESSED | EFI_RIGHT_SHIFT_PRESSED)) != 0);

      if (Key.ScanCode == SCAN_ESC) {
        mUi.BrandMenuOpen = FALSE;
        mUi.BrandMenuView = BRAND_MENU_ROOT;
        AgentUiRender ();
        continue;
      }

      if (mUi.BrandMenuView == BRAND_MENU_LANG) {
        UINTN  LangCnt = AgentStrGetLanguageCount ();
        if (LangCnt == 0) {
          LangCnt = 1;
        }

        if ((Key.ScanCode == SCAN_LEFT) || (Key.UnicodeChar == L'\b') || (Key.UnicodeChar == 0x7F)) {
          mUi.BrandMenuView = BRAND_MENU_ROOT;
          mUi.BrandMenuSel  = 0;
          AgentUiRender ();
        } else if ((Key.ScanCode == SCAN_UP) || ((Key.UnicodeChar == L'\t') && IsShiftTab)) {
          mUi.BrandMenuSel = (mUi.BrandMenuSel + LangCnt - 1U) % LangCnt;
          AgentUiRender ();
        } else if ((Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'\t')) {
          mUi.BrandMenuSel = (mUi.BrandMenuSel + 1U) % LangCnt;
          AgentUiRender ();
        } else if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n') || (Key.UnicodeChar == L' ')) {
          UI_HIT_RECT  Synth;
          ZeroMem (&Synth, sizeof (Synth));
          Synth.Action = HIT_BRAND_LANG_ITEM;
          Synth.Param  = (INT32)mUi.BrandMenuSel;
          DispatchUiHitAction (&Synth, OutBuffer, BufferSize, QuitRequested);
        }

        continue;
      }

      // BRAND_MENU_ROOT: 0 = Language, 1 = Help, 2 = About
      if ((Key.ScanCode == SCAN_UP) || ((Key.UnicodeChar == L'\t') && IsShiftTab)) {
        mUi.BrandMenuSel = (mUi.BrandMenuSel + 2U) % 3U;
        AgentUiRender ();
      } else if ((Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'\t')) {
        mUi.BrandMenuSel = (mUi.BrandMenuSel + 1U) % 3U;
        AgentUiRender ();
      } else if ((Key.ScanCode == SCAN_RIGHT) && (mUi.BrandMenuSel == 0)) {
        UI_HIT_RECT  Synth;
        ZeroMem (&Synth, sizeof (Synth));
        Synth.Action = HIT_BRAND_LANG_MENU;
        DispatchUiHitAction (&Synth, OutBuffer, BufferSize, QuitRequested);
      } else if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n') || (Key.UnicodeChar == L' ')) {
        UI_HIT_RECT  Synth;
        ZeroMem (&Synth, sizeof (Synth));
        Synth.Action = (mUi.BrandMenuSel == 0)
                       ? HIT_BRAND_LANG_MENU
                       : ((mUi.BrandMenuSel == 1) ? HIT_BRAND_HELP : HIT_BRAND_ABOUT);
        DispatchUiHitAction (&Synth, OutBuffer, BufferSize, QuitRequested);
      }

      continue;
    }

    // Keyboard navigation inside Model / Reasoning popup menus
    if (mUi.ModelPopupOpen) {
      BOOLEAN  IsShiftTab = ((KeyData.KeyState.KeyShiftState & EFI_SHIFT_STATE_VALID) != 0) &&
                            ((KeyData.KeyState.KeyShiftState & (EFI_LEFT_SHIFT_PRESSED | EFI_RIGHT_SHIFT_PRESSED)) != 0);

      if (Key.ScanCode == SCAN_ESC) {
        mUi.ModelPopupOpen = FALSE;
        AgentUiRender ();
        continue;
      }

      if (mUi.ModelPopupView == MODEL_POPUP_ROOT) {
        if ((Key.ScanCode == SCAN_UP) || (Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'\t')) {
          mUi.ModelPopupSel = (mUi.ModelPopupSel == 0) ? 1U : 0U;
          AgentUiRender ();
        } else if ((Key.ScanCode == SCAN_RIGHT) ||
                   (Key.UnicodeChar == L'\r') ||
                   (Key.UnicodeChar == L'\n') ||
                   (Key.UnicodeChar == L' '))
        {
          UI_HIT_RECT  Synth;
          ZeroMem (&Synth, sizeof (Synth));
          Synth.Action = (mUi.ModelPopupSel == 0) ? HIT_MODEL_MENU_MODELS : HIT_MODEL_MENU_REASONING;
          DispatchUiHitAction (&Synth, OutBuffer, BufferSize, QuitRequested);
        }

        continue;
      }

      if (mUi.ModelPopupView == MODEL_POPUP_REASONING) {
        if ((Key.ScanCode == SCAN_LEFT) || (Key.UnicodeChar == L'\b') || (Key.UnicodeChar == 0x7F)) {
          mUi.ModelPopupView = MODEL_POPUP_ROOT;
          mUi.ModelPopupSel  = 1U;
          AgentUiRender ();
        } else if ((Key.ScanCode == SCAN_UP) || ((Key.UnicodeChar == L'\t') && IsShiftTab)) {
          mUi.ModelPopupSel = (mUi.ModelPopupSel + 3U) % 4U;
          AgentUiRender ();
        } else if ((Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'\t')) {
          mUi.ModelPopupSel = (mUi.ModelPopupSel + 1U) % 4U;
          AgentUiRender ();
        } else if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n') || (Key.UnicodeChar == L' ')) {
          UI_HIT_RECT  Synth;
          ZeroMem (&Synth, sizeof (Synth));
          Synth.Action = HIT_REASONING_ITEM;
          Synth.Param  = (INT32)mUi.ModelPopupSel;
          if (DispatchUiHitAction (&Synth, OutBuffer, BufferSize, QuitRequested)) {
            if (TickTimer != NULL) {
              gBS->SetTimer (TickTimer, TimerCancel, 0);
              gBS->CloseEvent (TickTimer);
            }

            return EFI_SUCCESS;
          }
        }

        continue;
      }

      // MODEL_POPUP_MODELS
      {
        UINTN  Total      = (mUi.Config.ModelCount > 0) ? mUi.Config.ModelCount : 1;
        UINTN  PageCnt    = (Total + UI_MODEL_PAGE_SIZE - 1) / UI_MODEL_PAGE_SIZE;
        UINTN  StartIdx   = mUi.ModelPopupPage * UI_MODEL_PAGE_SIZE;
        UINTN  RowsOnPage = ((StartIdx + UI_MODEL_PAGE_SIZE) <= Total) ? UI_MODEL_PAGE_SIZE : (Total - StartIdx);

        if ((Key.ScanCode == SCAN_LEFT) || (Key.UnicodeChar == L'\b') || (Key.UnicodeChar == 0x7F)) {
          mUi.ModelPopupView = MODEL_POPUP_ROOT;
          mUi.ModelPopupSel  = 0U;
          AgentUiRender ();
        } else if (Key.ScanCode == SCAN_PAGE_UP) {
          if (mUi.ModelPopupPage > 0) {
            mUi.ModelPopupPage--;
            mUi.ModelPopupSel = 0;
            AgentUiRender ();
          }
        } else if (Key.ScanCode == SCAN_PAGE_DOWN) {
          if (mUi.ModelPopupPage + 1 < PageCnt) {
            mUi.ModelPopupPage++;
            mUi.ModelPopupSel = 0;
            AgentUiRender ();
          }
        } else if ((Key.ScanCode == SCAN_UP) || ((Key.UnicodeChar == L'\t') && IsShiftTab)) {
          if (mUi.ModelPopupSel > 0) {
            mUi.ModelPopupSel--;
          } else if (mUi.ModelPopupPage > 0) {
            mUi.ModelPopupPage--;
            StartIdx          = mUi.ModelPopupPage * UI_MODEL_PAGE_SIZE;
            RowsOnPage        = ((StartIdx + UI_MODEL_PAGE_SIZE) <= Total) ? UI_MODEL_PAGE_SIZE : (Total - StartIdx);
            mUi.ModelPopupSel = (RowsOnPage > 0) ? (RowsOnPage - 1U) : 0;
          } else {
            mUi.ModelPopupPage = (PageCnt > 0) ? (PageCnt - 1U) : 0;
            StartIdx           = mUi.ModelPopupPage * UI_MODEL_PAGE_SIZE;
            RowsOnPage         = ((StartIdx + UI_MODEL_PAGE_SIZE) <= Total) ? UI_MODEL_PAGE_SIZE : (Total - StartIdx);
            mUi.ModelPopupSel  = (RowsOnPage > 0) ? (RowsOnPage - 1U) : 0;
          }

          AgentUiRender ();
        } else if ((Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'\t')) {
          if (mUi.ModelPopupSel + 1 < RowsOnPage) {
            mUi.ModelPopupSel++;
          } else if (mUi.ModelPopupPage + 1 < PageCnt) {
            mUi.ModelPopupPage++;
            mUi.ModelPopupSel = 0;
          } else {
            mUi.ModelPopupPage = 0;
            mUi.ModelPopupSel  = 0;
          }

          AgentUiRender ();
        } else if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n') || (Key.UnicodeChar == L' ')) {
          UI_HIT_RECT  Synth;
          ZeroMem (&Synth, sizeof (Synth));
          Synth.Action = HIT_MODEL_ITEM;
          Synth.Param  = (mUi.Config.ModelCount > 0) ? (INT32)(StartIdx + mUi.ModelPopupSel) : -1;
          if (DispatchUiHitAction (&Synth, OutBuffer, BufferSize, QuitRequested)) {
            if (TickTimer != NULL) {
              gBS->SetTimer (TickTimer, TimerCancel, 0);
              gBS->CloseEvent (TickTimer);
            }

            return EFI_SUCCESS;
          }
        }

        continue;
      }
    }

    // Tab / Shift+Tab focus cycling (keep slash completion & IME candidate cycling)
    if (mUi.UseGop && (Key.UnicodeChar == L'\t')) {
      BOOLEAN  IsShiftTab = ((KeyData.KeyState.KeyShiftState & EFI_SHIFT_STATE_VALID) != 0) &&
                            ((KeyData.KeyState.KeyShiftState & (EFI_LEFT_SHIFT_PRESSED | EFI_RIGHT_SHIFT_PRESSED)) != 0);
      if (!mUi.KbFocus.Active && mUi.Ime.Enabled && (mUi.Ime.PreeditLen > 0)) {
        UiImeMoveSelection (&mUi.Ime, IsShiftTab ? -1 : 1);
        AgentUiRender ();
        continue;
      }

      if (!mUi.KbFocus.Active &&
          !IsShiftTab &&
          !mUi.SlashPopupDismissed &&
          (mUi.CurrentInput[0] == '/') &&
          (CollectSlashPopupItems (mUi.CurrentInput, mSlashPopupItems, UI_SLASH_MAX_ITEMS) > 0))
      {
        // Fall through to slash command Tab completion below
      } else {
        UiImeResetPreedit (&mUi.Ime);
        StepKeyboardFocus (IsShiftTab ? -1 : 1);
        AgentUiRender ();
        continue;
      }
    }

    // When a UI control has keyboard focus, Enter/Space activates it and ESC returns to input
    if (mUi.UseGop && mUi.KbFocus.Active) {
      if (Key.ScanCode == SCAN_ESC) {
        mUi.KbFocus.Active = FALSE;
        AgentUiRender ();
        continue;
      }

      if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n') || (Key.UnicodeChar == L' ')) {
        INTN  FIdx = FindFocusedHitRectIdx ();
        if (FIdx >= 0) {
          UI_HIT_RECT  Hr = mUi.HitRects[FIdx];
          if (DispatchUiHitAction (&Hr, OutBuffer, BufferSize, QuitRequested)) {
            if (TickTimer != NULL) {
              gBS->SetTimer (TickTimer, TimerCancel, 0);
              gBS->CloseEvent (TickTimer);
            }

            return EFI_SUCCESS;
          }
        } else {
          mUi.KbFocus.Active = FALSE;
          AgentUiRender ();
        }

        continue;
      }

      // Any non-space printable character automatically drops focus back into the input box
      if ((Key.UnicodeChar >= 0x21) && (Key.UnicodeChar <= 0x7E)) {
        mUi.KbFocus.Active = FALSE;
      }
    }

    // Keyboard navigation inside the status-bar Display / Scale popup
    if (mUi.DisplayPopupOpen) {
      BOOLEAN  IsShiftTab = ((KeyData.KeyState.KeyShiftState & EFI_SHIFT_STATE_VALID) != 0) &&
                            ((KeyData.KeyState.KeyShiftState & (EFI_LEFT_SHIFT_PRESSED | EFI_RIGHT_SHIFT_PRESSED)) != 0);

      if (Key.ScanCode == SCAN_ESC) {
        mUi.DisplayPopupOpen = FALSE;
        AgentUiRender ();
        continue;
      }

      if (mUi.DisplayPopupView == DISPLAY_POPUP_ROOT) {
        UINT32   ScaleItems[10];
        UINTN    ScaleCnt  = CollectDisplayScaleItems (ScaleItems, 10);
        BOOLEAN  ShowModes = (mUi.Gop != NULL) && (mUi.Gop->Mode != NULL) && (mUi.Gop->Mode->MaxMode > 1U);
        UINTN    TotalRows = ScaleCnt + (ShowModes ? 1U : 0U);

        if ((TotalRows > 0) && ((Key.ScanCode == SCAN_UP) || ((Key.UnicodeChar == L'\t') && IsShiftTab))) {
          mUi.DisplayPopupSel = (mUi.DisplayPopupSel + TotalRows - 1U) % TotalRows;
          AgentUiRender ();
        } else if ((TotalRows > 0) && ((Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'\t'))) {
          mUi.DisplayPopupSel = (mUi.DisplayPopupSel + 1U) % TotalRows;
          AgentUiRender ();
        } else if ((Key.ScanCode == SCAN_RIGHT) && ShowModes && (mUi.DisplayPopupSel == ScaleCnt)) {
          mUi.DisplayPopupView = DISPLAY_POPUP_MODES;
          mUi.DisplayPopupPage = 0;
          mUi.DisplayPopupSel  = 0;
          AgentUiRender ();
        } else if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n') || (Key.UnicodeChar == L' ')) {
          UI_HIT_RECT  Synth;
          ZeroMem (&Synth, sizeof (Synth));
          if (ShowModes && (mUi.DisplayPopupSel == ScaleCnt)) {
            Synth.Action = HIT_DISPLAY_MENU_MODES;
          } else if (mUi.DisplayPopupSel < ScaleCnt) {
            Synth.Action = HIT_DISPLAY_SCALE_ITEM;
            Synth.Param  = (INT32)ScaleItems[mUi.DisplayPopupSel];
          }

          DispatchUiHitAction (&Synth, OutBuffer, BufferSize, QuitRequested);
        }

        continue;
      }

      // DISPLAY_POPUP_MODES
      {
        UI_DISP_MODE_ENTRY  Modes[48];
        UINTN               Total      = CollectValidDisplayModes (Modes, 48);
        UINTN               PageCnt    = (Total + UI_DISP_MODE_PAGE_SIZE - 1U) / UI_DISP_MODE_PAGE_SIZE;
        UINTN               StartIdx   = mUi.DisplayPopupPage * UI_DISP_MODE_PAGE_SIZE;
        UINTN               RowsOnPage = (StartIdx < Total)
                                         ? (((StartIdx + UI_DISP_MODE_PAGE_SIZE) <= Total) ? UI_DISP_MODE_PAGE_SIZE : (Total - StartIdx))
                                         : 0;

        if ((Key.ScanCode == SCAN_LEFT) || (Key.UnicodeChar == L'\b') || (Key.UnicodeChar == 0x7F)) {
          mUi.DisplayPopupView = DISPLAY_POPUP_ROOT;
          mUi.DisplayPopupSel  = 0;
          AgentUiRender ();
        } else if (Key.ScanCode == SCAN_PAGE_UP) {
          if (mUi.DisplayPopupPage > 0) {
            mUi.DisplayPopupPage--;
            mUi.DisplayPopupSel = 0;
            AgentUiRender ();
          }
        } else if (Key.ScanCode == SCAN_PAGE_DOWN) {
          if (mUi.DisplayPopupPage + 1U < PageCnt) {
            mUi.DisplayPopupPage++;
            mUi.DisplayPopupSel = 0;
            AgentUiRender ();
          }
        } else if ((RowsOnPage > 0) && ((Key.ScanCode == SCAN_UP) || ((Key.UnicodeChar == L'\t') && IsShiftTab))) {
          mUi.DisplayPopupSel = (mUi.DisplayPopupSel + RowsOnPage - 1U) % RowsOnPage;
          AgentUiRender ();
        } else if ((RowsOnPage > 0) && ((Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'\t'))) {
          mUi.DisplayPopupSel = (mUi.DisplayPopupSel + 1U) % RowsOnPage;
          AgentUiRender ();
        } else if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n') || (Key.UnicodeChar == L' ')) {
          if (StartIdx + mUi.DisplayPopupSel < Total) {
            UI_HIT_RECT  Synth;
            ZeroMem (&Synth, sizeof (Synth));
            Synth.Action = HIT_DISPLAY_MODE_ITEM;
            Synth.Param  = Modes[StartIdx + mUi.DisplayPopupSel].ModeIdx;
            DispatchUiHitAction (&Synth, OutBuffer, BufferSize, QuitRequested);
          }
        }

        continue;
      }
    }

    // Active Chinese Pinyin IME interception (above page/arrow handlers; bypass on slash commands)
    if (mUi.UseGop && !mUi.KbFocus.Active && mUi.Ime.Enabled && (mUi.CurrentInput[0] != '/')) {
      if (((Key.UnicodeChar >= L'a') && (Key.UnicodeChar <= L'z')) ||
          ((Key.UnicodeChar == L'\'') && (mUi.Ime.PreeditLen > 0)))
      {
        if (UiImePushChar (&mUi.Ime, (CHAR8)Key.UnicodeChar)) {
          AgentUiRender ();
          continue;
        }
      }

      if (mUi.Ime.PreeditLen > 0) {
        if ((Key.UnicodeChar >= L'1') && (Key.UnicodeChar <= (CHAR16)(L'0' + UI_IME_PAGE_SIZE))) {
          UINTN  Rel = (UINTN)(Key.UnicodeChar - L'1');
          UINTN  Vis = (mUi.Ime.VisibleOnPage > 0) ? mUi.Ime.VisibleOnPage : UI_IME_PAGE_SIZE;
          UINTN  Idx = mUi.Ime.PageStart + Rel;
          if ((Rel < Vis) && (Idx < mUi.Ime.CandCount)) {
            UiImeCommitCandidate (&mUi.Ime, Idx, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
            AgentUiRender ();
          }

          continue;
        }

        if (Key.UnicodeChar == L' ') {
          UINTN  Idx = mUi.Ime.PageStart + mUi.Ime.SelectedInPage;
          if (Idx < mUi.Ime.CandCount) {
            UiImeCommitCandidate (&mUi.Ime, Idx, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
            AgentUiRender ();
          }

          continue;
        }

        if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n')) {
          UiImeCommitRawPreedit (&mUi.Ime, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
          AgentUiRender ();
          continue;
        }

        if ((Key.UnicodeChar == L'\b') || (Key.UnicodeChar == 0x7F)) {
          UiImeBackspace (&mUi.Ime);
          AgentUiRender ();
          continue;
        }

        if (Key.ScanCode == SCAN_ESC) {
          UiImeResetPreedit (&mUi.Ime);
          AgentUiRender ();
          continue;
        }

        if (Key.ScanCode == SCAN_LEFT) {
          UiImeMoveSelection (&mUi.Ime, -1);
          AgentUiRender ();
          continue;
        }

        if (Key.ScanCode == SCAN_RIGHT) {
          UiImeMoveSelection (&mUi.Ime, 1);
          AgentUiRender ();
          continue;
        }

        if ((Key.UnicodeChar == L'-') || (Key.UnicodeChar == L'[') ||
            (Key.ScanCode == SCAN_UP) || (Key.ScanCode == SCAN_PAGE_UP))
        {
          UiImePagePrev (&mUi.Ime);
          AgentUiRender ();
          continue;
        }

        if ((Key.UnicodeChar == L'=') || (Key.UnicodeChar == L']') ||
            (Key.ScanCode == SCAN_DOWN) || (Key.ScanCode == SCAN_PAGE_DOWN))
        {
          UiImePageNext (&mUi.Ime);
          AgentUiRender ();
          continue;
        }

        // Auto-commit active candidate on uppercase ASCII, Chinese punctuation, or any other printable ASCII
        if ((Key.UnicodeChar >= 0x21) && (Key.UnicodeChar <= 0x7E)) {
          UINTN        Idx     = mUi.Ime.PageStart + mUi.Ime.SelectedInPage;
          CHAR8        Ch      = (CHAR8)Key.UnicodeChar;
          CONST CHAR8  *ZhPunct = NULL;

          if (Idx < mUi.Ime.CandCount) {
            UiImeCommitCandidate (&mUi.Ime, Idx, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
          } else {
            UiImeCommitRawPreedit (&mUi.Ime, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
          }

          if (!UiImeShouldUseAsciiPunct (mUi.CurrentInput, mUi.CurrentCursorPos, Ch)) {
            ZhPunct = UiImeMapChinesePunctEx (&mUi.Ime, Ch);
          }

          if (ZhPunct != NULL) {
            InputInsertBytesAtCursor (ZhPunct, AsciiStrLen (ZhPunct));
          } else {
            InputInsertBytesAtCursor (&Ch, 1);
          }

          AgentUiRender ();
          continue;
        }
      } else if ((Key.UnicodeChar >= 0x20) && (Key.UnicodeChar <= 0x7E) && (Key.UnicodeChar != L'/')) {
        CHAR8        Ch = (CHAR8)Key.UnicodeChar;
        CONST CHAR8  *ZhPunct = NULL;
        if (!UiImeShouldUseAsciiPunct (mUi.CurrentInput, mUi.CurrentCursorPos, Ch)) {
          ZhPunct = UiImeMapChinesePunctEx (&mUi.Ime, Ch);
        }

        if (ZhPunct != NULL) {
          UINTN  PLen = AsciiStrLen (ZhPunct);
          if (InputInsertBytesAtCursor (ZhPunct, PLen)) {
            AgentUiRender ();
          }

          continue;
        }
      }
    }

    if (Key.ScanCode == SCAN_PAGE_UP) {
      mUi.ScrollLinesFromBottom += 6;
      AgentUiRender ();
      continue;
    }

    if (Key.ScanCode == SCAN_PAGE_DOWN) {
      mUi.ScrollLinesFromBottom -= 6;
      if (mUi.ScrollLinesFromBottom < 0) {
        mUi.ScrollLinesFromBottom = 0;
      }

      AgentUiRender ();
      continue;
    }

    if (Key.ScanCode == SCAN_UP) {
      if (!mUi.ModelPopupOpen && !mUi.SlashPopupDismissed && (mUi.CurrentInput[0] == '/')) {
        UINTN  SlashCnt = CollectSlashPopupItems (mUi.CurrentInput, mSlashPopupItems, UI_SLASH_MAX_ITEMS);
        if (SlashCnt > 0) {
          mUi.SlashPopupSel       = (mUi.SlashPopupSel > 0) ? (mUi.SlashPopupSel - 1U) : (SlashCnt - 1U);
          mUi.SlashPopupNavigated = TRUE;
          AgentUiRender ();
          continue;
        }
      }

      if ((mUi.HistoryCount > 0) && (HistBrowseIdx > 0)) {
        HistBrowseIdx--;
        UiImeResetPreedit (&mUi.Ime);
        InputSetText (mUi.History[HistBrowseIdx]);
        AgentUiRender ();
      }

      continue;
    }

    if (Key.ScanCode == SCAN_DOWN) {
      if (!mUi.ModelPopupOpen && !mUi.SlashPopupDismissed && (mUi.CurrentInput[0] == '/')) {
        UINTN  SlashCnt = CollectSlashPopupItems (mUi.CurrentInput, mSlashPopupItems, UI_SLASH_MAX_ITEMS);
        if (SlashCnt > 0) {
          mUi.SlashPopupSel       = (mUi.SlashPopupSel + 1U) % SlashCnt;
          mUi.SlashPopupNavigated = TRUE;
          AgentUiRender ();
          continue;
        }
      }

      UiImeResetPreedit (&mUi.Ime);
      if (HistBrowseIdx + 1 < (INTN)mUi.HistoryCount) {
        HistBrowseIdx++;
        InputSetText (mUi.History[HistBrowseIdx]);
      } else {
        HistBrowseIdx = (INTN)mUi.HistoryCount;
        InputReset ();
      }

      AgentUiRender ();
      continue;
    }

    if (Key.ScanCode == SCAN_LEFT) {
      if (mUi.CurrentCursorPos > 0) {
        mUi.CurrentCursorPos = Utf8PrevCharPos (mUi.CurrentInput, mUi.CurrentCursorPos);
        AgentUiRender ();
      }

      continue;
    }

    if (Key.ScanCode == SCAN_RIGHT) {
      if (mUi.CurrentCursorPos < mUi.CurrentInputLen) {
        mUi.CurrentCursorPos = Utf8NextCharPos (mUi.CurrentInput, mUi.CurrentInputLen, mUi.CurrentCursorPos);
        AgentUiRender ();
      }

      continue;
    }

    if (Key.ScanCode == SCAN_HOME) {
      if (mUi.CurrentCursorPos != 0) {
        mUi.CurrentCursorPos = 0;
        AgentUiRender ();
      }

      continue;
    }

    if (Key.ScanCode == SCAN_END) {
      if (mUi.CurrentCursorPos != mUi.CurrentInputLen) {
        mUi.CurrentCursorPos = mUi.CurrentInputLen;
        AgentUiRender ();
      }

      continue;
    }

    if (Key.ScanCode == SCAN_DELETE) {
      if (InputDeleteAtCursor ()) {
        AgentUiRender ();
      }

      continue;
    }

    if (Key.ScanCode == SCAN_ESC) {
      if (mUi.DisplayPopupOpen) {
        mUi.DisplayPopupOpen = FALSE;
        AgentUiRender ();
        continue;
      }

      if (mUi.BrandMenuOpen) {
        mUi.BrandMenuOpen = FALSE;
        AgentUiRender ();
        continue;
      }

      if (mUi.ModelPopupOpen) {
        mUi.ModelPopupOpen = FALSE;
        AgentUiRender ();
        continue;
      }

      if (!mUi.SlashPopupDismissed && (mUi.CurrentInput[0] == '/') &&
          (CollectSlashPopupItems (mUi.CurrentInput, mSlashPopupItems, UI_SLASH_MAX_ITEMS) > 0))
      {
        mUi.SlashPopupDismissed = TRUE;
        mUi.SlashPopupNavigated = FALSE;
        AgentUiRender ();
        continue;
      }

      UiImeResetPreedit (&mUi.Ime);
      InputReset ();
      AgentUiRender ();
      continue;
    }

    if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n')) {
      if (!mUi.ModelPopupOpen && !mUi.SlashPopupDismissed && (mUi.CurrentInput[0] == '/') &&
          (mUi.SlashPopupNavigated || (mUi.CurrentInputLen == 1U)))
      {
        UINTN  SlashCnt = CollectSlashPopupItems (mUi.CurrentInput, mSlashPopupItems, UI_SLASH_MAX_ITEMS);
        if ((SlashCnt > 0) && (mUi.SlashPopupSel < SlashCnt)) {
          CONST CHAR8  *SelText = mSlashPopupItems[mUi.SlashPopupSel].InsertText;
          UINTN        SelLen   = AsciiStrLen (SelText);
          if ((SelLen > 0) && (SelText[SelLen - 1U] == ' ')) {
            InputSetText (SelText);
            AgentUiRender ();
            continue;
          }

          AsciiSPrint (OutBuffer, BufferSize, "%a", SelText);
          PushCommandHistory (OutBuffer);
          InputReset ();
          AgentUiRender ();
          if (TickTimer != NULL) {
            gBS->SetTimer (TickTimer, TimerCancel, 0);
            gBS->CloseEvent (TickTimer);
          }

          return EFI_SUCCESS;
        }
      }

      UINTN  CopyLen = mUi.CurrentInputLen;
      if (CopyLen >= BufferSize) {
        CopyLen = BufferSize - 1;
      }

      CopyMem (OutBuffer, mUi.CurrentInput, CopyLen);
      OutBuffer[CopyLen] = '\0';
      PushCommandHistory (OutBuffer);
      InputReset ();
      if (!mUi.UseGop) {
        AsciiPrint ("\r\n");
      } else {
        AgentUiRender ();
      }

      if (TickTimer != NULL) {
        gBS->SetTimer (TickTimer, TimerCancel, 0);
        gBS->CloseEvent (TickTimer);
      }

      return EFI_SUCCESS;
    }

    if ((Key.UnicodeChar == L'\b') || (Key.UnicodeChar == 0x7F)) {
      if (InputBackspaceAtCursor ()) {
        if (!mUi.UseGop) {
          AsciiPrint ("\b \b");
        } else {
          AgentUiRender ();
        }
      }

      continue;
    }

    if (Key.UnicodeChar == L'\t') {
      BOOLEAN  SameAsLast = (mUi.TabLastCompleted[0] != '\0') &&
                            (AsciiStrCmp (mUi.CurrentInput, mUi.TabLastCompleted) == 0);
      UINTN    SlashCnt;
      UINTN    Want;

      if (!SameAsLast) {
        AsciiSPrint (mUi.TabOrigPrefix, sizeof (mUi.TabOrigPrefix), "%a", mUi.CurrentInput);
        mUi.TabCycleIdx = 0;
      } else {
        mUi.TabCycleIdx++;
      }

      SlashCnt = CollectSlashPopupItems (mUi.TabOrigPrefix, mSlashPopupItems, UI_SLASH_MAX_ITEMS);
      if (SlashCnt > 0) {
        Want = mUi.TabCycleIdx % SlashCnt;
        InputSetText (mSlashPopupItems[Want].InsertText);
        mUi.SlashPopupSel = Want;
        AsciiSPrint (mUi.TabLastCompleted, sizeof (mUi.TabLastCompleted), "%a", mSlashPopupItems[Want].InsertText);
        AgentUiRender ();
      }

      continue;
    }

    if ((Key.UnicodeChar >= 0x20) && (Key.UnicodeChar <= 0x7E)) {
      CHAR8  Ch = (CHAR8)Key.UnicodeChar;
      if (InputInsertBytesAtCursor (&Ch, 1)) {
        if (!mUi.UseGop) {
          AsciiPrint ("%c", Ch);
        } else {
          AgentUiRender ();
        }
      }
    }
  }
}

BOOLEAN
AgentUiConfirmAction (
  IN CONST CHAR8  *ToolName,
  IN CONST CHAR8  *SafetyLabel,
  IN CONST CHAR8  *DetailText
  )
{
  EFI_INPUT_KEY   Key;
  EFI_STATUS      Status;
  UINTN           EventIdx;
  CONST UI_THEME  *Theme;
  UI_CANVAS       Canvas;
  INT32           DlgW;
  INT32           DlgH;
  INT32           DlgX;
  INT32           DlgY;
  INT32           BtnOkX;
  INT32           BtnNoX;
  INT32           BtnY;
  INT32           BtnW = 156;
  INT32           BtnH = 34;
  EFI_EVENT       Events[2];
  EFI_EVENT       TickTimer = NULL;

  AgentUiSetBusyPump (FALSE);
  if (!mUi.UseGop || (mUi.BaseFb == NULL) || (mUi.Fb == NULL)) {
    AsciiPrint (
      "\r\n[CONFIRM %a] Tool: %a\r\nArgs: %a\r\nApprove? [Y/N]: ",
      (SafetyLabel != NULL) ? SafetyLabel : "",
      (ToolName != NULL) ? ToolName : "",
      (DetailText != NULL) ? DetailText : ""
      );
    while (TRUE) {
      gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &EventIdx);
      if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
        if ((Key.UnicodeChar == L'y') || (Key.UnicodeChar == L'Y')) {
          AsciiPrint ("Y\r\n");
          return TRUE;
        }

        if ((Key.UnicodeChar == L'n') || (Key.UnicodeChar == L'N') || (Key.ScanCode == SCAN_ESC)) {
          AsciiPrint ("N\r\n");
          return FALSE;
        }
      }
    }
  }

  AgentUiRender ();
  Theme         = CurrentTheme ();
  Canvas.Pixels = mUi.BaseFb;
  Canvas.Width  = mUi.Width;
  Canvas.Height = mUi.Height;

  {
    UINTN  TotalPx = (UINTN)mUi.Width * mUi.Height;
    UINTN  Idx;
    CHAR8  Line[128];

    for (Idx = 0; Idx < TotalPx; Idx++) {
      mUi.BaseFb[Idx].Red   = (UINT8)(((UINT32)mUi.BaseFb[Idx].Red * 5U) / 8U);
      mUi.BaseFb[Idx].Green = (UINT8)(((UINT32)mUi.BaseFb[Idx].Green * 5U) / 8U);
      mUi.BaseFb[Idx].Blue  = (UINT8)(((UINT32)mUi.BaseFb[Idx].Blue * 5U) / 8U);
    }

    DlgW = (mUi.Width >= 640) ? 560 : ((INT32)mUi.Width - 40);
    DlgH = 220;
    DlgX = ((INT32)mUi.Width - DlgW) / 2;
    DlgY = ((INT32)mUi.Height - DlgH) / 2;

    UiFillRoundedRectAA (&Canvas, DlgX, DlgY, DlgW, DlgH, 12, Theme->BgMain);
    UiDrawRoundedBorderAA (&Canvas, DlgX, DlgY, DlgW, DlgH, 12, Theme->BorderStrong);

    UiFillRect (&Canvas, DlgX + 1, DlgY + 42, DlgW - 2, 1, Theme->Border);
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 18, DlgY + 13, AgentStr (STRING_TOKEN (STR_CONFIRM_TITLE)), DlgW - 36, Theme->TextPrimary);

    AsciiSPrint (Line, sizeof (Line), AgentStr (STRING_TOKEN (STR_CONFIRM_TOOL_FMT)), (ToolName != NULL) ? ToolName : "");
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 18, DlgY + 54, Line, DlgW - 36, Theme->TextPrimary);

    AsciiSPrint (Line, sizeof (Line), AgentStr (STRING_TOKEN (STR_CONFIRM_LEVEL_FMT)), (SafetyLabel != NULL) ? SafetyLabel : "");
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 18, DlgY + 78, Line, DlgW - 36, Theme->AccentRed);

    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 18, DlgY + 104, AgentStr (STRING_TOKEN (STR_CONFIRM_ARGS)), DlgW - 36, Theme->TextMuted);
    UiFillRoundedRectAA (&Canvas, DlgX + 18, DlgY + 126, DlgW - 36, 32, 6, Theme->BgCode);
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_MONO, DlgX + 26, DlgY + 134, (DetailText != NULL) ? DetailText : "{}", DlgW - 52, Theme->TextPrimary);

    BtnY   = DlgY + DlgH - 48;
    BtnOkX = DlgX + 18;
    BtnNoX = BtnOkX + BtnW + 14;

    {
      CONST CHAR8  *OkLbl = AgentStr (STRING_TOKEN (STR_CONFIRM_APPROVE));
      CONST CHAR8  *NoLbl = AgentStr (STRING_TOKEN (STR_CONFIRM_DENY));
      INT32        OkW    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_BOLD, OkLbl, AsciiStrLen (OkLbl));
      INT32        NoW    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, NoLbl, AsciiStrLen (NoLbl));
      UiFillRoundedRectAA (&Canvas, BtnOkX, BtnY, BtnW, BtnH, 8, Theme->Primary);
      UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_BOLD, BtnOkX + (BtnW - OkW) / 2, BtnY + 9, OkLbl, BtnW - 12, Theme->PrimaryText);

      UiFillRoundedRectAA (&Canvas, BtnNoX, BtnY, BtnW, BtnH, 8, Theme->BgPill);
      UiDrawRoundedBorderAA (&Canvas, BtnNoX, BtnY, BtnW, BtnH, 8, Theme->BorderStrong);
      UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, BtnNoX + (BtnW - NoW) / 2, BtnY + 9, NoLbl, BtnW - 12, Theme->TextPrimary);
    }

    PresentFrame ();
  }

  if (mUi.HasMouse) {
    Status = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &TickTimer);
    if (!EFI_ERROR (Status) && (TickTimer != NULL)) {
      gBS->SetTimer (TickTimer, TimerPeriodic, 160000);
    }
  }

  while (TRUE) {
    if (TickTimer != NULL) {
      Events[0] = gST->ConIn->WaitForKey;
      Events[1] = TickTimer;
      gBS->WaitForEvent (2, Events, &EventIdx);
    } else {
      gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &EventIdx);
    }

    if (mUi.HasMouse) {
      BOOLEAN  Moved = FALSE;
      BOOLEAN  Clicked = FALSE;
      BOOLEAN  RClick = FALSE;
      INT32    Wheel = 0;
      PollPointers (TRUE, &Moved, &Clicked, &RClick, &Wheel);
      if (Clicked) {
        if ((mUi.MouseX >= BtnOkX) && (mUi.MouseX < BtnOkX + BtnW) &&
            (mUi.MouseY >= BtnY) && (mUi.MouseY < BtnY + BtnH))
        {
          if (TickTimer != NULL) {
            gBS->SetTimer (TickTimer, TimerCancel, 0);
            gBS->CloseEvent (TickTimer);
          }

          AgentUiRender ();
          return TRUE;
        }

        if ((mUi.MouseX >= BtnNoX) && (mUi.MouseX < BtnNoX + BtnW) &&
            (mUi.MouseY >= BtnY) && (mUi.MouseY < BtnY + BtnH))
        {
          if (TickTimer != NULL) {
            gBS->SetTimer (TickTimer, TimerCancel, 0);
            gBS->CloseEvent (TickTimer);
          }

          AgentUiRender ();
          return FALSE;
        }
      } else if (Moved) {
        PresentFrame ();
      }
    }

    if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      if ((Key.UnicodeChar == L'y') || (Key.UnicodeChar == L'Y')) {
        if (TickTimer != NULL) {
          gBS->SetTimer (TickTimer, TimerCancel, 0);
          gBS->CloseEvent (TickTimer);
        }

        AgentUiRender ();
        return TRUE;
      }

      if ((Key.UnicodeChar == L'n') || (Key.UnicodeChar == L'N') || (Key.ScanCode == SCAN_ESC)) {
        if (TickTimer != NULL) {
          gBS->SetTimer (TickTimer, TimerCancel, 0);
          gBS->CloseEvent (TickTimer);
        }

        AgentUiRender ();
        return FALSE;
      }
    }
  }
}

STATIC
VOID
DrawSessionPickerDialog (
  IN CONST UI_THEME                 *Theme,
  IN CONST AGENT_SESSION_SLOT_INFO  *Slots,
  IN UINTN                          SlotCount,
  IN UINTN                          ActiveSlot,
  IN UINTN                          DefaultIdx,
  IN UINTN                          SelectedIdx,
  IN UINTN                          ScrollTop,
  IN UINTN                          MaxVisible,
  IN INT32                          DlgX,
  IN INT32                          DlgY,
  IN INT32                          DlgW,
  IN INT32                          DlgH,
  IN INT32                          RowH,
  IN INT32                          RowGap,
  IN INT32                          BtnOkX,
  IN INT32                          BtnOkW,
  IN INT32                          BtnDelX,
  IN INT32                          BtnDelW,
  IN INT32                          BtnClearAllX,
  IN INT32                          BtnClearAllW,
  IN INT32                          BtnCancelX,
  IN INT32                          BtnCancelW,
  IN INT32                          BtnY,
  IN INT32                          BtnH
  )
{
  UI_CANVAS  Canvas;
  UINTN      Idx;
  UINTN      EndIdx;
  INT32      CardX;
  INT32      CardW;
  INT32      ListTop;
  CHAR8      Line[192];

  Canvas.Pixels = mUi.BaseFb;
  Canvas.Width  = mUi.Width;
  Canvas.Height = mUi.Height;

  UiFillRoundedRectAA (&Canvas, DlgX, DlgY, DlgW, DlgH, 12, Theme->BgMain);
  UiDrawRoundedBorderAA (&Canvas, DlgX, DlgY, DlgW, DlgH, 12, Theme->BorderStrong);

  UiFillRect (&Canvas, DlgX + 1, DlgY + 44, DlgW - 2, 1, Theme->Border);
  UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 18, DlgY + 14, AgentStr (STRING_TOKEN (STR_RESUME_TITLE)), DlgW - 180, Theme->TextPrimary);

  EndIdx = ScrollTop + MaxVisible;
  if (EndIdx > SlotCount) {
    EndIdx = SlotCount;
  }

  if (SlotCount > MaxVisible) {
    CHAR8  PageBuf[48];
    INT32  PageW;
    AsciiSPrint (PageBuf, sizeof (PageBuf), "%u-%u / %u", (UINT32)(ScrollTop + 1U), (UINT32)EndIdx, (UINT32)SlotCount);
    PageW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, PageBuf, AsciiStrLen (PageBuf));
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + DlgW - 18 - PageW, DlgY + 15, PageBuf, PageW + 4, Theme->TextMuted);
  }

  CardX   = DlgX + 18;
  CardW   = DlgW - 36;
  ListTop = DlgY + 54;

  for (Idx = ScrollTop; Idx < EndIdx; Idx++) {
    INT32                          CardY      = ListTop + (INT32)(Idx - ScrollTop) * (RowH + RowGap);
    BOOLEAN                        IsSelected = (Idx == SelectedIdx);
    CONST AGENT_SESSION_SLOT_INFO  *Info      = &Slots[Idx];
    CHAR8                          Tag[40];

    UiFillRoundedRectAA (
      &Canvas,
      CardX,
      CardY,
      CardW,
      RowH,
      8,
      IsSelected ? Theme->BgCardUser : Theme->BgSidebar
      );
    UiDrawRoundedBorderAA (
      &Canvas,
      CardX,
      CardY,
      CardW,
      RowH,
      8,
      IsSelected ? Theme->Primary : Theme->Border
      );

    Tag[0] = '\0';
    if ((Idx == DefaultIdx) && (Info->Slot == ActiveSlot)) {
      AsciiSPrint (Tag, sizeof (Tag), "%a", AgentStr (STRING_TOKEN (STR_RESUME_TAG_BOTH)));
    } else if (Idx == DefaultIdx) {
      AsciiSPrint (Tag, sizeof (Tag), "%a", AgentStr (STRING_TOKEN (STR_RESUME_TAG_LATEST)));
    } else if (Info->Slot == ActiveSlot) {
      AsciiSPrint (Tag, sizeof (Tag), "%a", AgentStr (STRING_TOKEN (STR_RESUME_TAG_ACTIVE)));
    }

    if (IsSelected) {
      DrawChevron (&Canvas, CardX + 12, CardY + 18, CHEVRON_RIGHT, Theme->Primary);
    }

    AsciiSPrint (
      Line,
      sizeof (Line),
      "[#%u]%a %a",
      (UINT32)(Info->Slot + 1U),
      Tag,
      (Info->Title[0] != '\0') ? Info->Title : "(session)"
      );
    UiDrawText (
      &Canvas,
      &mUi.FontPack,
      UI_FONT_BOLD,
      CardX + 22,
      CardY + 10,
      Line,
      CardW - 34,
      Theme->TextPrimary
      );

    AsciiSPrint (
      Line,
      sizeof (Line),
      "%04u-%02u-%02u %02u:%02u | %a | %u msgs | %u B",
      (UINT32)Info->Timestamp.Year,
      (UINT32)Info->Timestamp.Month,
      (UINT32)Info->Timestamp.Day,
      (UINT32)Info->Timestamp.Hour,
      (UINT32)Info->Timestamp.Minute,
      (Info->Model[0] != '\0') ? Info->Model : "?",
      (UINT32)Info->MsgCount,
      Info->ByteSize
      );
    UiDrawText (
      &Canvas,
      &mUi.FontPack,
      UI_FONT_REGULAR,
      CardX + 12,
      CardY + 34,
      Line,
      CardW - 24,
      Theme->TextSecondary
      );
  }

  UiDrawText (
    &Canvas,
    &mUi.FontPack,
    UI_FONT_REGULAR,
    DlgX + 18,
    DlgY + DlgH - 72,
    AgentStr (STRING_TOKEN (STR_RESUME_HINT)),
    DlgW - 36,
    Theme->TextMuted
    );

  {
    CONST CHAR8  *OkLbl       = AgentStr (STRING_TOKEN (STR_RESUME_BTN_OK));
    CONST CHAR8  *DelLbl      = AgentStr (STRING_TOKEN (STR_RESUME_BTN_DEL));
    CONST CHAR8  *ClearAllLbl = AgentStr (STRING_TOKEN (STR_RESUME_BTN_CLEAR_ALL));
    CONST CHAR8  *CancelLbl   = AgentStr (STRING_TOKEN (STR_RESUME_BTN_CANCEL));
    INT32        OkW          = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_BOLD, OkLbl, AsciiStrLen (OkLbl));
    INT32        DelW         = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, DelLbl, AsciiStrLen (DelLbl));
    INT32        ClrW         = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, ClearAllLbl, AsciiStrLen (ClearAllLbl));
    INT32        CanW         = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, CancelLbl, AsciiStrLen (CancelLbl));

    UiFillRoundedRectAA (&Canvas, BtnOkX, BtnY, BtnOkW, BtnH, 8, Theme->Primary);
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_BOLD, BtnOkX + (BtnOkW - OkW) / 2, BtnY + 9, OkLbl, BtnOkW - 8, Theme->PrimaryText);

    UiFillRoundedRectAA (&Canvas, BtnDelX, BtnY, BtnDelW, BtnH, 8, Theme->BgPill);
    UiDrawRoundedBorderAA (&Canvas, BtnDelX, BtnY, BtnDelW, BtnH, 8, Theme->BorderStrong);
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, BtnDelX + (BtnDelW - DelW) / 2, BtnY + 9, DelLbl, BtnDelW - 8, Theme->AccentRed);

    UiFillRoundedRectAA (&Canvas, BtnClearAllX, BtnY, BtnClearAllW, BtnH, 8, Theme->BgPill);
    UiDrawRoundedBorderAA (&Canvas, BtnClearAllX, BtnY, BtnClearAllW, BtnH, 8, Theme->BorderStrong);
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, BtnClearAllX + (BtnClearAllW - ClrW) / 2, BtnY + 9, ClearAllLbl, BtnClearAllW - 8, Theme->AccentRed);

    UiFillRoundedRectAA (&Canvas, BtnCancelX, BtnY, BtnCancelW, BtnH, 8, Theme->BgPill);
    UiDrawRoundedBorderAA (&Canvas, BtnCancelX, BtnY, BtnCancelW, BtnH, 8, Theme->BorderStrong);
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, BtnCancelX + (BtnCancelW - CanW) / 2, BtnY + 9, CancelLbl, BtnCancelW - 8, Theme->TextPrimary);
  }

  PresentFrame ();
}

AGENT_UI_SESSION_ACTION
AgentUiSelectSession (
  IN  CONST AGENT_SESSION_SLOT_INFO  *Slots,
  IN  UINTN                          SlotCount,
  IN  UINTN                          ActiveSlot,
  IN  UINTN                          DefaultSelectedIdx,
  OUT UINTN                          *OutSelectedSlot
  )
{
  EFI_INPUT_KEY   Key;
  EFI_STATUS      Status;
  UINTN           EventIdx;
  CONST UI_THEME  *Theme;
  UINTN           SelectedIdx;
  UINTN           ScrollTop = 0;
  UINTN           MaxVisible;
  UINTN           Idx;
  INT32           DlgW;
  INT32           DlgH;
  INT32           DlgX;
  INT32           DlgY;
  INT32           RowH   = 60;
  INT32           RowGap = 8;
  INT32           ListTop;
  INT32           CardX;
  INT32           CardW;
  INT32           BtnY;
  INT32           BtnH = 34;
  INT32           BtnGap;
  INT32           BtnOkX;
  INT32           BtnOkW;
  INT32           BtnDelX;
  INT32           BtnDelW;
  INT32           BtnClearAllX;
  INT32           BtnClearAllW;
  INT32           BtnCancelX;
  INT32           BtnCancelW;
  EFI_EVENT       Events[2];
  EFI_EVENT       TickTimer = NULL;

  if ((Slots == NULL) || (SlotCount == 0) || (OutSelectedSlot == NULL)) {
    return UI_SESSION_CANCEL;
  }

  SelectedIdx      = (DefaultSelectedIdx < SlotCount) ? DefaultSelectedIdx : 0;
  *OutSelectedSlot = Slots[SelectedIdx].Slot;

  AgentUiSetBusyPump (FALSE);
  if (!mUi.UseGop || (mUi.BaseFb == NULL) || (mUi.Fb == NULL)) {
    AsciiPrint ("\r\n=== RESUME SESSION ===\r\n");
    for (Idx = 0; Idx < SlotCount; Idx++) {
      AsciiPrint (
        "  [%u] %04u-%02u-%02u %02u:%02u | %u msgs | %a | %a\r\n",
        (UINT32)(Slots[Idx].Slot + 1U),
        (UINT32)Slots[Idx].Timestamp.Year,
        (UINT32)Slots[Idx].Timestamp.Month,
        (UINT32)Slots[Idx].Timestamp.Day,
        (UINT32)Slots[Idx].Timestamp.Hour,
        (UINT32)Slots[Idx].Timestamp.Minute,
        (UINT32)Slots[Idx].MsgCount,
        (Slots[Idx].Model[0] != '\0') ? Slots[Idx].Model : "?",
        (Slots[Idx].Title[0] != '\0') ? Slots[Idx].Title : "(session)"
        );
    }

    AsciiPrint ("Select Enter (default #%u), D (delete), C (clear all), or ESC/Q (cancel): ", (UINT32)(Slots[SelectedIdx].Slot + 1U));
    while (TRUE) {
      gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &EventIdx);
      if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
        if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n')) {
          *OutSelectedSlot = Slots[SelectedIdx].Slot;
          return UI_SESSION_RESTORE;
        }

        if ((Key.UnicodeChar >= L'1') && (Key.UnicodeChar <= L'9')) {
          UINTN  WantSlot = (UINTN)(Key.UnicodeChar - L'1');
          for (Idx = 0; Idx < SlotCount; Idx++) {
            if (Slots[Idx].Slot == WantSlot) {
              *OutSelectedSlot = WantSlot;
              return UI_SESSION_RESTORE;
            }
          }
        }

        if ((Key.UnicodeChar == L'd') || (Key.UnicodeChar == L'D') || (Key.ScanCode == SCAN_DELETE)) {
          *OutSelectedSlot = Slots[SelectedIdx].Slot;
          return UI_SESSION_DELETE;
        }

        if ((Key.UnicodeChar == L'c') || (Key.UnicodeChar == L'C')) {
          return UI_SESSION_DELETE_ALL;
        }

        if ((Key.UnicodeChar == L'q') || (Key.UnicodeChar == L'Q') || (Key.ScanCode == SCAN_ESC)) {
          return UI_SESSION_CANCEL;
        }
      }
    }
  }

  AgentUiRender ();
  Theme = CurrentTheme ();

  {
    UINTN  TotalPx = (UINTN)mUi.Width * mUi.Height;
    for (Idx = 0; Idx < TotalPx; Idx++) {
      mUi.BaseFb[Idx].Red   = (UINT8)(((UINT32)mUi.BaseFb[Idx].Red * 5U) / 8U);
      mUi.BaseFb[Idx].Green = (UINT8)(((UINT32)mUi.BaseFb[Idx].Green * 5U) / 8U);
      mUi.BaseFb[Idx].Blue  = (UINT8)(((UINT32)mUi.BaseFb[Idx].Blue * 5U) / 8U);
    }
  }

  {
    INT32  CalcVis = ((INT32)mUi.Height - 190) / (RowH + RowGap);
    if (CalcVis < 3) {
      CalcVis = 3;
    } else if (CalcVis > 7) {
      CalcVis = 7;
    }

    MaxVisible = (UINTN)CalcVis;
  }

  if (SelectedIdx >= MaxVisible) {
    ScrollTop = SelectedIdx - MaxVisible + 1U;
  }

  {
    UINTN  VisRows = (SlotCount < MaxVisible) ? SlotCount : MaxVisible;
    DlgW = (mUi.Width >= 720) ? 660 : ((INT32)mUi.Width - 40);
    DlgH = 54 + (INT32)VisRows * (RowH + RowGap) + 82;
    if (DlgH > (INT32)mUi.Height - 24) {
      DlgH = (INT32)mUi.Height - 24;
    }
  }

  DlgX    = ((INT32)mUi.Width - DlgW) / 2;
  DlgY    = ((INT32)mUi.Height - DlgH) / 2;
  ListTop = DlgY + 54;
  CardX   = DlgX + 18;
  CardW   = DlgW - 36;
  BtnY    = DlgY + DlgH - 46;

  if (DlgW >= 580) {
    BtnOkW       = 152;
    BtnDelW      = 112;
    BtnClearAllW = 124;
    BtnCancelW   = 112;
    BtnGap       = 10;
  } else {
    BtnOkW       = 120;
    BtnDelW      = 90;
    BtnClearAllW = 96;
    BtnCancelW   = 90;
    BtnGap       = 8;
  }

  BtnOkX       = DlgX + 18;
  BtnDelX      = BtnOkX + BtnOkW + BtnGap;
  BtnClearAllX = BtnDelX + BtnDelW + BtnGap;
  BtnCancelX   = DlgX + DlgW - 18 - BtnCancelW;

  DrawSessionPickerDialog (
    Theme,
    Slots,
    SlotCount,
    ActiveSlot,
    DefaultSelectedIdx,
    SelectedIdx,
    ScrollTop,
    MaxVisible,
    DlgX,
    DlgY,
    DlgW,
    DlgH,
    RowH,
    RowGap,
    BtnOkX,
    BtnOkW,
    BtnDelX,
    BtnDelW,
    BtnClearAllX,
    BtnClearAllW,
    BtnCancelX,
    BtnCancelW,
    BtnY,
    BtnH
    );

  if (mUi.HasMouse) {
    Status = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &TickTimer);
    if (!EFI_ERROR (Status) && (TickTimer != NULL)) {
      gBS->SetTimer (TickTimer, TimerPeriodic, 160000);
    }
  }

  while (TRUE) {
    if (TickTimer != NULL) {
      Events[0] = gST->ConIn->WaitForKey;
      Events[1] = TickTimer;
      gBS->WaitForEvent (2, Events, &EventIdx);
    } else {
      gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &EventIdx);
    }

    if (mUi.HasMouse) {
      BOOLEAN  Moved   = FALSE;
      BOOLEAN  Clicked = FALSE;
      BOOLEAN  RClick  = FALSE;
      INT32    Wheel   = 0;
      PollPointers (TRUE, &Moved, &Clicked, &RClick, &Wheel);

      if (Wheel != 0) {
        if (SlotCount > MaxVisible) {
          UINTN  MaxTop = SlotCount - MaxVisible;
          if (Wheel > 0) {
            ScrollTop = (ScrollTop > 0) ? (ScrollTop - 1U) : 0U;
          } else {
            ScrollTop = (ScrollTop < MaxTop) ? (ScrollTop + 1U) : MaxTop;
          }

          DrawSessionPickerDialog (
            Theme, Slots, SlotCount, ActiveSlot, DefaultSelectedIdx, SelectedIdx,
            ScrollTop, MaxVisible, DlgX, DlgY, DlgW, DlgH, RowH, RowGap,
            BtnOkX, BtnOkW, BtnDelX, BtnDelW, BtnClearAllX, BtnClearAllW,
            BtnCancelX, BtnCancelW, BtnY, BtnH
            );
        }
      } else if (Clicked) {
        UINTN  EndIdx = ScrollTop + MaxVisible;
        if (EndIdx > SlotCount) {
          EndIdx = SlotCount;
        }

        if ((mUi.MouseX < DlgX) || (mUi.MouseX >= DlgX + DlgW) ||
            (mUi.MouseY < DlgY) || (mUi.MouseY >= DlgY + DlgH))
        {
          if (TickTimer != NULL) {
            gBS->SetTimer (TickTimer, TimerCancel, 0);
            gBS->CloseEvent (TickTimer);
          }

          AgentUiRender ();
          return UI_SESSION_CANCEL;
        }

        for (Idx = ScrollTop; Idx < EndIdx; Idx++) {
          INT32  CardY = ListTop + (INT32)(Idx - ScrollTop) * (RowH + RowGap);
          if ((mUi.MouseX >= CardX) && (mUi.MouseX < CardX + CardW) &&
              (mUi.MouseY >= CardY) && (mUi.MouseY < CardY + RowH))
          {
            if (SelectedIdx == Idx) {
              *OutSelectedSlot = Slots[Idx].Slot;
              if (TickTimer != NULL) {
                gBS->SetTimer (TickTimer, TimerCancel, 0);
                gBS->CloseEvent (TickTimer);
              }

              AgentUiRender ();
              return UI_SESSION_RESTORE;
            } else {
              SelectedIdx = Idx;
              DrawSessionPickerDialog (
                Theme, Slots, SlotCount, ActiveSlot, DefaultSelectedIdx, SelectedIdx,
                ScrollTop, MaxVisible, DlgX, DlgY, DlgW, DlgH, RowH, RowGap,
                BtnOkX, BtnOkW, BtnDelX, BtnDelW, BtnClearAllX, BtnClearAllW,
                BtnCancelX, BtnCancelW, BtnY, BtnH
                );
              break;
            }
          }
        }

        if ((mUi.MouseX >= BtnOkX) && (mUi.MouseX < BtnOkX + BtnOkW) &&
            (mUi.MouseY >= BtnY) && (mUi.MouseY < BtnY + BtnH))
        {
          *OutSelectedSlot = Slots[SelectedIdx].Slot;
          if (TickTimer != NULL) {
            gBS->SetTimer (TickTimer, TimerCancel, 0);
            gBS->CloseEvent (TickTimer);
          }

          AgentUiRender ();
          return UI_SESSION_RESTORE;
        }

        if ((mUi.MouseX >= BtnDelX) && (mUi.MouseX < BtnDelX + BtnDelW) &&
            (mUi.MouseY >= BtnY) && (mUi.MouseY < BtnY + BtnH))
        {
          *OutSelectedSlot = Slots[SelectedIdx].Slot;
          if (TickTimer != NULL) {
            gBS->SetTimer (TickTimer, TimerCancel, 0);
            gBS->CloseEvent (TickTimer);
          }

          AgentUiRender ();
          return UI_SESSION_DELETE;
        }

        if ((mUi.MouseX >= BtnClearAllX) && (mUi.MouseX < BtnClearAllX + BtnClearAllW) &&
            (mUi.MouseY >= BtnY) && (mUi.MouseY < BtnY + BtnH))
        {
          if (TickTimer != NULL) {
            gBS->SetTimer (TickTimer, TimerCancel, 0);
            gBS->CloseEvent (TickTimer);
          }

          AgentUiRender ();
          return UI_SESSION_DELETE_ALL;
        }

        if ((mUi.MouseX >= BtnCancelX) && (mUi.MouseX < BtnCancelX + BtnCancelW) &&
            (mUi.MouseY >= BtnY) && (mUi.MouseY < BtnY + BtnH))
        {
          if (TickTimer != NULL) {
            gBS->SetTimer (TickTimer, TimerCancel, 0);
            gBS->CloseEvent (TickTimer);
          }

          AgentUiRender ();
          return UI_SESSION_CANCEL;
        }
      } else if (Moved) {
        PresentFrame ();
      }
    }

    if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      if (Key.ScanCode == SCAN_UP) {
        SelectedIdx = (SelectedIdx > 0) ? (SelectedIdx - 1U) : (SlotCount - 1U);
        if (SelectedIdx < ScrollTop) {
          ScrollTop = SelectedIdx;
        } else if (SelectedIdx >= ScrollTop + MaxVisible) {
          ScrollTop = SelectedIdx - MaxVisible + 1U;
        }

        DrawSessionPickerDialog (
          Theme, Slots, SlotCount, ActiveSlot, DefaultSelectedIdx, SelectedIdx,
          ScrollTop, MaxVisible, DlgX, DlgY, DlgW, DlgH, RowH, RowGap,
          BtnOkX, BtnOkW, BtnDelX, BtnDelW, BtnClearAllX, BtnClearAllW,
          BtnCancelX, BtnCancelW, BtnY, BtnH
          );
        continue;
      }

      if (Key.ScanCode == SCAN_DOWN) {
        SelectedIdx = (SelectedIdx + 1U < SlotCount) ? (SelectedIdx + 1U) : 0U;
        if (SelectedIdx < ScrollTop) {
          ScrollTop = SelectedIdx;
        } else if (SelectedIdx >= ScrollTop + MaxVisible) {
          ScrollTop = SelectedIdx - MaxVisible + 1U;
        }

        DrawSessionPickerDialog (
          Theme, Slots, SlotCount, ActiveSlot, DefaultSelectedIdx, SelectedIdx,
          ScrollTop, MaxVisible, DlgX, DlgY, DlgW, DlgH, RowH, RowGap,
          BtnOkX, BtnOkW, BtnDelX, BtnDelW, BtnClearAllX, BtnClearAllW,
          BtnCancelX, BtnCancelW, BtnY, BtnH
          );
        continue;
      }

      if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n')) {
        *OutSelectedSlot = Slots[SelectedIdx].Slot;
        if (TickTimer != NULL) {
          gBS->SetTimer (TickTimer, TimerCancel, 0);
          gBS->CloseEvent (TickTimer);
        }

        AgentUiRender ();
        return UI_SESSION_RESTORE;
      }

      if ((Key.UnicodeChar >= L'1') && (Key.UnicodeChar <= L'9')) {
        UINTN  WantSlot = (UINTN)(Key.UnicodeChar - L'1');
        for (Idx = 0; Idx < SlotCount; Idx++) {
          if (Slots[Idx].Slot == WantSlot) {
            *OutSelectedSlot = WantSlot;
            if (TickTimer != NULL) {
              gBS->SetTimer (TickTimer, TimerCancel, 0);
              gBS->CloseEvent (TickTimer);
            }

            AgentUiRender ();
            return UI_SESSION_RESTORE;
          }
        }
      }

      if ((Key.ScanCode == SCAN_DELETE) || (Key.UnicodeChar == L'd') || (Key.UnicodeChar == L'D')) {
        *OutSelectedSlot = Slots[SelectedIdx].Slot;
        if (TickTimer != NULL) {
          gBS->SetTimer (TickTimer, TimerCancel, 0);
          gBS->CloseEvent (TickTimer);
        }

        AgentUiRender ();
        return UI_SESSION_DELETE;
      }

      if ((Key.UnicodeChar == L'c') || (Key.UnicodeChar == L'C')) {
        if (TickTimer != NULL) {
          gBS->SetTimer (TickTimer, TimerCancel, 0);
          gBS->CloseEvent (TickTimer);
        }

        AgentUiRender ();
        return UI_SESSION_DELETE_ALL;
      }

      if ((Key.ScanCode == SCAN_ESC) || (Key.UnicodeChar == L'q') || (Key.UnicodeChar == L'Q')) {
        if (TickTimer != NULL) {
          gBS->SetTimer (TickTimer, TimerCancel, 0);
          gBS->CloseEvent (TickTimer);
        }

        AgentUiRender ();
        return UI_SESSION_CANCEL;
      }
    }
  }
}

STATIC
VOID
PumpMouseEvents (
  IN BOOLEAN  AllowI2cPad
  )
{
  BOOLEAN  Moved   = FALSE;
  BOOLEAN  Clicked = FALSE;
  BOOLEAN  RClick  = FALSE;
  INT32    Wheel   = 0;

  if (!mUi.UseGop || !mUi.HasMouse) {
    return;
  }

  PollPointers (AllowI2cPad, &Moved, &Clicked, &RClick, &Wheel);

  if (AllowI2cPad && RClick) {
    mUi.KbFocus.Active = FALSE;
    if (mUi.CtxMenuOpen) {
      mUi.CtxMenuOpen = FALSE;
      AgentUiRender ();
      return;
    }

    if (mUi.InfoModalKind != UI_INFO_MODAL_NONE) {
      mUi.InfoModalKind = UI_INFO_MODAL_NONE;
      AgentUiRender ();
      return;
    }

    if (mUi.BrandMenuOpen || mUi.DisplayPopupOpen || mUi.ModelPopupOpen) {
      mUi.BrandMenuOpen    = FALSE;
      mUi.BrandMenuView    = BRAND_MENU_ROOT;
      mUi.DisplayPopupOpen = FALSE;
      mUi.ModelPopupOpen   = FALSE;
      AgentUiRender ();
      return;
    }

    mUi.CtxMenuOpen = TRUE;
    mUi.CtxMenuX    = mUi.MouseX;
    mUi.CtxMenuY    = mUi.MouseY;
    mUi.CtxMenuSel  = 0;
    if ((mUi.MouseX >= mUi.CompX) && (mUi.MouseX < mUi.CompX + mUi.CompW) &&
        (mUi.MouseY >= mUi.CompY) && (mUi.MouseY < mUi.CompY + mUi.CompH))
    {
      mUi.CtxMenuTarget = CTX_TARGET_INPUT;
      mUi.CtxMenuMsgIdx = -1;
    } else {
      mUi.CtxMenuTarget = CTX_TARGET_CHAT;
      mUi.CtxMenuMsgIdx = FindMsgIdxAtY (mUi.MouseY);
    }

    AgentUiRender ();
    return;
  }

  if (Wheel != 0) {
    if (AllowI2cPad && mUi.Ime.Enabled && (mUi.Ime.PreeditLen > 0) &&
        (mUi.ImePopW > 0) &&
        (mUi.MouseX >= mUi.ImePopX) && (mUi.MouseX < mUi.ImePopX + mUi.ImePopW) &&
        (mUi.MouseY >= mUi.ImePopY) && (mUi.MouseY < mUi.ImePopY + mUi.ImePopH))
    {
      if (Wheel > 0) {
        UiImePagePrev (&mUi.Ime);
      } else {
        UiImePageNext (&mUi.Ime);
      }
    } else if (AllowI2cPad && mUi.DisplayPopupOpen && (mUi.DisplayPopupView == DISPLAY_POPUP_MODES)) {
      UI_DISP_MODE_ENTRY  Modes[48];
      UINTN               Total   = CollectValidDisplayModes (Modes, 48);
      UINTN               PageCnt = (Total + UI_DISP_MODE_PAGE_SIZE - 1U) / UI_DISP_MODE_PAGE_SIZE;
      if ((Wheel > 0) && (mUi.DisplayPopupPage > 0)) {
        mUi.DisplayPopupPage--;
      } else if ((Wheel < 0) && (mUi.DisplayPopupPage + 1U < PageCnt)) {
        mUi.DisplayPopupPage++;
      }
    } else if (AllowI2cPad && mUi.ModelPopupOpen) {
      UINTN  PageCnt = (mUi.Config.ModelCount + UI_MODEL_PAGE_SIZE - 1) / UI_MODEL_PAGE_SIZE;
      if ((Wheel > 0) && (mUi.ModelPopupPage > 0)) {
        mUi.ModelPopupPage--;
      } else if ((Wheel < 0) && (mUi.ModelPopupPage + 1 < PageCnt)) {
        mUi.ModelPopupPage++;
      }
    } else {
      mUi.ScrollLinesFromBottom += Wheel;
      if (mUi.ScrollLinesFromBottom < 0) {
        mUi.ScrollLinesFromBottom = 0;
      }
    }

    AgentUiRender ();
  } else if (Clicked) {
    INTN  HitIdx = FindHitRectAt (mUi.MouseX, mUi.MouseY);
    if (AllowI2cPad) {
      if (HitIdx >= 0) {
        CHAR8    QueuedCmd[UI_INPUT_MAX];
        BOOLEAN  DummyQuit = FALSE;
        QueuedCmd[0] = '\0';
        if (DispatchUiHitAction (&mUi.HitRects[HitIdx], QueuedCmd, sizeof (QueuedCmd), &DummyQuit)) {
          if (DummyQuit) {
            mUi.CancelRequested = TRUE;
            mUi.QuitAfterBusy   = TRUE;
          } else if (QueuedCmd[0] != '\0') {
            CopyUtf8Safe (mUi.QueuedPrompt, sizeof (mUi.QueuedPrompt), QueuedCmd);
            mUi.HasQueuedPrompt = TRUE;
            AgentUiRender ();
          }
        }
      } else if (mUi.CtxMenuOpen || mUi.BrandMenuOpen || mUi.DisplayPopupOpen || mUi.ModelPopupOpen ||
                 (mUi.InfoModalKind != UI_INFO_MODAL_NONE))
      {
        mUi.CtxMenuOpen      = FALSE;
        mUi.BrandMenuOpen    = FALSE;
        mUi.BrandMenuView    = BRAND_MENU_ROOT;
        mUi.DisplayPopupOpen = FALSE;
        mUi.ModelPopupOpen   = FALSE;
        mUi.InfoModalKind    = UI_INFO_MODAL_NONE;
        AgentUiRender ();
      } else if (Moved) {
        PresentFrame ();
      }
    } else if ((HitIdx >= 0) && HandleCommonUiHit (&mUi.HitRects[HitIdx])) {
      AgentUiRender ();
    } else if (Moved) {
      PresentFrame ();
    }
  } else if (Moved) {
    INTN  PrevHover = mUi.HoveredIdx;
    mUi.HoveredIdx = FindHitRectAt (mUi.MouseX, mUi.MouseY);
    if (AllowI2cPad && (mUi.HoveredIdx != PrevHover)) {
      AgentUiRender ();
    } else {
      PresentFrame ();
    }
  }
}

STATIC
BOOLEAN
HandleComposerKeyWhileBusy (
  IN CONST EFI_KEY_DATA   *KeyData,
  IN CONST EFI_INPUT_KEY  *Key
  )
{
  // Close open overlays before treating ESC as LLM cancel.
  if (mUi.InfoModalKind != UI_INFO_MODAL_NONE) {
    if ((Key->ScanCode == SCAN_ESC) || (Key->UnicodeChar == L'\r') || (Key->UnicodeChar == L'\n') || (Key->UnicodeChar == L' ')) {
      mUi.InfoModalKind = UI_INFO_MODAL_NONE;
      AgentUiRender ();
    }

    return FALSE;
  }

  // F2 / Ctrl+Space / Shift+Space toggles English / Chinese Pinyin IME.
  if ((Key->ScanCode == SCAN_F2) ||
      ((Key->UnicodeChar == L' ') &&
       ((KeyData->KeyState.KeyShiftState & EFI_SHIFT_STATE_VALID) != 0) &&
       ((KeyData->KeyState.KeyShiftState & (EFI_LEFT_CONTROL_PRESSED | EFI_RIGHT_CONTROL_PRESSED |
                                            EFI_LEFT_SHIFT_PRESSED | EFI_RIGHT_SHIFT_PRESSED)) != 0)))
  {
    if (mUi.UseGop) {
      if (mUi.Ime.Enabled && (mUi.Ime.PreeditLen > 0)) {
        UiImeCommitRawPreedit (&mUi.Ime, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
      }

      UiImeToggle (&mUi.Ime);
      AgentUiRender ();
    }

    return FALSE;
  }

  // Ctrl+V paste.
  if ((Key->UnicodeChar == 0x16) ||
      (((Key->UnicodeChar == L'v') || (Key->UnicodeChar == L'V')) &&
       ((KeyData->KeyState.KeyShiftState & EFI_SHIFT_STATE_VALID) != 0) &&
       ((KeyData->KeyState.KeyShiftState & (EFI_LEFT_CONTROL_PRESSED | EFI_RIGHT_CONTROL_PRESSED)) != 0)))
  {
    if (mUi.Clipboard[0] != '\0') {
      if (mUi.Ime.Enabled && (mUi.Ime.PreeditLen > 0)) {
        UiImeCommitRawPreedit (&mUi.Ime, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
      }

      InputInsertBytesAtCursor (mUi.Clipboard, AsciiStrLen (mUi.Clipboard));
      AgentUiRender ();
    }

    return FALSE;
  }

  // Active Chinese Pinyin IME preedit & candidate selection.
  if (mUi.UseGop && mUi.Ime.Enabled && (mUi.CurrentInput[0] != '/')) {
    if (((Key->UnicodeChar >= L'a') && (Key->UnicodeChar <= L'z')) ||
        ((Key->UnicodeChar == L'\'') && (mUi.Ime.PreeditLen > 0)))
    {
      if (UiImePushChar (&mUi.Ime, (CHAR8)Key->UnicodeChar)) {
        AgentUiRender ();
        return FALSE;
      }
    }

    if (mUi.Ime.PreeditLen > 0) {
      if ((Key->UnicodeChar >= L'1') && (Key->UnicodeChar <= (CHAR16)(L'0' + UI_IME_PAGE_SIZE))) {
        UINTN  Rel = (UINTN)(Key->UnicodeChar - L'1');
        UINTN  Vis = (mUi.Ime.VisibleOnPage > 0) ? mUi.Ime.VisibleOnPage : UI_IME_PAGE_SIZE;
        UINTN  Idx = mUi.Ime.PageStart + Rel;
        if ((Rel < Vis) && (Idx < mUi.Ime.CandCount)) {
          UiImeCommitCandidate (&mUi.Ime, Idx, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
          AgentUiRender ();
        }

        return FALSE;
      }

      if (Key->UnicodeChar == L' ') {
        UINTN  Idx = mUi.Ime.PageStart + mUi.Ime.SelectedInPage;
        if (Idx < mUi.Ime.CandCount) {
          UiImeCommitCandidate (&mUi.Ime, Idx, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
          AgentUiRender ();
        }

        return FALSE;
      }

      if ((Key->UnicodeChar == L'\r') || (Key->UnicodeChar == L'\n')) {
        UiImeCommitRawPreedit (&mUi.Ime, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
        AgentUiRender ();
        return FALSE;
      }

      if ((Key->UnicodeChar == L'\b') || (Key->UnicodeChar == 0x7F)) {
        UiImeBackspace (&mUi.Ime);
        AgentUiRender ();
        return FALSE;
      }

      if (Key->ScanCode == SCAN_ESC) {
        UiImeResetPreedit (&mUi.Ime);
        AgentUiRender ();
        return FALSE;
      }

      if (Key->ScanCode == SCAN_LEFT) {
        UiImeMoveSelection (&mUi.Ime, -1);
        AgentUiRender ();
        return FALSE;
      }

      if (Key->ScanCode == SCAN_RIGHT) {
        UiImeMoveSelection (&mUi.Ime, 1);
        AgentUiRender ();
        return FALSE;
      }

      if ((Key->UnicodeChar == L'-') || (Key->UnicodeChar == L'[') || (Key->ScanCode == SCAN_UP) || (Key->ScanCode == SCAN_PAGE_UP)) {
        UiImePagePrev (&mUi.Ime);
        AgentUiRender ();
        return FALSE;
      }

      if ((Key->UnicodeChar == L'=') || (Key->UnicodeChar == L']') || (Key->ScanCode == SCAN_DOWN) || (Key->ScanCode == SCAN_PAGE_DOWN)) {
        UiImePageNext (&mUi.Ime);
        AgentUiRender ();
        return FALSE;
      }

      if ((Key->UnicodeChar >= 0x21) && (Key->UnicodeChar <= 0x7E)) {
        UINTN        Idx     = mUi.Ime.PageStart + mUi.Ime.SelectedInPage;
        CHAR8        Ch      = (CHAR8)Key->UnicodeChar;
        CONST CHAR8  *ZhPunct = NULL;
        if (Idx < mUi.Ime.CandCount) {
          UiImeCommitCandidate (&mUi.Ime, Idx, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
        } else {
          UiImeCommitRawPreedit (&mUi.Ime, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
        }

        if (!UiImeShouldUseAsciiPunct (mUi.CurrentInput, mUi.CurrentCursorPos, Ch)) {
          ZhPunct = UiImeMapChinesePunctEx (&mUi.Ime, Ch);
        }

        if (ZhPunct != NULL) {
          InputInsertBytesAtCursor (ZhPunct, AsciiStrLen (ZhPunct));
        } else {
          InputInsertBytesAtCursor (&Ch, 1);
        }

        AgentUiRender ();
        return FALSE;
      }
    } else if ((Key->UnicodeChar >= 0x20) && (Key->UnicodeChar <= 0x7E) && (Key->UnicodeChar != L'/')) {
      CHAR8        Ch = (CHAR8)Key->UnicodeChar;
      CONST CHAR8  *ZhPunct = NULL;
      if (!UiImeShouldUseAsciiPunct (mUi.CurrentInput, mUi.CurrentCursorPos, Ch)) {
        ZhPunct = UiImeMapChinesePunctEx (&mUi.Ime, Ch);
      }

      if (ZhPunct != NULL) {
        if (InputInsertBytesAtCursor (ZhPunct, AsciiStrLen (ZhPunct))) {
          AgentUiRender ();
        }

        return FALSE;
      }
    }
  }

  if (Key->ScanCode == SCAN_ESC) {
    if (mUi.CtxMenuOpen || mUi.BrandMenuOpen || mUi.DisplayPopupOpen || mUi.ModelPopupOpen) {
      mUi.CtxMenuOpen      = FALSE;
      mUi.BrandMenuOpen    = FALSE;
      mUi.BrandMenuView    = BRAND_MENU_ROOT;
      mUi.DisplayPopupOpen = FALSE;
      mUi.ModelPopupOpen   = FALSE;
      AgentUiRender ();
      return FALSE;
    }

    mUi.CancelRequested = TRUE;
    return TRUE;
  }

  if (mUi.UseGop && (Key->ScanCode == SCAN_PAGE_UP)) {
    mUi.ScrollLinesFromBottom += 6;
    AgentUiRender ();
    return FALSE;
  }

  if (mUi.UseGop && (Key->ScanCode == SCAN_PAGE_DOWN)) {
    mUi.ScrollLinesFromBottom -= 6;
    if (mUi.ScrollLinesFromBottom < 0) {
      mUi.ScrollLinesFromBottom = 0;
    }

    AgentUiRender ();
    return FALSE;
  }

  if (Key->ScanCode == SCAN_LEFT) {
    if (mUi.CurrentCursorPos > 0) {
      mUi.CurrentCursorPos = Utf8PrevCharPos (mUi.CurrentInput, mUi.CurrentCursorPos);
      AgentUiRender ();
    }

    return FALSE;
  }

  if (Key->ScanCode == SCAN_RIGHT) {
    if (mUi.CurrentCursorPos < mUi.CurrentInputLen) {
      mUi.CurrentCursorPos = Utf8NextCharPos (mUi.CurrentInput, mUi.CurrentInputLen, mUi.CurrentCursorPos);
      AgentUiRender ();
    }

    return FALSE;
  }

  if (Key->ScanCode == SCAN_HOME) {
    mUi.CurrentCursorPos = 0;
    AgentUiRender ();
    return FALSE;
  }

  if (Key->ScanCode == SCAN_END) {
    mUi.CurrentCursorPos = mUi.CurrentInputLen;
    AgentUiRender ();
    return FALSE;
  }

  if (Key->ScanCode == SCAN_DELETE) {
    if (InputDeleteAtCursor ()) {
      AgentUiRender ();
    }

    return FALSE;
  }

  if ((Key->UnicodeChar == L'\b') || (Key->UnicodeChar == 0x7F)) {
    if (InputBackspaceAtCursor ()) {
      AgentUiRender ();
    }

    return FALSE;
  }

  if ((Key->UnicodeChar == L'\r') || (Key->UnicodeChar == L'\n')) {
    if (mUi.CurrentInputLen > 0) {
      CopyUtf8Safe (mUi.QueuedPrompt, sizeof (mUi.QueuedPrompt), mUi.CurrentInput);
      mUi.HasQueuedPrompt = TRUE;
      InputReset ();
      AgentUiRender ();
    }

    return FALSE;
  }

  if ((Key->UnicodeChar >= 0x20) && (Key->UnicodeChar <= 0x7E)) {
    CHAR8  Ch = (CHAR8)Key->UnicodeChar;
    if (InputInsertBytesAtCursor (&Ch, 1)) {
      AgentUiRender ();
    }
  }

  return FALSE;
}

STATIC
VOID
EFIAPI
OnBusyPumpTimer (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;

  if (!mUi.UseGop || mUi.InRender || mUi.InBusyTick) {
    return;
  }

  mUi.InBusyTick = TRUE;
  if (mUi.HasMouse) {
    PumpMouseEvents (FALSE);
  }

  if (mUi.IsBusy) {
    UpdateBusyElapsedSec (30U);
    if (mUi.BusyElapsedSec != mUi.BusyLastRenderedSec) {
      RedrawBusyTimerBars ();
    }
  }

  mUi.InBusyTick = FALSE;
}

VOID
AgentUiSetBusyPump (
  IN BOOLEAN  Enable
  )
{
  EFI_STATUS  Status;

  if (Enable) {
    if (!mUi.UseGop) {
      return;
    }

    if (mUi.BusyPumpTimer == NULL) {
      Status = gBS->CreateEvent (
                      EVT_TIMER | EVT_NOTIFY_SIGNAL,
                      TPL_CALLBACK,
                      OnBusyPumpTimer,
                      NULL,
                      &mUi.BusyPumpTimer
                      );
      if (EFI_ERROR (Status)) {
        mUi.BusyPumpTimer = NULL;
        return;
      }
    }

    gBS->SetTimer (mUi.BusyPumpTimer, TimerPeriodic, 300000);
  } else if (mUi.BusyPumpTimer != NULL) {
    gBS->SetTimer (mUi.BusyPumpTimer, TimerCancel, 0);
  }
}

BOOLEAN
EFIAPI
AgentUiPollCancel (
  IN VOID  *Context
  )
{
  EFI_KEY_DATA   KeyData;
  EFI_INPUT_KEY  Key;
  EFI_STATUS     Status;

  (VOID)Context;

  if (!mUi.InRender && !mUi.InBusyTick) {
    PumpMouseEvents (TRUE);
    if (mUi.IsBusy) {
      UpdateBusyElapsedSec (0U);
      if (mUi.BusyElapsedSec != mUi.BusyLastRenderedSec) {
        RedrawBusyTimerBars ();
      }
    }
  }

  if (mUi.CancelRequested) {
    return TRUE;
  }

  {
    UINTN  KeyIdx;
    for (KeyIdx = 0; KeyIdx < 8U; KeyIdx++) {
      ZeroMem (&KeyData, sizeof (KeyData));
      if (mUi.ConInEx != NULL) {
        Status = mUi.ConInEx->ReadKeyStrokeEx (mUi.ConInEx, &KeyData);
        Key    = KeyData.Key;
      } else if (gST->ConIn != NULL) {
        Status = gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
      } else {
        return FALSE;
      }

      if (EFI_ERROR (Status)) {
        break;
      }

      if (HandleComposerKeyWhileBusy (&KeyData, &Key)) {
        return TRUE;
      }
    }
  }

  return FALSE;
}

EFI_STATUS
AgentUiExportChatMarkdown (
  IN CONST CHAR16  *Path
  )
{
  AGENT_STRBUF  Md;
  EFI_STATUS    Status;
  UINTN         Idx;

  if (Path == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = AgentStrBufInit (&Md, 4096);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  AgentStrBufAppend (&Md, "# UEFI AI Agent Session Log\n\n");
  for (Idx = 0; Idx < mUi.MessageCount; Idx++) {
    AgentStrBufAppend (&Md, "## ");
    AgentStrBufAppend (&Md, mUi.Messages[Idx].Title);
    AgentStrBufAppend (&Md, "\n\n");
    if (mUi.Messages[Idx].Text != NULL) {
      AgentStrBufAppend (&Md, mUi.Messages[Idx].Text);
    }

    AgentStrBufAppend (&Md, "\n\n");
  }

  Status = AgentWriteFileToEsp (Path, Md.Data, Md.Length);
  AgentStrBufFree (&Md);
  return Status;
}

VOID
AgentUiFormatDisplayInfo (
  OUT AGENT_STRBUF  *Out
  )
{
  UINT32                                ModeIdx;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *Info;
  UINTN                                 InfoSize;
  EFI_STATUS                            Status;
  UINT32                                GopAr;

  if (Out == NULL) {
    return;
  }

  if (!mUi.UseGop || (mUi.Gop == NULL) || (mUi.Gop->Mode == NULL)) {
    AgentStrBufAppend (Out, "GOP graphical output unavailable (using SimpleTextOut console).\n");
    return;
  }

  GopAr = (mUi.PhysHeight > 0U)
          ? (UINT32)DivU64x32 (MultU64x32 ((UINT64)mUi.PhysWidth, 1000U) + (UINT64)(mUi.PhysHeight / 2U), mUi.PhysHeight)
          : 0U;

  AgentStrBufAppendFmt (
    Out,
    "Active GOP Mode : %u (OrigMode=%u, MaxMode=%u)\n"
    "Physical Output : %ux%u (AR=%u.%03u)\n"
    "Logical Canvas  : %ux%u (ScaleMode=%u: %a)\n"
    "Target Panel AR : %u.%03u (source=%a)\n",
    mUi.ActiveGopMode,
    mUi.OrigGopMode,
    mUi.Gop->Mode->MaxMode,
    mUi.PhysWidth,
    mUi.PhysHeight,
    GopAr / 1000U,
    GopAr % 1000U,
    mUi.Width,
    mUi.Height,
    mUi.ScaleMode,
    (mUi.ScaleMode == 0U) ? "1:1 direct" : ((mUi.ScaleMode == 1U) ? "2x integer" : "anamorphic/bilinear"),
    mUi.PanelAspect1000 / 1000U,
    mUi.PanelAspect1000 % 1000U,
    (mUi.PanelArSource != NULL) ? mUi.PanelArSource : "unknown"
    );

  if (mUi.EdidValid) {
    AgentStrBufAppendFmt (
      Out,
      "EDID Panel      : Native=%ux%u Size=%ux%ucm EDID_AR=%u.%03u\n",
      mUi.EdidNativeW,
      mUi.EdidNativeH,
      mUi.EdidPhysWcm,
      mUi.EdidPhysHcm,
      mUi.EdidAspect1000 / 1000U,
      mUi.EdidAspect1000 % 1000U
      );
  } else {
    AgentStrBufAppend (Out, "EDID Panel      : not exposed by GOP/ConSplitter\n");
  }

  AgentStrBufAppend (Out, "\nAvailable GOP Modes:\n");
  for (ModeIdx = 0; ModeIdx < mUi.Gop->Mode->MaxMode; ModeIdx++) {
    Info     = NULL;
    InfoSize = 0;
    Status   = mUi.Gop->QueryMode (mUi.Gop, ModeIdx, &InfoSize, &Info);
    if (!EFI_ERROR (Status) && (Info != NULL)) {
      UINT32  W  = Info->HorizontalResolution;
      UINT32  H  = Info->VerticalResolution;
      UINT32  Ar = (H > 0U) ? (UINT32)DivU64x32 (MultU64x32 ((UINT64)W, 1000U) + (UINT64)(H / 2U), H) : 0U;

      AgentStrBufAppendFmt (
        Out,
        "  [%2u] %4ux%-4u (AR=%u.%03u)%a\n",
        ModeIdx,
        W,
        H,
        Ar / 1000U,
        Ar % 1000U,
        (ModeIdx == mUi.ActiveGopMode) ? "  <-- ACTIVE" : ""
        );
      FreePool (Info);
    }
  }

  AgentStrBufAppend (
    Out,
    "\nCommands: /display mode <idx|auto> | /display aspect <W:H|auto> | /display scale <1|1.25|1.5|2|auto>"
    );
}

EFI_STATUS
AgentUiHandleDisplayCmd (
  IN  CONST CHAR8   *Args,
  OUT AGENT_STRBUF  *Out
  )
{
  CHAR8        Buf[128];
  CHAR8        *Sub;
  CHAR8        *Val;
  BOOLEAN      Changed = FALSE;

  if (Out == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (!mUi.UseGop || (mUi.Gop == NULL) || (mUi.Gop->Mode == NULL)) {
    AgentStrBufAppend (Out, "GOP graphical output unavailable.");
    return EFI_UNSUPPORTED;
  }

  if ((Args == NULL) || (*Args == '\0')) {
    AgentUiFormatDisplayInfo (Out);
    return EFI_SUCCESS;
  }

  AsciiSPrint (Buf, sizeof (Buf), "%a", Args);
  Sub = AgentTrimAscii (Buf);
  if (*Sub == '\0') {
    AgentUiFormatDisplayInfo (Out);
    return EFI_SUCCESS;
  }

  Val = Sub;
  while ((*Val != '\0') && (*Val != ' ') && (*Val != '\t')) {
    Val++;
  }

  if (*Val != '\0') {
    *Val = '\0';
    Val  = AgentTrimAscii (Val + 1);
  } else {
    Val = "";
  }

  if (*Val == '\0') {
    AgentStrBufAppend (Out, "Usage: /display [mode <idx|auto> | aspect <W:H|auto> | scale <1|1.25|1.5|2|auto>]");
    return EFI_INVALID_PARAMETER;
  }

  if (AgentAsciiStriCmp (Sub, "mode") == 0) {
    if (AgentAsciiStriCmp (Val, "auto") == 0) {
      mUi.ModeOverride = -1;
      Changed          = TRUE;
    } else if ((*Val >= '0') && (*Val <= '9')) {
      UINT32       Idx = 0;
      CONST CHAR8  *P  = Val;
      while ((*P >= '0') && (*P <= '9')) {
        Idx = Idx * 10U + (UINT32)(*P - '0');
        if (Idx > 999U) {
          break;
        }

        P++;
      }

      if ((*P == '\0') && (Idx < mUi.Gop->Mode->MaxMode)) {
        mUi.ModeOverride = (INT32)Idx;
        Changed          = TRUE;
      }
    }

    if (!Changed) {
      AgentStrBufAppendFmt (Out, "Invalid GOP mode '%a' (valid: 0..%u or auto).", Val, mUi.Gop->Mode->MaxMode - 1U);
      return EFI_INVALID_PARAMETER;
    }
  } else if (AgentAsciiStriCmp (Sub, "aspect") == 0) {
    UINT32  Ar = 0;
    if (!AgentParseDisplayAspect1000 (Val, &Ar)) {
      AgentStrBufAppendFmt (Out, "Invalid aspect '%a' (example: 16:9, 16:10, 4:3, or auto).", Val);
      return EFI_INVALID_PARAMETER;
    }

    mUi.AspectOverride1000 = Ar;
    Changed                = TRUE;
  } else if (AgentAsciiStriCmp (Sub, "scale") == 0) {
    UINT32  Scale = 0;
    if (!AgentParseDisplayScalePct (Val, &Scale)) {
      AgentStrBufAppendFmt (Out, "Invalid scale '%a' (supported: 1, 1.25, 1.5, 2, 100..250, or auto).", Val);
      return EFI_INVALID_PARAMETER;
    }

    mUi.ScaleOverridePct = Scale;
    Changed              = TRUE;
  } else {
    AgentStrBufAppendFmt (Out, "Unknown subcommand '%a'. Try: /display, /display mode, /display aspect, /display scale.", Sub);
    return EFI_INVALID_PARAMETER;
  }

  if (!mUi.EdidValid) {
    ProbeDisplayEdid ();
  }

  SelectAndApplyGopMode ();
  if (!ConfigureVirtualCanvas ()) {
    AgentStrBufAppend (Out, "Failed to reallocate display framebuffer.");
    return EFI_OUT_OF_RESOURCES;
  }

  AgentUiFormatDisplayInfo (Out);
  return EFI_SUCCESS;
}
