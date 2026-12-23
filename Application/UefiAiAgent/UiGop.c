/** @file
  Modern UartStudio-style GOP graphical UI (Light default + Dark toggle + AA fonts + UEFI mouse)
  with SimpleTextOut console fallback.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AgentUi.h"
#include "AgentTools.h"
#include "UiDraw.h"
#include "UiIme.h"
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
  HIT_CARD_TOGGLE,
  HIT_CARD_COPY,
  HIT_TOOL_PREV_PAGE,
  HIT_TOOL_NEXT_PAGE,
  HIT_SLASH_ITEM,
  HIT_SLASH_PREV,
  HIT_SLASH_NEXT,
  HIT_BRAND_MENU,
  HIT_BRAND_HELP,
  HIT_BRAND_ABOUT,
  HIT_MODAL_BACKDROP,
  HIT_MODAL_BODY,
  HIT_MODAL_CLOSE,
  HIT_WELCOME_PROMPT
} UI_HIT_ACTION;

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
  CHAR8                           ActiveTool[48];
  UI_MESSAGE                      Messages[UI_MAX_MESSAGES];
  UINTN                           MessageCount;
  INTN                            ScrollLinesFromBottom;
  CHAR8                           *History[UI_HISTORY_SIZE];
  UINTN                           HistoryCount;
  CHAR8                           CurrentInput[UI_INPUT_MAX];
  UINTN                           CurrentInputLen;
  UINTN                           CurrentCursorPos;
  UINTN                           InputViewOffset;
  INT32                           InputTextX;

  // Native UEFI pointer state (USB Tablet + AbsolutePointer + SimplePointer)
  UI_USB_TABLET                   UsbTablet;
  EFI_ABSOLUTE_POINTER_PROTOCOL   *AbsPtrs[UI_MAX_POINTERS];
  UINTN                           AbsPtrCount;
  EFI_SIMPLE_POINTER_PROTOCOL     *RelPtrs[UI_MAX_POINTERS];
  UINTN                           RelPtrCount;
  BOOLEAN                         HasMouse;
  INT32                           MouseX;
  INT32                           MouseY;
  BOOLEAN                         UsbBtnDown;
  BOOLEAN                         AbsBtnDown;
  BOOLEAN                         RelBtnDown;
  BOOLEAN                         MouseDown;
  BOOLEAN                         PrevMouseDown;

  // Clickable hit-test regions & hover state
  UI_HIT_RECT                     HitRects[UI_MAX_HIT_RECTS];
  UINTN                           HitCount;
  INTN                            HoveredIdx;
  BOOLEAN                         ModelPopupOpen;
  UINT8                           ModelPopupView;
  UINTN                           ModelPopupSel;
  UINTN                           ModelPopupPage;
  UINTN                           ToolGridPage;
  BOOLEAN                         SidebarCollapsed;
  BOOLEAN                         SidebarToolsOpen;
  BOOLEAN                         SidebarSysOpen;
  BOOLEAN                         BrandMenuOpen;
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
  CONST CHAR8  *Cmd;
  CONST CHAR8  *Desc;
} UI_SLASH_CMD;

typedef struct {
  CHAR8  InsertText[96];
  CHAR8  DisplayCmd[48];
  CHAR8  Desc[96];
} UI_SLASH_POPUP_ITEM;

STATIC CONST UI_SLASH_CMD  mSlashCmds[] = {
  { "/audit",     "查看变更审计日志" },
  { "/auto",      "切换自动放行模式" },
  { "/clear",     "清空当前对话显示" },
  { "/compact",   "压缩当前上下文历史" },
  { "/config",    "显示当前配置摘要" },
  { "/context",   "查看上下文占用与设置" },
  { "/display",   "查看或调整显示比例" },
  { "/exit",      "退出 UEFI AI Agent" },
  { "/export",    "导出对话记录到 ESP" },
  { "/find",      "搜索并高亮历史消息" },
  { "/help",      "显示帮助与指令说明" },
  { "/lua ",      "执行内嵌 Lua 5.4 脚本" },
  { "/luafile ",  "运行 ESP 上的 Lua 脚本文件" },
  { "/memory",    "查看或添加长期记忆" },
  { "/model",     "切换模型 (或 /model <名>)" },
  { "/models",    "列出所有已配置模型" },
  { "/net",       "查看网卡与 IP 状态" },
  { "/netdebug",  "查看或切换网络调试日志" },
  { "/new",       "开始新会话" },
  { "/plan",      "查看或更新任务清单" },
  { "/policy",    "查看或修改工具策略" },
  { "/prompt",    "查看或设置系统提示词" },
  { "/quit",      "退出 UEFI AI Agent" },
  { "/raw",       "切换原始/美化输出" },
  { "/reasoning ","设置推理等级 (off/low/medium/high)" },
  { "/reconnect", "重新初始化网络栈" },
  { "/resume",    "弹出历史会话列表恢复" },
  { "/retry",     "重试上一条用户请求" },
  { "/ro",        "切换只读保护模式" },
  { "/rollback",  "回滚最近一次写入变更" },
  { "/rules",     "查看 rules.md 规则" },
  { "/run ",      "直接执行原生 UEFI 工具" },
  { "/save",      "保存当前会话到槽位" },
  { "/sessions",  "列出已保存的历史会话" },
  { "/status",    "查看 Agent 运行状态" },
  { "/steps",     "查看或设置最大步数" },
  { "/stream",    "切换 SSE 流式输出" },
  { "/swaphttp",  "切换 HTTP 驱动实例" },
  { "/swaptls",   "切换 TLS 证书校验" },
  { "/testapi",   "测试 LLM API 连通性" },
  { "/theme",     "切换浅色/深色主题" },
  { "/tools",     "列出所有原生工具" },
  { "/undo",      "撤销上一轮对话" }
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
      AsciiSPrint (Items[Count].Desc, sizeof (Items[Count].Desc), "%a", mSlashCmds[Idx].Desc);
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
    BOOLEAN                       IsHidAbsFallback;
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

    // QEMU usb-tablet: VID 0x0627, PID 0x0001, HID class 0x03 non-boot interface
    IsQemuTablet     = (DevDesc.IdVendor == 0x0627) && (DevDesc.IdProduct == 0x0001) && (IfDesc.InterfaceClass == 0x03);
    IsHidAbsFallback = (IfDesc.InterfaceClass == 0x03) && (IfDesc.InterfaceSubClass == 0x00) && (IfDesc.InterfaceProtocol == 0x00);
    if (!IsQemuTablet && !IsHidAbsFallback) {
      continue;
    }

    for (EpIdx = 0; EpIdx < IfDesc.NumEndpoints; EpIdx++) {
      EFI_USB_ENDPOINT_DESCRIPTOR  EpDesc;
      if (EFI_ERROR (UsbIo->UsbGetEndpointDescriptor (UsbIo, EpIdx, &EpDesc))) {
        continue;
      }

      if (((EpDesc.Attributes & 0x03) == USB_ENDPOINT_INTERRUPT) &&
          ((EpDesc.EndpointAddress & USB_ENDPOINT_DIR_IN) != 0) &&
          (IsQemuTablet || (EpDesc.MaxPacketSize == 6)))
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
InitPointers (
  VOID
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles;
  UINTN       Count;
  UINTN       Idx;

  mUi.AbsPtrCount   = 0;
  mUi.RelPtrCount   = 0;
  mUi.UsbBtnDown    = FALSE;
  mUi.AbsBtnDown    = FALSE;
  mUi.RelBtnDown    = FALSE;
  mUi.MouseDown     = FALSE;
  mUi.PrevMouseDown = FALSE;
  mUi.HasMouse      = FALSE;

  // 1. Bind native USB tablet (QEMU usb-tablet non-boot HID report) first.
  InitUsbTabletPointer ();

  // 2. Bind hardware AbsolutePointer handles, skipping ConSplitter's aggregate dummy handle.
  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiAbsolutePointerProtocolGuid, NULL, &Count, &Handles);
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    for (Idx = 0; (Idx < Count) && (mUi.AbsPtrCount < UI_MAX_POINTERS); Idx++) {
      EFI_ABSOLUTE_POINTER_PROTOCOL  *Abs = NULL;
      if (Handles[Idx] == gST->ConsoleInHandle) {
        continue;
      }

      if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiAbsolutePointerProtocolGuid, (VOID **)&Abs)) &&
          (Abs != NULL) &&
          (Abs->Mode != NULL) &&
          (Abs->Mode->AbsoluteMaxX > Abs->Mode->AbsoluteMinX) &&
          (Abs->Mode->AbsoluteMaxY > Abs->Mode->AbsoluteMinY))
      {
        Abs->Reset (Abs, FALSE);
        mUi.AbsPtrs[mUi.AbsPtrCount++] = Abs;
      }
    }

    FreePool (Handles);
  }

  // 3. Bind hardware SimplePointer handles (PS/2 or USB boot mouse), skipping ConSplitter's dummy handle.
  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimplePointerProtocolGuid, NULL, &Count, &Handles);
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    for (Idx = 0; (Idx < Count) && (mUi.RelPtrCount < UI_MAX_POINTERS); Idx++) {
      EFI_SIMPLE_POINTER_PROTOCOL  *Rel = NULL;
      if (Handles[Idx] == gST->ConsoleInHandle) {
        continue;
      }

      if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimplePointerProtocolGuid, (VOID **)&Rel)) &&
          (Rel != NULL) &&
          (Rel->Mode != NULL) &&
          ((Rel->Mode->ResolutionX > 0) || (Rel->Mode->ResolutionY > 0)))
      {
        Rel->Reset (Rel, FALSE);
        mUi.RelPtrs[mUi.RelPtrCount++] = Rel;
      }
    }

    FreePool (Handles);
  }

  mUi.HasMouse = (mUi.UsbTablet.UsbIo != NULL) || (mUi.AbsPtrCount > 0) || (mUi.RelPtrCount > 0);
  if (mUi.HasMouse) {
    mUi.MouseX = (INT32)(mUi.Width / 2);
    mUi.MouseY = (INT32)(mUi.Height / 2);
  }

  DEBUG ((
    DEBUG_INFO,
    "UefiAiAgent: Pointer init UsbTablet=%d AbsPtr=%u RelPtr=%u HasMouse=%d\n",
    (mUi.UsbTablet.UsbIo != NULL) ? 1 : 0,
    (UINT32)mUi.AbsPtrCount,
    (UINT32)mUi.RelPtrCount,
    mUi.HasMouse ? 1 : 0
    ));
}

STATIC
VOID
PollPointers (
  OUT BOOLEAN  *OutMoved,
  OUT BOOLEAN  *OutLeftClick,
  OUT INT32    *OutWheelSteps
  )
{
  UINTN                         Idx;
  EFI_ABSOLUTE_POINTER_STATE    AbsState;
  EFI_SIMPLE_POINTER_STATE      RelState;
  BOOLEAN                       AnyMoved = FALSE;
  BOOLEAN                       CurDown;
  INT32                         Wheel = 0;

  *OutMoved      = FALSE;
  *OutLeftClick  = FALSE;
  *OutWheelSteps = 0;

  if (!mUi.HasMouse) {
    return;
  }

  if (mUi.UsbTablet.UsbIo != NULL) {
    EFI_TPL  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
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

      mUi.UsbBtnDown = ((Btns & 0x01) != 0);
    }
  }

  for (Idx = 0; Idx < mUi.AbsPtrCount; Idx++) {
    EFI_ABSOLUTE_POINTER_PROTOCOL  *Abs = mUi.AbsPtrs[Idx];
    if ((Abs == NULL) || EFI_ERROR (Abs->GetState (Abs, &AbsState))) {
      continue;
    }

    if (Abs->Mode != NULL) {
      INT64  MinX  = (INT64)Abs->Mode->AbsoluteMinX;
      INT64  MaxX  = (INT64)Abs->Mode->AbsoluteMaxX;
      INT64  MinY  = (INT64)Abs->Mode->AbsoluteMinY;
      INT64  MaxY  = (INT64)Abs->Mode->AbsoluteMaxY;
      INT64  SpanX = (MaxX > MinX) ? (MaxX - MinX) : 32767;
      INT64  SpanY = (MaxY > MinY) ? (MaxY - MinY) : 32767;
      INT32  NewX  = (INT32)((((INT64)AbsState.CurrentX - MinX) * (INT64)(mUi.Width - 1)) / SpanX);
      INT32  NewY  = (INT32)((((INT64)AbsState.CurrentY - MinY) * (INT64)(mUi.Height - 1)) / SpanY);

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

    mUi.AbsBtnDown = ((AbsState.ActiveButtons & EFI_ABSP_TouchActive) != 0);
  }

  for (Idx = 0; Idx < mUi.RelPtrCount; Idx++) {
    EFI_SIMPLE_POINTER_PROTOCOL  *Rel = mUi.RelPtrs[Idx];
    INT32                        ScaleX;
    INT32                        ScaleY;
    INT32                        Dx;
    INT32                        Dy;

    if ((Rel == NULL) || EFI_ERROR (Rel->GetState (Rel, &RelState))) {
      continue;
    }

    ScaleX = (Rel->Mode != NULL && Rel->Mode->ResolutionX > 8) ? (INT32)(Rel->Mode->ResolutionX / 8) : 1;
    ScaleY = (Rel->Mode != NULL && Rel->Mode->ResolutionY > 8) ? (INT32)(Rel->Mode->ResolutionY / 8) : 1;
    Dx     = RelState.RelativeMovementX / ScaleX;
    Dy     = RelState.RelativeMovementY / ScaleY;
    if ((Dx == 0) && (RelState.RelativeMovementX != 0)) {
      Dx = (RelState.RelativeMovementX > 0) ? 1 : -1;
    }

    if ((Dy == 0) && (RelState.RelativeMovementY != 0)) {
      Dy = (RelState.RelativeMovementY > 0) ? 1 : -1;
    }

    if ((Dx != 0) || (Dy != 0)) {
      INT32  NewX = mUi.MouseX + Dx;
      INT32  NewY = mUi.MouseY + Dy;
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

    if (RelState.RelativeMovementZ != 0) {
      Wheel += (RelState.RelativeMovementZ > 0) ? 3 : -3;
    }

    mUi.RelBtnDown = RelState.LeftButton ? TRUE : FALSE;
  }

  CurDown           = mUi.UsbBtnDown || mUi.AbsBtnDown || mUi.RelBtnDown;
  mUi.PrevMouseDown = mUi.MouseDown;
  mUi.MouseDown     = CurDown;
  if (mUi.PrevMouseDown && !mUi.MouseDown) {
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

  // Right borderless ghost buttons
  Bx = (INT32)mUi.Width - 12;

  Bw  = 50;
  Bx -= Bw;
  {
    BOOLEAN      QuitHover = IsHoveredRect (Bx, 7, Bw, 28, HIT_BTN_QUIT, NULL) ||
                             IsKbFocusTarget (HIT_BTN_QUIT, 0, NULL);
    CONST CHAR8  *QuitLbl  = "退出";
    INT32        Qw        = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, QuitLbl, AsciiStrLen (QuitLbl));
    INT32        Qx        = Bx + (Bw - Qw) / 2;
    if (Qx < Bx + 4) {
      Qx = Bx + 4;
    }

    if (QuitHover) {
      UiFillRoundedRectAA (Canvas, Bx, 7, Bw, 28, 6, Theme->BgCardErr);
    }

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, Qx, 13, QuitLbl, Bw - 6, QuitHover ? Theme->AccentRed : Theme->TextSecondary);
    RegisterHitRect (Bx, 7, Bw, 28, HIT_BTN_QUIT, NULL);
  }

  // Subtle vertical divider separating Exit from utility buttons
  UiFillRect (Canvas, Bx - 7, 13, 1, 16, Theme->Border);
  Bx -= 13;
  Bw  = 52;
  Bx -= Bw;
  DrawGhostButton (
    Canvas,
    Bx,
    7,
    Bw,
    28,
    mUi.DarkMode ? "浅色" : "深色",
    mUi.DarkMode,
    IsHoveredRect (Bx, 7, Bw, 28, HIT_THEME_TOGGLE, NULL),
    Theme
    );
  RegisterHitRect (Bx, 7, Bw, 28, HIT_THEME_TOGGLE, NULL);

  Bx -= 4;
  Bw  = 50;
  Bx -= Bw;
  DrawGhostButton (Canvas, Bx, 7, Bw, 28, "清空", FALSE, IsHoveredRect (Bx, 7, Bw, 28, HIT_BTN_CLEAR, NULL), Theme);
  RegisterHitRect (Bx, 7, Bw, 28, HIT_BTN_CLEAR, NULL);

  Bx -= 4;
  Bw  = 50;
  Bx -= Bw;
  DrawGhostButton (Canvas, Bx, 7, Bw, 28, "导出", FALSE, IsHoveredRect (Bx, 7, Bw, 28, HIT_BTN_EXPORT, NULL), Theme);
  RegisterHitRect (Bx, 7, Bw, 28, HIT_BTN_EXPORT, NULL);

  if (mUi.ScrollLinesFromBottom > 0) {
    Bx -= 6;
    Bw  = 72;
    Bx -= Bw;
    DrawGhostButton (Canvas, Bx, 7, Bw, 28, "回到底部", FALSE, IsHoveredRect (Bx, 7, Bw, 28, HIT_SCROLL_BOTTOM, NULL), Theme);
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
      UiFillCircleAA (Canvas, StatX + 4, 21, 3, DotCol);
      StatW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, mUi.StatusText, AsciiStrLen (mUi.StatusText));
      if (StatW > Avail - 14) {
        StatW = Avail - 14;
      }

      UiDrawText (
        Canvas,
        &mUi.FontPack,
        UI_FONT_REGULAR,
        StatX + 12,
        13,
        mUi.StatusText,
        StatW,
        mUi.IsBusy ? Theme->AccentAmber : Theme->TextMuted
        );
      StatX += 12 + StatW + 12;
      Avail  = RightLimitX - StatX;
    }

    if ((mUi.SearchQuery[0] != '\0') && (Avail > 70)) {
      CHAR8  SqBuf[80];
      INT32  SqW;
      AsciiSPrint (SqBuf, sizeof (SqBuf), "搜索: %a", mUi.SearchQuery);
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
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, SideW - 34, 14, "v2", 24, Theme->TextMuted);

  // "+ 新会话" CTA
  Y = 44;
  {
    BOOLEAN      Hover = IsHoveredRect (12, Y, InnerW, 34, HIT_BTN_NEW_SESSION, NULL);
    CONST CHAR8  *Lbl  = "+ 新会话";
    INT32        Lw    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, Lbl, AsciiStrLen (Lbl));
    UiFillRoundedRectAA (Canvas, 12, Y, InnerW, 34, 8, Hover ? Theme->BgHover : Theme->BgMain);
    UiDrawRoundedBorderAA (Canvas, 12, Y, InnerW, 34, 8, Hover ? Theme->BorderStrong : Theme->Border);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 12 + (InnerW - Lw) / 2, Y + 9, Lbl, InnerW - 12, Theme->TextPrimary);
    RegisterHitRect (12, Y, InnerW, 34, HIT_BTN_NEW_SESSION, NULL);
  }

  // Expandable: 原生工具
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
      "原生工具 (%u)",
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
      DrawGhostButton (Canvas, PrevX, Y, 22, 20, "<", FALSE, IsHoveredRect (PrevX, Y, 22, 20, HIT_TOOL_PREV_PAGE, NULL), Theme);
      RegisterHitRect (PrevX, Y, 22, 20, HIT_TOOL_PREV_PAGE, NULL);
      DrawGhostButton (Canvas, NextX, Y, 22, 20, ">", FALSE, IsHoveredRect (NextX, Y, 22, 20, HIT_TOOL_NEXT_PAGE, NULL), Theme);
      RegisterHitRect (NextX, Y, 22, 20, HIT_TOOL_NEXT_PAGE, NULL);
      Y += 24;
    }

    Y += 4;
  }

  // Expandable: 系统信息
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
      "系统信息",
      SideW - 46,
      Hover ? Theme->TextPrimary : Theme->TextSecondary
      );
    RegisterHitRect (10, Y, SideW - 20, 28, HIT_SIDEBAR_SYS_TOGGLE, NULL);
    Y += 30;
  }

  if (mUi.SidebarSysOpen && (Y + 98 <= FooterY - 12)) {
    AsciiSPrint (Line, sizeof (Line), "UEFI %a · %a", mUi.Telemetry.UefiVersion, mUi.Telemetry.FirmwareVendor);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 20, Y + 2, Line, SideW - 32, Theme->TextSecondary);
    Y += 19;

    AsciiSPrint (Line, sizeof (Line), "内存 %luMB · PCIe %u", mUi.Telemetry.TotalRamMb, (UINT32)mUi.Telemetry.PciDeviceCount);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 20, Y + 2, Line, SideW - 32, Theme->TextMuted);
    Y += 19;

    AsciiSPrint (Line, sizeof (Line), "网络: %a", mUi.Telemetry.LinkUp ? "已连接" : "未连接");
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

    AsciiSPrint (Line, sizeof (Line), "证书: %a", mUi.Telemetry.TlsCaStatus);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 20, Y + 2, Line, SideW - 32, Theme->TextMuted);
    Y += 22;
  }

  // Divider before saved sessions
  Y += 6;
  if (Y + 46 <= FooterY) {
    INT32    MgrW  = 34;
    INT32    MgrX  = SideW - 14 - MgrW;
    BOOLEAN  Hover;

    UiFillRect (Canvas, 14, Y, SideW - 28, 1, Theme->Border);
    Y += 10;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 16, Y, "历史会话", 100, Theme->TextMuted);
    Hover = IsHoveredRect (MgrX - 4, Y - 2, MgrW + 8, 20, HIT_BTN_RESUME_MODAL, NULL);
    if (Hover) {
      UiFillRoundedRectAA (Canvas, MgrX - 4, Y - 2, MgrW + 8, 20, 4, Theme->BgHover);
    }

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, MgrX, Y, "管理", MgrW + 4, Hover ? Theme->TextPrimary : Theme->TextMuted);
    RegisterHitRect (MgrX - 4, Y - 2, MgrW + 8, 20, HIT_BTN_RESUME_MODAL, NULL);
    Y += 24;

    if (mUi.SessionCount == 0) {
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 16, Y + 2, "暂无保存会话", SideW - 32, Theme->TextMuted);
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
          AsciiSPrint (TitleBuf, sizeof (TitleBuf), "会话 #%u", (UINT32)(Info->Slot + 1U));
        }

        if (IsActive || ItemHover) {
          AsciiSPrint (CntBuf, sizeof (CntBuf), "%u条", (UINT32)Info->MsgCount);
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

  // Clickable lightweight sidebar footer ("更多")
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
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 40, FooterY + 15, "更多", SideW - 76, FooterFg);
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
  STATIC CONST CHAR8  *Titles[3] = {
    "硬件体检",
    "查看 PCIe 与 ACPI",
    "分析启动项"
  };
  STATIC CONST CHAR8  *Descs[3] = {
    "CPU、内存与固件概览",
    "扫描设备拓扑与电源表",
    "检查 BootOrder 与磁盘分区"
  };
  STATIC CONST CHAR8  *Prompts[3] = {
    "请对当前主机进行一次全面硬件与固件状态体检",
    "请扫描当前系统的 PCIe 设备和 ACPI 表并做简要汇总",
    "请检查当前 UEFI 启动项顺序、磁盘分区和引导文件状态"
  };

  INT32        AvailH = BottomY - TopY;
  INT32        BlockH = 172;
  INT32        StartY = TopY + (AvailH - BlockH) / 2;
  INT32        CenterX = ColX + ColW / 2;
  CONST CHAR8  *Heading = "UEFI Native AI Agent";
  CONST CHAR8  *Sub     = "Pre-OS 硬件诊断 · 固件调试 · Lua 脚本引擎";
  INT32        HeadW;
  INT32        SubW;
  INT32        Gap    = 12;
  INT32        CardCount = (ColW < 450) ? 1 : 3;
  INT32        CardW;
  INT32        CardH  = 72;
  INT32        CardsY;
  INT32        Idx;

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

  CurY = AreaY + 10;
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
      CHAR8        LabelBuf[96];
      CONST CHAR8  *TitleDisp = (R->HeaderTitle != NULL) ? R->HeaderTitle : "";
      INT32        CopyBtnW   = R->IsCollapsed ? 0 : 44;
      INT32        TogHitW    = ColW - CopyBtnW;
      BOOLEAN      Hover      = IsHoveredRect (ColX, CurY + 2, TogHitW, UI_ROW_H - 4, HIT_CARD_TOGGLE, NULL);
      INT32        LblW;
      INT32        EndX;
      INT32        ChevW      = 18;

      if (Hover) {
        UiFillRoundedRectAA (Canvas, ColX, CurY + 2, TogHitW, UI_ROW_H - 4, 6, Theme->BgHover);
      }

      if (R->Role == MSG_REASONING) {
        AsciiSPrint (LabelBuf, sizeof (LabelBuf), "思考过程");
      } else if (R->Role == MSG_TOOL_CALL) {
        if (AgentAsciiStrniCmp (TitleDisp, "CALL ", 5) == 0) {
          TitleDisp += 5;
        }

        AsciiSPrint (LabelBuf, sizeof (LabelBuf), ">_ 调用 %a", (TitleDisp[0] != '\0') ? TitleDisp : "tool");
      } else {
        if (AgentAsciiStrniCmp (TitleDisp, "RESULT ", 7) == 0) {
          TitleDisp += 7;
        }

        AsciiSPrint (LabelBuf, sizeof (LabelBuf), ">_ %a 结果", (TitleDisp[0] != '\0') ? TitleDisp : "tool");
      }

      LblW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, LabelBuf, AsciiStrLen (LabelBuf));
      UiDrawText (
        Canvas,
        &mUi.FontPack,
        UI_FONT_REGULAR,
        ColX + 6,
        CurY + UI_ROW_TEXT_Y,
        LabelBuf,
        TogHitW - ChevW - 14,
        R->SearchMatch ? Theme->AccentAmber : (Hover ? Theme->TextSecondary : Theme->TextMuted)
        );
      EndX = ColX + 6 + LblW;

      if (R->IsCollapsed && (R->LineStart != NULL) && (R->LineLen > 0) && (ColX + TogHitW - EndX - ChevW > 60)) {
        INT32  PrevMax = ColX + TogHitW - EndX - ChevW - 22;
        INT32  DrawnEnd;
        UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, EndX, CurY + UI_ROW_TEXT_Y, "  ·  ", 24, Theme->TextMuted);
        DrawnEnd = UiDrawTextRange (Canvas, &mUi.FontPack, UI_FONT_REGULAR, EndX + 20, CurY + UI_ROW_TEXT_Y, R->LineStart, R->LineLen, PrevMax, Theme->TextMuted);
        EndX     = DrawnEnd;
      }

      if (EndX + ChevW < ColX + TogHitW) {
        DrawChevron (
          Canvas,
          EndX + 10,
          CurY + (UI_ROW_H / 2),
          R->IsCollapsed ? CHEVRON_DOWN : CHEVRON_UP,
          Hover ? Theme->TextSecondary : Theme->TextMuted
          );
      }

      RegisterHitRectParam (ColX, CurY + 2, TogHitW, UI_ROW_H - 4, HIT_CARD_TOGGLE, NULL, (INT32)R->MsgIdx);
      if (!R->IsCollapsed) {
        INT32    Cx      = ColX + ColW - 44;
        BOOLEAN  CpHover = IsHoveredRect (Cx, CurY + 2, 44, UI_ROW_H - 4, HIT_CARD_COPY, NULL);
        if (CpHover) {
          UiFillRoundedRectAA (Canvas, Cx, CurY + 2, 44, UI_ROW_H - 4, 4, Theme->BgHover);
        }

        UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, Cx + 6, CurY + UI_ROW_TEXT_Y, "复制", 36, CpHover ? Theme->TextPrimary : Theme->TextMuted);
        RegisterHitRectParam (Cx, CurY + 2, 44, UI_ROW_H - 4, HIT_CARD_COPY, NULL, (INT32)R->MsgIdx);
      }

      CurY += UI_ROW_H;
      continue;
    }

    if (R->Kind == ROW_MSG_FOOTER) {
      INT32        CpX     = ColX;
      BOOLEAN      CpHover = IsHoveredRect (CpX, CurY + 2, 42, UI_ROW_H - 4, HIT_CARD_COPY, NULL);
      CONST CHAR8  *Model  = (R->HeaderTitle != NULL) ? R->HeaderTitle : "";
      if (CpHover) {
        UiFillRoundedRectAA (Canvas, CpX, CurY + 2, 42, UI_ROW_H - 4, 4, Theme->BgHover);
      }

      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CpX + 4, CurY + UI_ROW_TEXT_Y, "复制", 36, CpHover ? Theme->TextPrimary : Theme->TextMuted);
      RegisterHitRectParam (CpX, CurY + 2, 42, UI_ROW_H - 4, HIT_CARD_COPY, NULL, (INT32)R->MsgIdx);

      if (Model[0] != '\0') {
        UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CpX + 52, CurY + UI_ROW_TEXT_Y, Model, ColW - 60, R->SearchMatch ? Theme->AccentAmber : Theme->TextMuted);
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
      INT32        BtnsLeftX  = CardX + CardW - 12 - 44 - (R->CanCollapse ? 48 : 0);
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

      BtnX   -= 44;
      CpHover = IsHoveredRect (BtnX, CurY + 2, 44, UI_ROW_H - 4, HIT_CARD_COPY, NULL);
      if (CpHover) {
        UiFillRoundedRectAA (Canvas, BtnX, CurY + 2, 44, UI_ROW_H - 4, 4, Theme->BgHover);
      }

      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, BtnX + 6, CurY + UI_ROW_TEXT_Y, "复制", 36, CpHover ? Theme->TextPrimary : Theme->TextMuted);
      RegisterHitRectParam (BtnX, CurY + 2, 44, UI_ROW_H - 4, HIT_CARD_COPY, NULL, (INT32)R->MsgIdx);

      if (R->CanCollapse) {
        CONST CHAR8  *TogLbl  = R->IsCollapsed ? "展开" : "折叠";
        BOOLEAN      TogHover;
        BtnX    -= 46;
        TogHover = IsHoveredRect (BtnX, CurY + 2, 44, UI_ROW_H - 4, HIT_CARD_TOGGLE, NULL);
        if (TogHover) {
          UiFillRoundedRectAA (Canvas, BtnX, CurY + 2, 44, UI_ROW_H - 4, 4, Theme->BgHover);
        }

        UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, BtnX + 6, CurY + UI_ROW_TEXT_Y, TogLbl, 36, TogHover ? Theme->TextPrimary : Theme->TextMuted);
        RegisterHitRectParam (BtnX, CurY + 2, 44, UI_ROW_H - 4, HIT_CARD_TOGGLE, NULL, (INT32)R->MsgIdx);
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

  // Soft outer halo + crisp floating rounded card
  UiFillRoundedRectAA (Canvas, CardX - 1, CardY - 1, CardW + 2, CardH + 2, 15, Theme->BgCanvas);
  UiFillRoundedRectAA (Canvas, CardX, CardY, CardW, CardH, 14, Theme->BgInput);
  UiDrawRoundedBorderAA (Canvas, CardX, CardY, CardW, CardH, 14, Theme->BorderStrong);

  // Input text row
  RegisterHitRect (CardX + 12, CardY + 6, CardW - 24, 38, HIT_INPUT_BOX, NULL);
  mUi.InputTextX = CardX + 16;

  if (mUi.CurrentInputLen == 0) {
    mUi.CurrentCursorPos = 0;
    mUi.InputViewOffset  = 0;
    UiDrawText (
      Canvas,
      &mUi.FontPack,
      UI_FONT_REGULAR,
      CardX + 16,
      CardY + 12,
      "发送消息，输入 / 调用指令（F2 切换拼音）...",
      CardW - 32,
      Theme->TextMuted
      );
    TextEndX = CardX + 16;
  } else {
    INT32  MaxTxtW = CardW - 32;

    if (mUi.CurrentCursorPos > mUi.CurrentInputLen) {
      mUi.CurrentCursorPos = mUi.CurrentInputLen;
    }

    if (mUi.InputViewOffset > mUi.CurrentInputLen) {
      mUi.InputViewOffset = mUi.CurrentInputLen;
    }

    while ((mUi.InputViewOffset > 0) && (((UINT8)mUi.CurrentInput[mUi.InputViewOffset] & 0xC0U) == 0x80U)) {
      mUi.InputViewOffset--;
    }

    if (mUi.CurrentCursorPos < mUi.InputViewOffset) {
      mUi.InputViewOffset = mUi.CurrentCursorPos;
    }

    while (mUi.InputViewOffset > 0) {
      UINTN  PrevOff = Utf8PrevCharPos (mUi.CurrentInput, mUi.InputViewOffset);
      if (UiMeasureTextRangePx (
            &mUi.FontPack,
            UI_FONT_REGULAR,
            mUi.CurrentInput + PrevOff,
            mUi.CurrentCursorPos - PrevOff
            ) > MaxTxtW)
      {
        break;
      }

      mUi.InputViewOffset = PrevOff;
    }

    while ((mUi.InputViewOffset < mUi.CurrentCursorPos) &&
           (UiMeasureTextRangePx (
              &mUi.FontPack,
              UI_FONT_REGULAR,
              mUi.CurrentInput + mUi.InputViewOffset,
              mUi.CurrentCursorPos - mUi.InputViewOffset
              ) > MaxTxtW))
    {
      mUi.InputViewOffset = Utf8NextCharPos (mUi.CurrentInput, mUi.CurrentInputLen, mUi.InputViewOffset);
    }

    VisibleText = mUi.CurrentInput + mUi.InputViewOffset;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CardX + 16, CardY + 12, VisibleText, MaxTxtW, Theme->TextPrimary);
    TextEndX = CardX + 16 + UiMeasureTextRangePx (
                             &mUi.FontPack,
                             UI_FONT_REGULAR,
                             mUi.CurrentInput + mUi.InputViewOffset,
                             mUi.CurrentCursorPos - mUi.InputViewOffset
                             );
  }

  if ((!mUi.IsBusy) && (!mUi.KbFocus.Active) && (TextEndX <= CardX + CardW - 18)) {
    UiFillRect (Canvas, TextEndX + 1, CardY + 11, 2, 18, Theme->Primary);
  }

  // Bottom-left: Execution policy pill (+ optional read-only pill)
  {
    CONST CHAR8  *PolLbl = mUi.AutoApprove ? "直接执行" : "询问确认";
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
      INT32    RoX     = PolX + PolW + 8;
      INT32    RoW     = 48;
      BOOLEAN  RoHover = IsHoveredRect (RoX, CtrlY, RoW, 26, HIT_RO_TOGGLE, NULL);
      UiFillRoundedRectAA (Canvas, RoX, CtrlY, RoW, 26, 13, RoHover ? Theme->BgHover : Theme->BgPill);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, RoX + 10, CtrlY + 5, "只读", RoW - 12, Theme->TextSecondary);
      RegisterHitRect (RoX, CtrlY, RoW, 26, HIT_RO_TOGGLE, NULL);
    }
  }

  // Bottom-right: Circular Send (↑) / Stop (■) button + Model picker pill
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
      // Upward arrow ↑ drawn cleanly in pixels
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
  INT32  CandX;
  UINTN  Idx;
  BOOLEAN HasPrev;
  BOOLEAN HasNext;

  if (!mUi.Ime.Enabled || (mUi.Ime.PreeditLen == 0)) {
    return;
  }

  GetMainColumnBounds (&PopX, &PopW);
  CompY = (INT32)mUi.Height - UI_STATUS_H - UI_COMPOSER_H + 6;
  PopH  = 66;
  PopY  = CompY - PopH - 8;

  UiFillRoundedRectAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BgMain);
  UiDrawRoundedBorderAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BorderStrong);

  (VOID)CompX;
  (VOID)CompW;

  Row1Y = PopY + 7;
  Row2Y = PopY + 34;

  // Row 1: Preedit pill + shortcut hint + page buttons
  BadgeW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_BOLD, mUi.Ime.Preedit, mUi.Ime.PreeditLen) + 18;
  if (BadgeW < 44) {
    BadgeW = 44;
  }

  UiFillRoundedRectAA (Canvas, PopX + 10, Row1Y, BadgeW, 22, 6, Theme->Primary);
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + 19, Row1Y + 3, mUi.Ime.Preedit, BadgeW - 12, Theme->PrimaryText);

  UiDrawText (
    Canvas,
    &mUi.FontPack,
    UI_FONT_REGULAR,
    PopX + 18 + BadgeW,
    Row1Y + 3,
    "1-9 选词 · Space 首选 · -/= 翻页 · Enter 英文",
    PopW - BadgeW - 110,
    Theme->TextMuted
    );

  HasPrev = (mUi.Ime.PageStart > 0);
  HasNext = (mUi.Ime.PageStart + UI_IME_PAGE_SIZE < mUi.Ime.CandCount);

  NextX = PopX + PopW - 36;
  PrevX = NextX - 30;

  UiDrawButton (
    Canvas,
    &mUi.FontPack,
    PrevX,
    Row1Y,
    26,
    22,
    "<",
    FALSE,
    FALSE,
    HasPrev && IsHoveredRect (PrevX, Row1Y, 26, 22, HIT_IME_PREV_PAGE, NULL),
    Theme
    );
  if (HasPrev) {
    RegisterHitRect (PrevX, Row1Y, 26, 22, HIT_IME_PREV_PAGE, NULL);
  }

  UiDrawButton (
    Canvas,
    &mUi.FontPack,
    NextX,
    Row1Y,
    26,
    22,
    ">",
    FALSE,
    FALSE,
    HasNext && IsHoveredRect (NextX, Row1Y, 26, 22, HIT_IME_NEXT_PAGE, NULL),
    Theme
    );
  if (HasNext) {
    RegisterHitRect (NextX, Row1Y, 26, 22, HIT_IME_NEXT_PAGE, NULL);
  }

  // Row 2: Clickable candidate chips (up to 9 per page)
  CandX = PopX + 10;
  if (mUi.Ime.CandCount == 0) {
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, CandX, Row2Y + 4, "(无匹配词条，按 Enter 输入英文或 Backspace 修改)", PopW - 20, Theme->TextMuted);
    return;
  }

  for (Idx = 0; Idx < UI_IME_PAGE_SIZE; Idx++) {
    UINTN                          CandIdx = mUi.Ime.PageStart + Idx;
    CHAR8                          Label[48];
    INT32                          Lw;
    INT32                          Cw;
    BOOLEAN                        IsFirst;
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
    if (CandX + Cw > PopX + PopW - 10) {
      break;
    }

    IsFirst = (Idx == 0);
    Hover   = IsHoveredRect (CandX, Row2Y, Cw, 24, HIT_IME_CANDIDATE, NULL);
    Bg      = Hover ? Theme->PrimaryHover : (IsFirst ? Theme->BgHover : Theme->BgCanvas);
    Bdr     = (Hover || IsFirst) ? Theme->Primary : Theme->Border;
    Fg      = Hover ? Theme->PrimaryText : (IsFirst ? Theme->Primary : Theme->TextPrimary);

    UiFillRoundedRectAA (Canvas, CandX, Row2Y, Cw, 24, 6, Bg);
    UiDrawRoundedBorderAA (Canvas, CandX, Row2Y, Cw, 24, 6, Bdr);
    UiDrawText (Canvas, &mUi.FontPack, IsFirst ? UI_FONT_BOLD : UI_FONT_REGULAR, CandX + 8, Row2Y + 4, Label, Cw - 10, Fg);
    RegisterHitRectParam (CandX, Row2Y, Cw, 24, HIT_IME_CANDIDATE, NULL, (INT32)CandIdx);
    CandX += Cw + 6;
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

  AsciiSPrint (HdrText, sizeof (HdrText), "指令列表 (%u 项) · ↑↓选择 · Enter/点击执行 · Tab补全 · Esc关闭", (UINT32)Count);
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 12, PopY + 5, HdrText, PopW - 84, Theme->TextMuted);

  if (Count > UI_SLASH_VISIBLE_ROWS) {
    BOOLEAN  HasPrev = (mUi.SlashPopupScroll > 0);
    BOOLEAN  HasNext = (mUi.SlashPopupScroll + UI_SLASH_VISIBLE_ROWS < Count);
    INT32    NextX   = PopX + PopW - 34;
    INT32    PrevX   = NextX - 28;

    UiDrawButton (
      Canvas,
      &mUi.FontPack,
      PrevX,
      PopY + 3,
      24,
      20,
      "<",
      FALSE,
      FALSE,
      HasPrev && IsHoveredRect (PrevX, PopY + 3, 24, 20, HIT_SLASH_PREV, NULL),
      Theme
      );
    if (HasPrev) {
      RegisterHitRect (PrevX, PopY + 3, 24, 20, HIT_SLASH_PREV, NULL);
    }

    UiDrawButton (
      Canvas,
      &mUi.FontPack,
      NextX,
      PopY + 3,
      24,
      20,
      ">",
      FALSE,
      FALSE,
      HasNext && IsHoveredRect (NextX, PopY + 3, 24, 20, HIT_SLASH_NEXT, NULL),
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
  INT32  BarY = (INT32)mUi.Height - UI_STATUS_H;
  CHAR8  LeftBuf[192];
  CHAR8  RightBuf[96];
  INT32  RightW;

  UiFillRect (Canvas, 0, BarY, (INT32)mUi.Width, UI_STATUS_H, Theme->BgSidebar);
  UiFillRect (Canvas, 0, BarY, (INT32)mUi.Width, 1, Theme->Border);

  UiFillCircleAA (Canvas, 16, BarY + 13, 4, mUi.IsBusy ? Theme->AccentAmber : Theme->AccentGreen);
  AsciiSPrint (
    LeftBuf,
    sizeof (LeftBuf),
    "%a | GOP %ux%u | %a | ",
    mUi.IsBusy ? "处理中" : "就绪",
    mUi.Width,
    mUi.Height,
    mUi.HasMouse ? "鼠标已就绪" : "仅键盘模式"
    );
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, 26, BarY + 5, LeftBuf, (INT32)mUi.Width - 420, Theme->TextMuted);
  {
    CONST CHAR8  *ImeLbl = mUi.Ime.Enabled ? "拼音:中文" : "输入:EN";
    INT32        PrefixW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, LeftBuf, AsciiStrLen (LeftBuf));
    INT32        ImeX    = 26 + PrefixW;
    INT32        ImeW    = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, ImeLbl, AsciiStrLen (ImeLbl));
    BOOLEAN      Hover   = IsHoveredRect (ImeX - 4, BarY + 2, ImeW + 8, UI_STATUS_H - 4, HIT_IME_TOGGLE, NULL);

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, ImeX, BarY + 5, ImeLbl, ImeW + 8, Hover ? Theme->Primary : Theme->TextMuted);
    RegisterHitRect (ImeX - 4, BarY + 2, ImeW + 8, UI_STATUS_H - 4, HIT_IME_TOGGLE, NULL);
  }

  AsciiSPrint (RightBuf, sizeof (RightBuf), "Tab 切换 · F2 拼音 · PgUp/PgDn 滚屏 · ESC 取消");
  RightW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, RightBuf, AsciiStrLen (RightBuf));
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, (INT32)mUi.Width - RightW - 14, BarY + 5, RightBuf, RightW + 8, Theme->TextMuted);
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
BOOLEAN
ConfigureVirtualCanvas (
  VOID
  )
{
  UINT32  PhysW = mUi.PhysWidth;
  UINT32  PhysH = mUi.PhysHeight;
  UINT32  GopAr1000;
  UINT32  ArDiff;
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

  if ((mUi.ScaleOverridePct >= 100U) && (mUi.ScaleOverridePct <= 250U)) {
    ScalePct = mUi.ScaleOverridePct;
  } else if ((PhysW >= 2560U) || (PhysH >= 1500U)) {
    ScalePct = 200U;
  } else if ((PhysW > 2048U) || (PhysH > 1300U)) {
    ScalePct = 150U;
  } else {
    ScalePct = 100U;
  }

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
  MinVirtH = (PhysH >= 600U) ? 600U : PhysH;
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
    } else {
      if (mUi.MouseX >= (INT32)VirtW) {
        mUi.MouseX = (INT32)VirtW - 1;
      }

      if (mUi.MouseY >= (INT32)VirtH) {
        mUi.MouseY = (INT32)VirtH - 1;
      }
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
    mUi.ModeOverride       = Config->DisplayMode;
    mUi.AspectOverride1000 = Config->DisplayAspect1000;
    mUi.ScaleOverridePct   = Config->DisplayScalePct;
  }

  mUi.DarkMode   = FALSE; // Light theme by default
  mUi.HoveredIdx = -1;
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
  if (mUi.UseGop && !mUi.HasMouse) {
    InitPointers ();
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

    // Row 0: 模型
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

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 16, CurY + 11, "模型", 64, Theme->TextPrimary);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + PopW - 28 - ModelValW, CurY + 11, mUi.Config.Model, ModelValW + 2, Theme->TextMuted);
    DrawChevron (Canvas, PopX + PopW - 18, CurY + RowH / 2, CHEVRON_RIGHT, Theme->TextMuted);
    RegisterHitRect (PopX + 6, CurY, PopW - 12, RowH, HIT_MODEL_MENU_MODELS, NULL);

    // Row 1: 推理等级
    CurY += RowH;
    if (Row1Hover || (!Row0Hover && (mUi.ModelPopupSel == 1))) {
      UiFillRoundedRectAA (Canvas, PopX + 6, CurY, PopW - 12, RowH, 8, Theme->BgHover);
    }

    ReasonValW = UiMeasureTextRangePx (&mUi.FontPack, UI_FONT_REGULAR, ReasonLbl, AsciiStrLen (ReasonLbl));
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 16, CurY + 11, "推理等级", 88, Theme->TextPrimary);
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
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + 28, PopY + 8, "推理等级", PopW - 44, Theme->TextPrimary);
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

    // Header bar with "< 返回" button
    UiFillRect (Canvas, PopX + 1, PopY + HdrH, PopW - 2, 1, Theme->Border);
    BackHover = IsHoveredRect (PopX + 6, PopY + 6, 56, 22, HIT_MODEL_BACK, NULL);
    if (BackHover) {
      UiFillRoundedRectAA (Canvas, PopX + 6, PopY + 6, 56, 22, 6, Theme->BgHover);
    }

    DrawChevron (Canvas, PopX + 16, PopY + 17, CHEVRON_LEFT, BackHover ? Theme->TextPrimary : Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 24, PopY + 9, "返回", 34, BackHover ? Theme->TextPrimary : Theme->TextSecondary);
    RegisterHitRectParam (PopX + 6, PopY + 6, 56, 22, HIT_MODEL_BACK, NULL, 0);

    AsciiSPrint (
      TitleBuf,
      sizeof (TitleBuf),
      "选择模型 (%u/%u 页 · %u 个)",
      (UINT32)(mUi.ModelPopupPage + 1),
      (UINT32)PageCnt,
      (UINT32)Total
      );
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + 68, PopY + 9, TitleBuf, PopW - 150, Theme->TextPrimary);

    NextX = PopX + PopW - 34;
    PrevX = NextX - 30;
    UiDrawButton (
      Canvas,
      &mUi.FontPack,
      PrevX,
      PopY + 6,
      26,
      22,
      "<",
      FALSE,
      FALSE,
      (mUi.ModelPopupPage > 0) && IsHoveredRect (PrevX, PopY + 6, 26, 22, HIT_MODEL_PREV, NULL),
      Theme
      );
    if (mUi.ModelPopupPage > 0) {
      RegisterHitRect (PrevX, PopY + 6, 26, 22, HIT_MODEL_PREV, NULL);
    }

    UiDrawButton (
      Canvas,
      &mUi.FontPack,
      NextX,
      PopY + 6,
      26,
      22,
      ">",
      FALSE,
      FALSE,
      (mUi.ModelPopupPage + 1 < PageCnt) && IsHoveredRect (NextX, PopY + 6, 26, 22, HIT_MODEL_NEXT, NULL),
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
      AsciiSPrint (Tag, sizeof (Tag), "%a · %a", P->Provider, (AgentAsciiStrniCmp (P->ApiUrl, "http://", 7) == 0) ? "HTTP" : "HTTPS");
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

VOID
AgentUiUpdateConfig (
  IN CONST AGENT_CONFIG  *Config
  )
{
  if (Config != NULL) {
    CopyMem (&mUi.Config, Config, sizeof (AGENT_CONFIG));
    mUi.Config.AutoApprove = mUi.AutoApprove;
    mUi.ModelPopupOpen     = FALSE;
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
  AgentUiRender ();
}

STATIC
VOID
RenderBrandMenuPopup (
  IN OUT UI_CANVAS       *Canvas,
  IN     CONST UI_THEME  *Theme
  )
{
  INT32    SideW;
  INT32    H;
  INT32    FooterY;
  INT32    PopX;
  INT32    PopY;
  INT32    PopW;
  INT32    PopH;
  INT32    RowH = 34;
  BOOLEAN  HelpHover;
  BOOLEAN  AboutHover;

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

  PopH = RowH * 2 + 16;
  PopX = 8;
  PopY = FooterY - PopH - 6;
  if (PopY < 8) {
    PopY = 8;
  }

  UiFillRoundedRectAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BgMain);
  UiDrawRoundedBorderAA (Canvas, PopX, PopY, PopW, PopH, 10, Theme->BorderStrong);

  // Item 1: 帮助
  HelpHover  = IsHoveredRect (PopX + 6, PopY + 8, PopW - 12, RowH, HIT_BRAND_HELP, NULL);
  AboutHover = IsHoveredRect (PopX + 6, PopY + 8 + RowH, PopW - 12, RowH, HIT_BRAND_ABOUT, NULL);
  if (HelpHover || (!AboutHover && (mUi.BrandMenuSel == 0))) {
    UiFillRoundedRectAA (Canvas, PopX + 6, PopY + 8, PopW - 12, RowH, 7, Theme->BgHover);
  }

  UiDrawRoundedBorderAA (Canvas, PopX + 16, PopY + 8 + RowH / 2 - 8, 17, 17, 8, Theme->TextSecondary);
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + 21, PopY + 17, "?", 12, Theme->TextPrimary);
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 40, PopY + 17, "帮助", PopW - 56, Theme->TextPrimary);
  RegisterHitRect (PopX + 6, PopY + 8, PopW - 12, RowH, HIT_BRAND_HELP, NULL);

  // Item 2: 关于
  if (AboutHover || (!HelpHover && (mUi.BrandMenuSel == 1))) {
    UiFillRoundedRectAA (Canvas, PopX + 6, PopY + 8 + RowH, PopW - 12, RowH, 7, Theme->BgHover);
  }

  UiDrawRoundedBorderAA (Canvas, PopX + 16, PopY + 8 + RowH + RowH / 2 - 8, 17, 17, 8, Theme->TextSecondary);
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, PopX + 22, PopY + 17 + RowH, "i", 12, Theme->TextPrimary);
  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, PopX + 40, PopY + 17 + RowH, "关于", PopW - 56, Theme->TextPrimary);
  RegisterHitRect (PopX + 6, PopY + 8 + RowH, PopW - 12, RowH, HIT_BRAND_ABOUT, NULL);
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
    (mUi.InfoModalKind == UI_INFO_MODAL_HELP) ? "帮助与使用指南" : "关于 UEFI Agent",
    DlgW - 110,
    Theme->TextPrimary
    );

  CloseX     = DlgX + DlgW - 68;
  CloseY     = DlgY + 10;
  CloseHover = IsHoveredRect (CloseX, CloseY, 52, 26, HIT_MODAL_CLOSE, NULL);
  UiDrawButton (Canvas, &mUi.FontPack, CloseX, CloseY, 52, 26, "关闭", FALSE, FALSE, CloseHover, Theme);
  RegisterHitRect (CloseX, CloseY, 52, 26, HIT_MODAL_CLOSE, NULL);

  Y = DlgY + 60;
  if (mUi.InfoModalKind == UI_INFO_MODAL_HELP) {
    STATIC CONST struct {
      CONST CHAR8  *Cmd;
      CONST CHAR8  *Desc;
    } mHelpRows[] = {
      { "/new  /resume  /save  /compact", "新建、恢复、保存与压缩会话" },
      { "/model  /models  /config  /status", "切换模型与查看运行状态" },
      { "/reasoning [off|low|medium|high]", "设置模型推理等级" },
      { "/lua <代码>  /luafile <路径>", "执行内嵌 Lua 5.4.7 脚本" },
      { "/run <工具> [JSON]  /tools", "直接调用原生 UEFI/硬件工具" },
      { "/policy  /audit  /rollback  /ro", "策略(lua_ro)、审计、回滚与只读" },
      { "/net  /reconnect  /testapi  /export", "网络诊断、接口测试与导出对话" }
    };

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 20, Y, "基本操作", DlgW - 40, Theme->TextPrimary);
    Y += 24;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "· 直接输入问题发起诊断；输入 / 弹出指令菜单", DlgW - 40, Theme->TextSecondary);
    Y += 21;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "· F2 / Ctrl+Space 切换中英文拼音；PgUp/PgDn 或滚轮翻页", DlgW - 40, Theme->TextSecondary);
    Y += 21;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "· Tab / Shift+Tab 切换界面控件，Enter/Space 确认，ESC 返回输入", DlgW - 40, Theme->TextSecondary);
    Y += 21;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "· AI 响应中按 ESC 或点红色停止按钮可立即中断", DlgW - 40, Theme->TextSecondary);
    Y += 30;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 20, Y, "常用指令", DlgW - 40, Theme->TextPrimary);
    Y += 24;
    for (Idx = 0; Idx < (sizeof (mHelpRows) / sizeof (mHelpRows[0])); Idx++) {
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, DlgX + 20, Y, mHelpRows[Idx].Cmd, 316, Theme->TextPrimary);
      UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 340, Y, mHelpRows[Idx].Desc, DlgW - 358, Theme->TextSecondary);
      Y += 23;
    }

    Y += 10;
    UiFillRect (Canvas, DlgX + 20, Y, DlgW - 40, 1, Theme->Border);
    Y += 14;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 20, Y, "Lua 5.4.7 原生接口与安全", DlgW - 40, Theme->TextPrimary);
    Y += 24;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "内置模块: uefi / mem / hw / fs / disk / efi / gop（零 Shell 依赖）", DlgW - 40, Theme->TextSecondary);
    Y += 21;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "写操作与镜像执行默认需确认，审计日志位于 \\EFI\\AiAgent\\audit.log", DlgW - 40, Theme->TextSecondary);
  } else {
    INT32  ValX = DlgX + 108;

    UiFillRoundedRectAA (Canvas, DlgX + 20, Y + 2, 26, 26, 7, Theme->TextPrimary);
    UiFillCircleAA (Canvas, DlgX + 33, Y + 15, 5, Theme->BgMain);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 56, Y + 7, "UEFI Native AI Agent  v2.0", DlgW - 76, Theme->TextPrimary);
    Y += 38;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "Pre-OS 固件级原生 AI 硬件诊断与运维助手", DlgW - 40, Theme->TextSecondary);
    Y += 20;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "GOP 抗锯齿界面 · HTTPS/TLS · 原生 UEFI 工具集 · 内嵌 Lua 5.4.7", DlgW - 40, Theme->TextMuted);
    Y += 28;

    UiFillRect (Canvas, DlgX + 20, Y, DlgW - 40, 1, Theme->Border);
    Y += 16;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "作者", 80, Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, ValX, Y, "bin", DlgW - 128, Theme->TextPrimary);
    Y += 24;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "公众号", 80, Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_BOLD, ValX, Y, "UEFI那点事", DlgW - 128, Theme->TextPrimary);
    Y += 24;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "博客", 80, Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_MONO, ValX, Y, "https://ay123.net", DlgW - 128, Theme->Primary);
    Y += 24;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "版权信息", 80, Theme->TextMuted);
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, ValX, Y, "Copyright (c) 2026 bin. All rights reserved.", DlgW - 128, Theme->TextSecondary);
    Y += 24;

    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "运行环境", 80, Theme->TextMuted);
    AsciiSPrint (
      Line,
      sizeof (Line),
      "UEFI %a · Lua 5.4.7 · %u 工具 · %ux%u",
      mUi.Telemetry.UefiVersion,
      (UINT32)AgentToolsCount (),
      mUi.Width,
      mUi.Height
      );
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, ValX, Y, Line, DlgW - 128, Theme->TextSecondary);
    Y += 30;

    UiFillRect (Canvas, DlgX + 20, Y, DlgW - 40, 1, Theme->Border);
    Y += 12;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "基于 EDK II 与 Lua 5.4.7 构建。底层内存/硬件/NVRAM/磁盘", DlgW - 40, Theme->TextMuted);
    Y += 19;
    UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, Y, "写入存在风险，请在执行前仔细确认操作参数。", DlgW - 40, Theme->TextMuted);
  }

  UiDrawText (Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 20, DlgY + DlgH - 28, "按 ESC 或点击空白处关闭", DlgW - 40, Theme->TextMuted);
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
  RenderBrandMenuPopup (&Canvas, Theme);
  RenderInfoModal (&Canvas, Theme);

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
        AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "Stopping...");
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
          InputInsertBytesAtCursor (Clip, Len);
          AsciiSPrint (mUi.StatusText, sizeof (mUi.StatusText), "Copied to input");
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
      mUi.ModelPopupOpen = FALSE;
      mUi.BrandMenuSel   = 0;
      mUi.KbFocus.Active = FALSE;
    }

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
  } else if (Hr->Action == HIT_MODEL_PICKER) {
    mUi.ModelPopupOpen = !mUi.ModelPopupOpen;
    if (mUi.ModelPopupOpen) {
      mUi.BrandMenuOpen  = FALSE;
      mUi.ModelPopupView = MODEL_POPUP_ROOT;
      mUi.ModelPopupSel  = 0;
      mUi.ModelPopupPage = mUi.Config.ActiveModelIdx / UI_MODEL_PAGE_SIZE;
      mUi.KbFocus.Active = FALSE;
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
  } else if (Hr->Action == HIT_IME_TOGGLE) {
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
  InputReset ();
  UiImeResetPreedit (&mUi.Ime);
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
      BOOLEAN  Moved = FALSE;
      BOOLEAN  Clicked = FALSE;
      INT32    Wheel = 0;
      PollPointers (&Moved, &Clicked, &Wheel);

      if (Wheel != 0) {
        if (mUi.ModelPopupOpen) {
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
              (mUi.HitRects[HitIdx].Action != HIT_BRAND_HELP) &&
              (mUi.HitRects[HitIdx].Action != HIT_BRAND_ABOUT))))
        {
          mUi.BrandMenuOpen = FALSE;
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

    // F2 or Ctrl+Space toggles English / Chinese Pinyin IME
    if ((Key.ScanCode == SCAN_F2) ||
        ((Key.UnicodeChar == L' ') &&
         ((KeyData.KeyState.KeyShiftState & EFI_SHIFT_STATE_VALID) != 0) &&
         ((KeyData.KeyState.KeyShiftState & (EFI_LEFT_CONTROL_PRESSED | EFI_RIGHT_CONTROL_PRESSED)) != 0)))
    {
      if (mUi.UseGop) {
        UiImeToggle (&mUi.Ime);
        AgentUiRender ();
      }

      continue;
    }

    // Keyboard navigation inside the sidebar "更多" menu
    if (mUi.BrandMenuOpen) {
      if (Key.ScanCode == SCAN_ESC) {
        mUi.BrandMenuOpen = FALSE;
        AgentUiRender ();
      } else if ((Key.ScanCode == SCAN_UP) || (Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'\t')) {
        mUi.BrandMenuSel = (mUi.BrandMenuSel == 0) ? 1U : 0U;
        AgentUiRender ();
      } else if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n') || (Key.UnicodeChar == L' ')) {
        UI_HIT_RECT  Synth;
        ZeroMem (&Synth, sizeof (Synth));
        Synth.Action = (mUi.BrandMenuSel == 0) ? HIT_BRAND_HELP : HIT_BRAND_ABOUT;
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

    // Tab / Shift+Tab focus cycling (keep slash completion when typing "/" in input box)
    if (mUi.UseGop && (Key.UnicodeChar == L'\t')) {
      BOOLEAN  IsShiftTab = ((KeyData.KeyState.KeyShiftState & EFI_SHIFT_STATE_VALID) != 0) &&
                            ((KeyData.KeyState.KeyShiftState & (EFI_LEFT_SHIFT_PRESSED | EFI_RIGHT_SHIFT_PRESSED)) != 0);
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

    // Active Chinese Pinyin IME interception (bypass when typing slash commands)
    if (mUi.UseGop && mUi.Ime.Enabled && (mUi.CurrentInput[0] != '/')) {
      if ((Key.UnicodeChar >= L'a') && (Key.UnicodeChar <= L'z')) {
        if (UiImePushChar (&mUi.Ime, (CHAR8)Key.UnicodeChar)) {
          AgentUiRender ();
          continue;
        }
      }

      if (mUi.Ime.PreeditLen > 0) {
        if ((Key.UnicodeChar >= L'1') && (Key.UnicodeChar <= L'9')) {
          UINTN  Idx = mUi.Ime.PageStart + (UINTN)(Key.UnicodeChar - L'1');
          if (Idx < mUi.Ime.CandCount) {
            UiImeCommitCandidate (&mUi.Ime, Idx, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
            AgentUiRender ();
          }

          continue;
        }

        if (Key.UnicodeChar == L' ') {
          if (mUi.Ime.CandCount > mUi.Ime.PageStart) {
            UiImeCommitCandidate (&mUi.Ime, mUi.Ime.PageStart, mUi.CurrentInput, &mUi.CurrentInputLen, &mUi.CurrentCursorPos, sizeof (mUi.CurrentInput));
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

        if ((Key.UnicodeChar == L'-') || (Key.UnicodeChar == L',') || (Key.UnicodeChar == L'[') || (Key.ScanCode == SCAN_LEFT)) {
          UiImePagePrev (&mUi.Ime);
          AgentUiRender ();
          continue;
        }

        if ((Key.UnicodeChar == L'=') || (Key.UnicodeChar == L'.') || (Key.UnicodeChar == L']') || (Key.ScanCode == SCAN_RIGHT)) {
          UiImePageNext (&mUi.Ime);
          AgentUiRender ();
          continue;
        }
      } else if ((Key.UnicodeChar >= 0x20) && (Key.UnicodeChar <= 0x7E)) {
        CONST CHAR8  *ZhPunct = UiImeMapChinesePunct ((CHAR8)Key.UnicodeChar);
        if (ZhPunct != NULL) {
          UINTN  PLen = AsciiStrLen (ZhPunct);
          if (InputInsertBytesAtCursor (ZhPunct, PLen)) {
            AgentUiRender ();
          }

          continue;
        }
      }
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
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 18, DlgY + 13, "安全确认 (SAFETY GATE)", DlgW - 36, Theme->TextPrimary);

    AsciiSPrint (Line, sizeof (Line), "工具 : %a", (ToolName != NULL) ? ToolName : "");
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 18, DlgY + 54, Line, DlgW - 36, Theme->TextPrimary);

    AsciiSPrint (Line, sizeof (Line), "级别 : %a", (SafetyLabel != NULL) ? SafetyLabel : "");
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 18, DlgY + 78, Line, DlgW - 36, Theme->AccentRed);

    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, DlgX + 18, DlgY + 104, "参数 :", DlgW - 36, Theme->TextMuted);
    UiFillRoundedRectAA (&Canvas, DlgX + 18, DlgY + 126, DlgW - 36, 32, 6, Theme->BgCode);
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_MONO, DlgX + 26, DlgY + 134, (DetailText != NULL) ? DetailText : "{}", DlgW - 52, Theme->TextPrimary);

    BtnY   = DlgY + DlgH - 48;
    BtnOkX = DlgX + 18;
    BtnNoX = BtnOkX + BtnW + 14;

    UiFillRoundedRectAA (&Canvas, BtnOkX, BtnY, BtnW, BtnH, 8, Theme->Primary);
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_BOLD, BtnOkX + 34, BtnY + 9, "[Y] 批准执行", BtnW - 16, Theme->PrimaryText);

    UiFillRoundedRectAA (&Canvas, BtnNoX, BtnY, BtnW, BtnH, 8, Theme->BgPill);
    UiDrawRoundedBorderAA (&Canvas, BtnNoX, BtnY, BtnW, BtnH, 8, Theme->BorderStrong);
    UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, BtnNoX + 26, BtnY + 9, "[N / ESC] 拒绝", BtnW - 16, Theme->TextPrimary);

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
      INT32    Wheel = 0;
      PollPointers (&Moved, &Clicked, &Wheel);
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
  IN INT32                          BtnCancelX,
  IN INT32                          BtnCancelW,
  IN INT32                          BtnY,
  IN INT32                          BtnH
  )
{
  UI_CANVAS  Canvas;
  UINTN      Idx;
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
  UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_BOLD, DlgX + 18, DlgY + 14, "恢复历史会话 (RESUME SESSION)", DlgW - 36, Theme->TextPrimary);

  CardX   = DlgX + 18;
  CardW   = DlgW - 36;
  ListTop = DlgY + 54;

  for (Idx = 0; Idx < SlotCount; Idx++) {
    INT32                         CardY      = ListTop + (INT32)Idx * (RowH + RowGap);
    BOOLEAN                       IsSelected = (Idx == SelectedIdx);
    CONST AGENT_SESSION_SLOT_INFO *Info      = &Slots[Idx];
    CHAR8                         Tag[40];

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
      AsciiSPrint (Tag, sizeof (Tag), " [最新/当前]");
    } else if (Idx == DefaultIdx) {
      AsciiSPrint (Tag, sizeof (Tag), " [最新]");
    } else if (Info->Slot == ActiveSlot) {
      AsciiSPrint (Tag, sizeof (Tag), " [当前]");
    }

    AsciiSPrint (
      Line,
      sizeof (Line),
      "%a[#%u]%a %a",
      IsSelected ? "> " : "  ",
      (UINT32)(Info->Slot + 1U),
      Tag,
      (Info->Title[0] != '\0') ? Info->Title : "(session)"
      );
    UiDrawText (
      &Canvas,
      &mUi.FontPack,
      UI_FONT_BOLD,
      CardX + 12,
      CardY + 10,
      Line,
      CardW - 24,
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
    "↑↓ 选择会话 | Enter / 点击恢复 | Del 删除 | ESC 取消",
    DlgW - 36,
    Theme->TextMuted
    );

  UiFillRoundedRectAA (&Canvas, BtnOkX, BtnY, BtnOkW, BtnH, 8, Theme->Primary);
  UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_BOLD, BtnOkX + 20, BtnY + 9, "[Enter] 恢复会话", BtnOkW - 16, Theme->PrimaryText);

  UiFillRoundedRectAA (&Canvas, BtnDelX, BtnY, BtnDelW, BtnH, 8, Theme->BgPill);
  UiDrawRoundedBorderAA (&Canvas, BtnDelX, BtnY, BtnDelW, BtnH, 8, Theme->BorderStrong);
  UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, BtnDelX + 22, BtnY + 9, "[Del] 删除", BtnDelW - 16, Theme->AccentRed);

  UiFillRoundedRectAA (&Canvas, BtnCancelX, BtnY, BtnCancelW, BtnH, 8, Theme->BgPill);
  UiDrawRoundedBorderAA (&Canvas, BtnCancelX, BtnY, BtnCancelW, BtnH, 8, Theme->BorderStrong);
  UiDrawText (&Canvas, &mUi.FontPack, UI_FONT_REGULAR, BtnCancelX + 22, BtnY + 9, "[ESC] 取消", BtnCancelW - 16, Theme->TextPrimary);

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
  INT32           BtnOkX;
  INT32           BtnOkW;
  INT32           BtnDelX;
  INT32           BtnDelW;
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

    AsciiPrint ("Select [1-3], Enter (default #%u), D (delete), or ESC/Q (cancel): ", (UINT32)(Slots[SelectedIdx].Slot + 1U));
    while (TRUE) {
      gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &EventIdx);
      if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
        if ((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n')) {
          *OutSelectedSlot = Slots[SelectedIdx].Slot;
          return UI_SESSION_RESTORE;
        }

        if ((Key.UnicodeChar >= L'1') && (Key.UnicodeChar <= L'3')) {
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

  DlgW = (mUi.Width >= 720) ? 640 : ((INT32)mUi.Width - 40);
  DlgH = 54 + (INT32)SlotCount * (RowH + RowGap) + 82;
  if (DlgH > (INT32)mUi.Height - 24) {
    DlgH = (INT32)mUi.Height - 24;
  }

  DlgX    = ((INT32)mUi.Width - DlgW) / 2;
  DlgY    = ((INT32)mUi.Height - DlgH) / 2;
  ListTop = DlgY + 54;
  CardX   = DlgX + 18;
  CardW   = DlgW - 36;
  BtnY    = DlgY + DlgH - 46;

  if (DlgW >= 500) {
    BtnOkW     = 160;
    BtnDelW    = 124;
    BtnCancelW = 124;
  } else {
    BtnOkW     = 128;
    BtnDelW    = 96;
    BtnCancelW = 96;
  }

  BtnOkX     = DlgX + 18;
  BtnDelX    = BtnOkX + BtnOkW + 12;
  BtnCancelX = DlgX + DlgW - 18 - BtnCancelW;

  DrawSessionPickerDialog (
    Theme,
    Slots,
    SlotCount,
    ActiveSlot,
    DefaultSelectedIdx,
    SelectedIdx,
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
      INT32    Wheel   = 0;
      PollPointers (&Moved, &Clicked, &Wheel);

      if (Clicked) {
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

        for (Idx = 0; Idx < SlotCount; Idx++) {
          INT32  CardY = ListTop + (INT32)Idx * (RowH + RowGap);
          if ((mUi.MouseX >= CardX) && (mUi.MouseX < CardX + CardW) &&
              (mUi.MouseY >= CardY) && (mUi.MouseY < CardY + RowH))
          {
            *OutSelectedSlot = Slots[Idx].Slot;
            if (TickTimer != NULL) {
              gBS->SetTimer (TickTimer, TimerCancel, 0);
              gBS->CloseEvent (TickTimer);
            }

            AgentUiRender ();
            return UI_SESSION_RESTORE;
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
        BOOLEAN  HoverChanged = FALSE;
        for (Idx = 0; Idx < SlotCount; Idx++) {
          INT32  CardY = ListTop + (INT32)Idx * (RowH + RowGap);
          if ((mUi.MouseX >= CardX) && (mUi.MouseX < CardX + CardW) &&
              (mUi.MouseY >= CardY) && (mUi.MouseY < CardY + RowH))
          {
            if (SelectedIdx != Idx) {
              SelectedIdx  = Idx;
              HoverChanged = TRUE;
            }

            break;
          }
        }

        if (HoverChanged) {
          DrawSessionPickerDialog (
            Theme,
            Slots,
            SlotCount,
            ActiveSlot,
            DefaultSelectedIdx,
            SelectedIdx,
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
            BtnCancelX,
            BtnCancelW,
            BtnY,
            BtnH
            );
        } else {
          PresentFrame ();
        }
      }
    }

    if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      if (Key.ScanCode == SCAN_UP) {
        SelectedIdx = (SelectedIdx > 0) ? (SelectedIdx - 1U) : (SlotCount - 1U);
        DrawSessionPickerDialog (
          Theme,
          Slots,
          SlotCount,
          ActiveSlot,
          DefaultSelectedIdx,
          SelectedIdx,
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
          BtnCancelX,
          BtnCancelW,
          BtnY,
          BtnH
          );
        continue;
      }

      if (Key.ScanCode == SCAN_DOWN) {
        SelectedIdx = (SelectedIdx + 1U < SlotCount) ? (SelectedIdx + 1U) : 0U;
        DrawSessionPickerDialog (
          Theme,
          Slots,
          SlotCount,
          ActiveSlot,
          DefaultSelectedIdx,
          SelectedIdx,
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
          BtnCancelX,
          BtnCancelW,
          BtnY,
          BtnH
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

      if ((Key.UnicodeChar >= L'1') && (Key.UnicodeChar <= L'3')) {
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
  VOID
  )
{
  BOOLEAN  Moved   = FALSE;
  BOOLEAN  Clicked = FALSE;
  INT32    Wheel   = 0;

  if (!mUi.UseGop || !mUi.HasMouse) {
    return;
  }

  PollPointers (&Moved, &Clicked, &Wheel);
  if (Wheel != 0) {
    mUi.ScrollLinesFromBottom += Wheel;
    if (mUi.ScrollLinesFromBottom < 0) {
      mUi.ScrollLinesFromBottom = 0;
    }

    AgentUiRender ();
  } else if (Clicked) {
    INTN  HitIdx = FindHitRectAt (mUi.MouseX, mUi.MouseY);
    if ((HitIdx >= 0) && HandleCommonUiHit (&mUi.HitRects[HitIdx])) {
      AgentUiRender ();
    } else if (Moved) {
      PresentFrame ();
    }
  } else if (Moved) {
    mUi.HoveredIdx = FindHitRectAt (mUi.MouseX, mUi.MouseY);
    PresentFrame ();
  }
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

  if (!mUi.UseGop || !mUi.HasMouse || mUi.InRender || mUi.InBusyTick) {
    return;
  }

  mUi.InBusyTick = TRUE;
  PumpMouseEvents ();
  mUi.InBusyTick = FALSE;
}

VOID
AgentUiSetBusyPump (
  IN BOOLEAN  Enable
  )
{
  EFI_STATUS  Status;

  if (Enable) {
    if (!mUi.UseGop || !mUi.HasMouse) {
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
    PumpMouseEvents ();
  }

  if (mUi.CancelRequested) {
    return TRUE;
  }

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
    return FALSE;
  }

  if (Key.ScanCode == SCAN_ESC) {
    mUi.CancelRequested = TRUE;
    return TRUE;
  }

  if (mUi.UseGop && (Key.ScanCode == SCAN_PAGE_UP)) {
    mUi.ScrollLinesFromBottom += 6;
    AgentUiRender ();
  } else if (mUi.UseGop && (Key.ScanCode == SCAN_PAGE_DOWN)) {
    mUi.ScrollLinesFromBottom -= 6;
    if (mUi.ScrollLinesFromBottom < 0) {
      mUi.ScrollLinesFromBottom = 0;
    }

    AgentUiRender ();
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
    AgentStrBufAppendFmt (&Md, "## %a\n\n%a\n\n", mUi.Messages[Idx].Title, mUi.Messages[Idx].Text);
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
