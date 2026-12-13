/**
 * \file SettingsWindow.cpp
 * \ingroup ui
 * \brief Implementation of the settings window.
 *
 * One window, no child controls: navigation, cards, switches and drop-downs
 * are drawn with Direct2D and hit-tested by hand. Native child controls would
 * not sit on the Mica backdrop - GDI knows no alpha, so they would punch
 * opaque holes into it - and the WinUI ones need a dependency the MinGW build
 * cannot carry. The one exception is the list of a drop-down, which is a
 * popup menu: that is what Windows 11 itself draws as a rounded flyout, and
 * the dark menu mode of DarkMode.h already covers it.
 *
 * All coordinates below are DIPs (1/96 inch); the render target is told the
 * window's DPI, and mouse positions are converted on the way in.
 */
#include "SettingsWindow.h"

#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <windowsx.h>
#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <string>
#include <vector>

#include "Config.h"
#include "DarkMode.h"
#include "Hotkey.h"
#include "JsonEdit.h"
#include "LayoutEdit.h"
#include "Log.h"
#include "Monitors.h"
#include "WindowSizer.h"
#include "resource.h"

namespace mfly {
namespace {

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

/// Owning pointer for a COM interface; enough for what this file needs.
template <typename T>
class Com {
public:
    Com() = default;
    ~Com() { Reset(); }
    Com(const Com&) = delete;
    void Swap(Com& other) { std::swap(p_, other.p_); }
    Com& operator=(const Com&) = delete;

    T* operator->() const { return p_; }
    T* get() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }

    /// Releases the current pointer and returns the slot for an out parameter.
    T** put() {
        Reset();
        return &p_;
    }

    void Reset() {
        if (p_) p_->Release();
        p_ = nullptr;
    }

private:
    T* p_ = nullptr;
};

/// Window class of the settings window.
constexpr const wchar_t* kClassName = L"MinFlyoutSettings";

/// Initial client size and the smallest one, in DIPs.
constexpr float kInitialWidth = 1000.0f;
constexpr float kInitialHeight = 720.0f;
constexpr float kMinWidth = 680.0f;
constexpr float kMinHeight = 460.0f;

/** \name Layout, in DIPs, after the WinUI 3 Settings design
 *  \{ */
constexpr float kNavWidth = 296.0f;       ///< Width of the navigation pane.
constexpr float kNavTop = 64.0f;          ///< First navigation item.
constexpr float kNavItemHeight = 36.0f;   ///< Height of a navigation item.
constexpr float kNavItemGap = 4.0f;       ///< Space between navigation items.
constexpr float kNavMargin = 12.0f;       ///< Left and right inset of the items.
constexpr float kContentPad = 40.0f;      ///< Left and right padding of the page.
constexpr float kContentMaxWidth = 1000.0f;  ///< Cards do not grow past this.
constexpr float kTitleTop = 20.0f;        ///< Top of the page title.
constexpr float kTitleHeight = 44.0f;     ///< Height of the page title row.
constexpr float kCardsTop = 84.0f;        ///< Top of the first card (before scrolling).
constexpr float kCardHeight = 68.0f;      ///< Card with a description.
constexpr float kCardHeightShort = 54.0f; ///< Card with a title only.
constexpr float kCardGap = 4.0f;          ///< Space between cards.
constexpr float kCardPad = 18.0f;         ///< Inner left and right padding of a card.
constexpr float kHeaderGap = 30.0f;       ///< Space above a group heading.
constexpr float kHeaderHeight = 30.0f;    ///< Height of a group heading.
constexpr float kRadius = 4.0f;           ///< Corner radius of cards and controls.
constexpr float kControlHeight = 32.0f;   ///< Height of drop-downs and buttons.
constexpr float kToggleWidth = 40.0f;     ///< Toggle switch track.
constexpr float kToggleHeight = 20.0f;
constexpr float kWheelStep = 48.0f;       ///< Scroll distance of one wheel notch.
/** \} */

/// \c DWMWA_USE_IMMERSIVE_DARK_MODE; 19 before Windows 10 20H1.
constexpr DWORD kDwmDarkMode = 20;
constexpr DWORD kDwmDarkModeOld = 19;
/// \c DWMWA_WINDOW_CORNER_PREFERENCE and \c DWMWCP_ROUND (Windows 11).
constexpr DWORD kDwmCornerPreference = 33;
constexpr DWORD kDwmCornerRound = 2;
/// \c DWMWA_SYSTEMBACKDROP_TYPE and \c DWMSBT_MAINWINDOW (Mica), 22H2+.
constexpr DWORD kDwmBackdropType = 38;
constexpr DWORD kDwmBackdropMica = 2;
/// First build with \c DWMWA_SYSTEMBACKDROP_TYPE.
constexpr DWORD kBuildBackdrop = 22621;

/// The real Windows build number (\c GetVersionEx lies without a manifest entry).
DWORD WindowsBuild() {
    using Fn = void(WINAPI*)(DWORD*, DWORD*, DWORD*);
    HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    auto fn = ntdll ? reinterpret_cast<Fn>(reinterpret_cast<void*>(
                          ::GetProcAddress(ntdll, "RtlGetNtVersionNumbers")))
                    : nullptr;
    if (!fn) return 0;
    DWORD major = 0, minor = 0, build = 0;
    fn(&major, &minor, &build);
    return major >= 10 ? (build & 0x0FFFFFFF) : 0;
}

/// \return A colour from 0-255 components and an opacity 0-1.
D2D1_COLOR_F Rgba(int r, int g, int b, float a = 1.0f) {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

/// \return White or black at opacity \p a.
D2D1_COLOR_F White(float a) { return Rgba(255, 255, 255, a); }
D2D1_COLOR_F Black(float a) { return Rgba(0, 0, 0, a); }

/// \return \p r shrunk by \p d on every side.
D2D1_RECT_F Inset(const D2D1_RECT_F& r, float d) {
    return D2D1::RectF(r.left + d, r.top + d, r.right - d, r.bottom - d);
}

/// \return \c true if \p pt lies in \p r.
bool Contains(const D2D1_RECT_F& r, D2D1_POINT_2F pt) {
    return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
}

// ---------------------------------------------------------------------------
// Theme
// ---------------------------------------------------------------------------

bool HighContrast();

/**
 * \brief Puts a window on the Mica backdrop and rounds its corners.
 *
 * Mica is a Windows 11 22H2 attribute; before that the window keeps the solid
 * background of the Settings app. Extending the frame is what lets the
 * backdrop show through the transparent client pixels.
 *
 * \return \c true if the client area is to be painted transparent.
 */
bool SetBackdrop(HWND window) {
    bool mica = false;
    if (WindowsBuild() >= kBuildBackdrop && !HighContrast()) {
        const DWORD type = kDwmBackdropMica;
        if (SUCCEEDED(::DwmSetWindowAttribute(window, kDwmBackdropType, &type, sizeof(type)))) {
            const MARGINS margins{-1, -1, -1, -1};
            mica = SUCCEEDED(::DwmExtendFrameIntoClientArea(window, &margins));
        }
    }
    const DWORD corner = kDwmCornerRound;
    ::DwmSetWindowAttribute(window, kDwmCornerPreference, &corner, sizeof(corner));
    return mica;
}

/// Draws the title bar of \p window light or dark.
/**
 * \brief Whether the message being handled came from a finger or a pen.
 *
 * Windows stamps mouse messages it promotes from touch and pen input with a
 * signature in the extra info; a real mouse leaves it out.
 */
bool MessageFromTouch() {
    return (static_cast<ULONG_PTR>(::GetMessageExtraInfo()) & 0xFFFFFF00) == kPenTouchSignature;
}

/**
 * \brief Touch look for a window opening without a pointer of its own yet.
 *
 * A touch screen alone says nothing - a Surface has one with the keyboard
 * on, too. Only a touch screen with the keyboard detached (slate mode)
 * means the finger is the likely next pointer.
 */
bool SlateWithTouch() {
    return ::GetSystemMetrics(SM_MAXIMUMTOUCHES) > 0 && ::GetSystemMetrics(SM_CONVERTIBLESLATEMODE) == 0;
}

/**
 * \brief Gives a common control the dark or light Explorer look.
 *
 * \c SetWindowTheme is looked up at run time so the build needs no
 * uxtheme import library; without it the control keeps the light look.
 *
 * \param control Control window.
 * \param dark    \c true for the dark variant.
 * \param classic Theme class for the dark variant, e.g. \c DarkMode_CFD.
 */
void ThemeControl(HWND control, bool dark, const wchar_t* classic) {
    using SetWindowThemeFn = HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR);
    static const SetWindowThemeFn setTheme = [] {
        HMODULE ux = ::LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return ux ? reinterpret_cast<SetWindowThemeFn>(
                        reinterpret_cast<void*>(::GetProcAddress(ux, "SetWindowTheme")))
                  : nullptr;
    }();
    if (setTheme && control) setTheme(control, dark ? classic : L"Explorer", nullptr);
}

void SetDarkTitle(HWND window, bool darkMode) {
    const BOOL dark = darkMode ? TRUE : FALSE;
    if (FAILED(::DwmSetWindowAttribute(window, kDwmDarkMode, &dark, sizeof(dark)))) {
        ::DwmSetWindowAttribute(window, kDwmDarkModeOld, &dark, sizeof(dark));
    }
}

/**
 * \brief The colours of one app mode.
 *
 * The values are the WinUI 3 theme resources (Fluent 2) the Settings app is
 * drawn with: mostly white or black at a low opacity, so that the backdrop
 * shows through and tints them.
 */
struct Theme {
    bool dark = false;
    D2D1_COLOR_F background;       ///< Solid background where there is no Mica.
    D2D1_COLOR_F text;             ///< TextFillColorPrimary.
    D2D1_COLOR_F textSecondary;    ///< TextFillColorSecondary.
    D2D1_COLOR_F textDisabled;     ///< TextFillColorDisabled.
    D2D1_COLOR_F card;             ///< CardBackgroundFillColorDefault.
    D2D1_COLOR_F cardHover;        ///< Card under the pointer.
    D2D1_COLOR_F cardStroke;       ///< CardStrokeColorDefault.
    D2D1_COLOR_F control;          ///< ControlFillColorDefault.
    D2D1_COLOR_F controlHover;     ///< ControlFillColorSecondary.
    D2D1_COLOR_F controlPressed;   ///< ControlFillColorTertiary.
    D2D1_COLOR_F controlStroke;    ///< ControlStrokeColorDefault.
    D2D1_COLOR_F controlStrokeBottom;  ///< The darker bottom edge of a control.
    D2D1_COLOR_F strongStroke;     ///< ControlStrongStrokeColorDefault (switch off).
    D2D1_COLOR_F knobOff;          ///< Knob of a switch that is off.
    D2D1_COLOR_F subtleHover;      ///< SubtleFillColorSecondary (navigation hover).
    D2D1_COLOR_F subtleSelected;   ///< Selected navigation item.
    D2D1_COLOR_F accent;           ///< Accent colour as WinUI uses it in this mode.
    D2D1_COLOR_F accentHover;      ///< Accent under the pointer.
    D2D1_COLOR_F onAccent;         ///< Text and knob on the accent.
    D2D1_COLOR_F errorBack;        ///< InfoBar background, severity error.
    D2D1_COLOR_F errorIcon;        ///< InfoBar icon, severity error.
    D2D1_COLOR_F focus;            ///< Keyboard focus ring.
};

/**
 * \brief Reads one entry of the accent palette Windows derives from the accent.
 *
 * \c AccentPalette holds eight RGBA entries: Light3, Light2, Light1, the
 * accent itself, Dark1, Dark2, Dark3 and one unused.
 */
bool AccentPaletteEntry(int index, D2D1_COLOR_F& out) {
    BYTE palette[32] = {};
    DWORD size = sizeof(palette);
    if (::RegGetValueW(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                       L"AccentPalette", RRF_RT_REG_BINARY, nullptr, palette,
                       &size) != ERROR_SUCCESS ||
        size < 32) {
        return false;
    }
    const BYTE* e = palette + index * 4;
    out = Rgba(e[0], e[1], e[2]);
    return true;
}

/// Builds the theme for the current app mode and accent colour.
Theme MakeTheme(bool dark) {
    Theme t;
    t.dark = dark;
    if (dark) {
        t.background = Rgba(0x20, 0x20, 0x20);
        t.text = White(1.0f);
        t.textSecondary = White(0.786f);
        t.textDisabled = White(0.3628f);
        t.card = White(0.0512f);
        t.cardHover = White(0.0837f);
        t.cardStroke = Black(0.10f);
        t.control = White(0.0605f);
        t.controlHover = White(0.0837f);
        t.controlPressed = White(0.0326f);
        t.controlStroke = White(0.0698f);
        t.controlStrokeBottom = White(0.0930f);
        t.strongStroke = White(0.5442f);
        t.knobOff = White(0.786f);
        t.subtleHover = White(0.0419f);
        t.subtleSelected = White(0.0605f);
        t.accent = Rgba(0x60, 0xCD, 0xFF);  // default AccentLight2
        AccentPaletteEntry(1, t.accent);
        t.onAccent = Black(1.0f);
        t.errorBack = Rgba(0x44, 0x27, 0x26);
        t.errorIcon = Rgba(0xFF, 0x99, 0xA4);
        t.focus = White(1.0f);
    } else {
        t.background = Rgba(0xF3, 0xF3, 0xF3);
        t.text = Black(0.8956f);
        t.textSecondary = Black(0.6063f);
        t.textDisabled = Black(0.3614f);
        t.card = White(0.70f);
        t.cardHover = Rgba(0xF9, 0xF9, 0xF9, 0.50f);
        t.cardStroke = Black(0.0578f);
        t.control = White(0.70f);
        t.controlHover = Rgba(0xF9, 0xF9, 0xF9, 0.50f);
        t.controlPressed = Rgba(0xF9, 0xF9, 0xF9, 0.30f);
        t.controlStroke = Black(0.0578f);
        t.controlStrokeBottom = Black(0.1622f);
        t.strongStroke = Black(0.4458f);
        t.knobOff = Black(0.6063f);
        t.subtleHover = Black(0.0241f);
        t.subtleSelected = Black(0.0373f);
        t.accent = Rgba(0x00, 0x5F, 0xB8);  // default AccentDark1
        AccentPaletteEntry(4, t.accent);
        t.onAccent = White(1.0f);
        t.errorBack = Rgba(0xFD, 0xE7, 0xE9);
        t.errorIcon = Rgba(0xC4, 0x2B, 0x1C);
        t.focus = Black(0.8956f);
    }
    t.accentHover = t.accent;
    t.accentHover.a = 0.9f;
    return t;
}

/// \return \c true if Windows apps are set to dark (same source as DarkMode).
bool AppsDark() { return darkmode::AppsUseDarkTheme(); }

/// \return \c true while high contrast is on; then the system colours rule.
bool HighContrast() {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    return ::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
           (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

// ---------------------------------------------------------------------------
// The settings model
// ---------------------------------------------------------------------------

/// What a card holds on its right side.
enum class Kind {
    Header,  ///< Not a card: a group heading.
    Toggle,  ///< On/off switch.
    Choice,  ///< Drop-down with fixed options.
    Hotkey,  ///< Records a key combination.
    Action,  ///< A button that does something other than change a value.
};

/// One entry of a drop-down.
struct Option {
    std::wstring label;    ///< What the user sees.
    std::wstring literal;  ///< What is written into the file.
};

/// Actions of \ref Kind::Action cards.
enum class ActionId { None, OpenFile };

/// One card (or heading) of a page.
struct Item {
    Kind kind = Kind::Toggle;
    std::wstring title;
    std::wstring description;
    std::vector<std::wstring> path;  ///< Key path in the file.
    std::vector<Option> options;     ///< Choice only; may gain a "custom" entry.
    int master = -1;                 ///< Index of a toggle that has to be on for this one.
    ActionId action = ActionId::None;
    std::wstring button;             ///< Caption of an Action button.

    // Current state.
    bool on = false;                 ///< Toggle.
    int selected = -1;               ///< Choice.
    std::wstring hotkey;             ///< Hotkey, as the file spells it; empty = off.

    // Layout of the last paint, in page coordinates (scrolling not applied).
    D2D1_RECT_F card{};
    D2D1_RECT_F control{};
};

/// A page of the navigation.
struct Page {
    std::wstring name;
    wchar_t glyph = 0;               ///< Segoe Fluent Icons / MDL2 Assets code point.
    std::vector<Item> items;
    bool layouts = false;            ///< The layouts page, drawn by its own code.
};

Item Header(const wchar_t* title) {
    Item i;
    i.kind = Kind::Header;
    i.title = title;
    return i;
}

Item Toggle(const wchar_t* title, const wchar_t* description,
            std::vector<std::wstring> path, int master = -1) {
    Item i;
    i.kind = Kind::Toggle;
    i.title = title;
    i.description = description;
    i.path = std::move(path);
    i.master = master;
    return i;
}

Item Choice(const wchar_t* title, const wchar_t* description, std::vector<std::wstring> path,
            std::vector<Option> options, int master = -1) {
    Item i;
    i.kind = Kind::Choice;
    i.title = title;
    i.description = description;
    i.path = std::move(path);
    i.options = std::move(options);
    i.master = master;
    return i;
}

/// Options for a value in milliseconds.
std::vector<Option> Millis(std::initializer_list<int> values, int defaultValue) {
    std::vector<Option> out;
    for (int v : values) {
        std::wstring label = v == 0 ? std::wstring(L"Immediately")
                                    : std::to_wstring(v) + L" ms";
        if (v == defaultValue) label += L" (default)";
        out.push_back({label, std::to_wstring(v)});
    }
    return out;
}

/**
 * \brief Builds the pages.
 *
 * The \c master indices refer to the position of the master toggle within the
 * same page, headings included.
 */
std::vector<Page> BuildPages() {
    std::vector<Page> pages;

    {
        Page p{L"General", 0xE713, {}};
        p.items.push_back(Header(L"Flyout"));
        p.items.push_back(Choice(
            L"Hover delay",
            L"How long the pointer rests on the minimize button before the flyout opens",
            {L"hoverDelayMs"}, Millis({150, 250, 350, 500, 750, 1000}, 350)));
        p.items.push_back(Choice(
            L"Close delay", L"Grace period before the flyout closes after the pointer leaves",
            {L"closeGraceMs"}, Millis({100, 200, 260, 400, 600, 1000}, 260)));
        p.items.push_back(Choice(
            L"Size", L"Size of the flyout, on top of the scaling Windows already does",
            {L"uiScale"},
            {{L"75%", L"0.75"}, {L"100% (default)", L"1"}, {L"125%", L"1.25"},
             {L"150%", L"1.5"}, {L"175%", L"1.75"}, {L"200%", L"2"},
             {L"250%", L"2.5"}, {L"300%", L"3"}}));
        p.items.push_back(Toggle(L"Show all monitors",
                                 L"Offer every screen, so a window can be moved across monitors",
                                 {L"showAllMonitors"}));
        p.items.push_back(Toggle(L"Leave out the taskbar",
                                 L"Zone percentages refer to the work area instead of the whole monitor",
                                 {L"useWorkArea"}));
        p.items.push_back(Toggle(L"Show built-in items",
                                 L"Minimize, notification area and more below the layouts",
                                 {L"showBuiltinItems"}));
        p.items.push_back(Header(L"Keyboard"));
        Item hotkey;
        hotkey.kind = Kind::Hotkey;
        hotkey.title = L"Open the flyout from the keyboard";
        hotkey.description = L"Click the field and press the keys. Backspace turns it off, Esc cancels";
        hotkey.path = {L"openHotkey"};
        p.items.push_back(std::move(hotkey));
        pages.push_back(std::move(p));
    }
    {
        Page p{L"Layouts", 0xE8A9, {}};
        p.layouts = true;
        pages.push_back(std::move(p));
    }
    {
        Page p{L"Window resizing", 0xE740, {}};
        p.items.push_back(Toggle(L"Resize windows in steps",
                                 L"Make a window a bit wider or taller without aiming at its border",
                                 {L"resize", L"enabled"}));
        p.items.push_back(Choice(L"Step size", L"How far one step moves an edge",
                                 {L"resize", L"stepPx"},
                                 {{L"5 px", L"5"}, {L"10 px (default)", L"10"}, {L"20 px", L"20"},
                                  {L"25 px", L"25"}, {L"50 px", L"50"}, {L"100 px", L"100"}},
                                 0));
        p.items.push_back(Header(L"Ways to resize"));
        p.items.push_back(Toggle(L"Click on the border",
                                 L"Ctrl+click grows, Shift+click shrinks; with Alt only that edge moves",
                                 {L"resize", L"borderModifiers"}, 0));
        p.items.push_back(Toggle(L"Mouse wheel over the border",
                                 L"The edge under the pointer follows the wheel",
                                 {L"resize", L"wheel"}, 0));
        p.items.push_back(Toggle(L"Pointer follows the edge",
                                 L"The next click or notch lands on the border again",
                                 {L"resize", L"followEdge"}, 0));
        p.items.push_back(Toggle(L"Double click for full width",
                                 L"Double clicking the left or right border stretches the window across the screen",
                                 {L"resize", L"doubleClickMaximizes"}, 0));
        p.items.push_back(Toggle(L"Keyboard shortcuts",
                                 L"Ctrl+Alt+arrow keys; Ctrl+Alt+Shift+Right toggles the full width",
                                 {L"resize", L"hotkeys"}, 0));
        p.items.push_back(Toggle(L"Buttons in the flyout",
                                 L"A row of resize buttons at the top of the flyout",
                                 {L"resize", L"toolbar"}, 0));
        pages.push_back(std::move(p));
    }
    {
        Page p{L"Touch", 0xE7C9, {}};
        p.items.push_back(Toggle(L"Drag windows into zones",
                                 L"Rest the finger in the middle of the screen while dragging a window",
                                 {L"touch", L"enabled"}));
        p.items.push_back(Toggle(L"Also with the mouse",
                                 L"Handy to try it out on a machine without a touchscreen",
                                 {L"touch", L"alsoMouse"}, 0));
        p.items.push_back(Choice(L"Wait before the zones unfold",
                                 L"Too short and carrying a window across the screen opens them",
                                 {L"touch", L"dwellMs"},
                                 Millis({0, 150, 250, 400, 600, 1000}, 250), 0));
        pages.push_back(std::move(p));
    }
    {
        Page p{L"Advanced", 0xE90F, {}};
        p.items.push_back(Choice(L"Find the minimize button",
                                 L"Apps with their own title bar often only work with \"Automatic\"",
                                 {L"buttonDetection"},
                                 {{L"Automatic (default)", L"\"auto\""},
                                  {L"Ask the window only", L"\"hittest\""},
                                  {L"Always compute", L"\"computed\""}}));
        p.items.push_back(Toggle(L"Reload when the file is saved",
                                 L"Turn off if the file lives on a share that reports no changes",
                                 {L"watchConfig"}));
        p.items.push_back(Header(L"Troubleshooting"));
        p.items.push_back(Toggle(L"Write the log to a file",
                                 L"MinFlyout.exe-Debug.log next to the configuration file",
                                 {L"logToFile"}));
        p.items.push_back(Toggle(L"Trace the detection",
                                 L"Log every step of finding the minimize button",
                                 {L"traceDetection"}));
        p.items.push_back(Header(L"Configuration file"));
        Item open;
        open.kind = Kind::Action;
        open.title = L"Open the configuration file";
        open.description = L"Everything on these pages lives there, with comments on every setting";
        open.action = ActionId::OpenFile;
        open.button = L"Open file";
        p.items.push_back(std::move(open));
        pages.push_back(std::move(p));
    }
    return pages;
}

/// \return The value behind \p path in \p c, as JSON text.
std::wstring CurrentLiteral(const Config& c, const std::vector<std::wstring>& path) {
    using json::NumberLiteral;
    auto b = [](bool v) { return std::wstring(v ? L"true" : L"false"); };
    auto n = [](double v) { return NumberLiteral(v); };

    std::wstring key;
    for (const std::wstring& part : path) {
        if (!key.empty()) key += L'.';
        key += part;
    }

    if (key == L"hoverDelayMs") return n(c.hoverDelayMs);
    if (key == L"closeGraceMs") return n(c.closeGraceMs);
    if (key == L"uiScale") return n(c.uiScale);
    if (key == L"showAllMonitors") return b(c.showAllMonitors);
    if (key == L"useWorkArea") return b(c.useWorkArea);
    if (key == L"showBuiltinItems") return b(c.showBuiltinItems);
    if (key == L"openHotkey") return json::Quote(c.openHotkey);
    if (key == L"buttonDetection") return json::Quote(c.buttonDetection);
    if (key == L"watchConfig") return b(c.watchConfig);
    if (key == L"logToFile") return b(c.logToFile);
    if (key == L"traceDetection") return b(c.traceDetection);
    if (key == L"resize.enabled") return b(c.resize.enabled);
    if (key == L"resize.stepPx") return n(c.resize.stepPx);
    if (key == L"resize.borderModifiers") return b(c.resize.borderModifiers);
    if (key == L"resize.wheel") return b(c.resize.wheel);
    if (key == L"resize.followEdge") return b(c.resize.followEdge);
    if (key == L"resize.doubleClickMaximizes") return b(c.resize.doubleClickMaximizes);
    if (key == L"resize.hotkeys") return b(c.resize.hotkeys);
    if (key == L"resize.toolbar") return b(c.resize.toolbar);
    if (key == L"touch.enabled") return b(c.touch.enabled);
    if (key == L"touch.alsoMouse") return b(c.touch.alsoMouse);
    if (key == L"touch.dwellMs") return n(c.touch.dwellMs);
    return std::wstring();
}

/// \return The text of a drop-down entry for a value none of the options has.
std::wstring CustomLabel(const std::vector<std::wstring>& path, const std::wstring& literal) {
    std::wstring value = literal;
    if (!value.empty() && value.front() == L'"') value = value.substr(1, value.size() - 2);
    const std::wstring& key = path.back();
    if (key == L"uiScale") {
        const double pct = std::wcstod(literal.c_str(), nullptr) * 100.0;
        return json::NumberLiteral(pct, 0) + L"% (custom)";
    }
    if (key.size() > 2 && key.compare(key.size() - 2, 2, L"Ms") == 0) {
        return value + L" ms (custom)";
    }
    if (key == L"stepPx") return value + L" px (custom)";
    return value + L" (custom)";
}

// ---------------------------------------------------------------------------
// The window
// ---------------------------------------------------------------------------

/// What the pointer or the keyboard focus is on.
/// Separates the two layout lists in Target::index.
constexpr int kSetStride = 1000;

/// Tools under the zone canvas, by Target::index.
enum ToolId {
    kToolAdd, kToolSplitSide, kToolSplitStack, kToolRemove, kToolPreset, kToolUndo, kToolCount
};

/// Width of the zone tree left of the preview.
constexpr float kTreeWidth = 240.0f;
/// Height of one row of the zone tree.
constexpr float kTreeRow = 32.0f;

/// Window class of the zone placement window.
constexpr const wchar_t* kPlacerClass = L"MinFlyoutZonePlacer";


struct Target {
    enum Type {
        None, Nav, Control, InfoButton,
        // Layouts page; index = set * kSetStride + layout (or choice / tool).
        LayoutOpen, LayoutUp, LayoutDown, LayoutDelete, LayoutAdd,
        Back, NameBox, AllMonitors, MonitorToggle, Canvas, Tool, DeleteLayout,
        TreeRow, ZoneForward, ZoneBackward, ZoneEdit, OverlapChoice,
    } type = None;
    int index = -1;

    bool operator==(const Target& o) const { return type == o.type && index == o.index; }
    bool operator!=(const Target& o) const { return !(*this == o); }
};

/// A clickable part of the layouts page, in page coordinates.
struct Region {
    Target target;
    D2D1_RECT_F rect;
    bool focusable = true;
};

/// One monitor selector the editor offers as a switch.
struct MonitorChoice {
    std::wstring selector;  ///< What goes into "monitors".
    std::wstring title;     ///< Card title.
    std::wstring detail;    ///< Card description.
};

class SettingsWindow {
public:
    static SettingsWindow& Instance() {
        static SettingsWindow window;
        return window;
    }

    void Show(HINSTANCE instance, HWND controller);
    void ConfigReloaded();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT Handle(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool CreateDeviceIndependent();
    bool CreateTarget();
    void DiscardTarget();
    IDWriteTextFormat* MakeFormat(const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight,
                                  bool trim);
    std::wstring PickFamily(std::initializer_list<const wchar_t*> candidates) const;

    void ApplyTheme();
    void ApplyBackdrop();
    void LoadValues();

    void Layout();
    void Paint();
    void PaintNav();
    void PaintPage();
    void PaintCard(Item& item, bool enabled, const Target& self);
    void PaintToggle(const Item& item, bool enabled, bool hover, bool pressed);
    void PaintDropButton(const D2D1_RECT_F& r, const std::wstring& text, bool enabled,
                         bool hover, bool pressed, bool active, bool chevron);
    void PaintFocus(const D2D1_RECT_F& r, float radius);

    void FillRound(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c);
    void StrokeRound(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c, float width = 1.0f);
    void Text(const std::wstring& s, IDWriteTextFormat* format, const D2D1_RECT_F& r,
              const D2D1_COLOR_F& c);
    float TextWidth(const std::wstring& s, IDWriteTextFormat* format);

    D2D1_POINT_2F ToDip(LPARAM lParam) const;
    Target HitTest(D2D1_POINT_2F pt) const;
    bool IsEnabled(const Item& item) const;
    void SetHover(const Target& t);
    void Activate(const Target& t);
    void SelectPage(int page);
    void ScrollBy(float dy);
    void ScrollIntoView(const Item& item);
    std::vector<Target> FocusOrder() const;
    void MoveFocus(bool forward);
    bool OnKey(WPARAM vk, bool system);
    void StopRecording(bool keepFocus);

    // Layouts page.
    void PaintLayouts();
    void PaintLayoutList(float left, float right, float& y);
    void PaintLayoutEditor(float left, float right, float& y);
    void PaintZones(const D2D1_RECT_F& screen, const std::vector<PercentRect>& zones,
                    int selected, bool numbers);
    void PaintSwitch(const D2D1_RECT_F& control, bool on, bool enabled, bool hover, bool pressed);
    void PaintCardFrame(const D2D1_RECT_F& card, const std::wstring& title,
                        const std::wstring& description, float textRight, bool enabled);
    void PaintZoneTree(const layoutedit::LayoutText& layout, float left, float right, float top);
    void PaintIconButton(const D2D1_RECT_F& r, wchar_t glyph, const Target& self,
                         bool enabled, bool armed);
    void AddRegion(const Target& t, const D2D1_RECT_F& r, bool focusable = true) {
        regions_.push_back(Region{t, r, focusable});
    }
    D2D1_RECT_F Shift(const D2D1_RECT_F& r) const {
        return D2D1::RectF(r.left, r.top - scroll_, r.right, r.bottom - scroll_);
    }
    void ActivateLayouts(const Target& t);
    void OpenEditor(int set, int index);
    void CloseEditor();
    layoutedit::LayoutText* Editing();
    void WriteLayouts(int set);
    void BuildMonitorChoices();
    float PreviewAspect(const layoutedit::LayoutText& layout) const;
    bool PreviewAt(D2D1_POINT_2F page, size_t& preview) const;
    bool Applies(const layoutedit::LayoutText& layout, const MonitorEntry& monitor) const;

    // The zone placement window.
    static LRESULT CALLBACK PlacerProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandlePlacer(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void OpenPlacer(size_t monitor, int zone);
    void ClosePlacer(bool accept);
    void UpdatePlacerReadout();
    void CreatePlacerFields();
    void LayoutPlacer();
    void FillPlacerFields();
    void RedrawPlacerFields();
    void SetPlacerTouch(bool touch);
    void ThemePlacerFields();
    bool ApplyPlacerFields();
    void RevertPlacerFields();
    void StepPlacerField(int field, int delta);
    static LRESULT CALLBACK PlacerEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                           UINT_PTR id, DWORD_PTR data);
    void PaintPlacer();
    void CanvasDown(D2D1_POINT_2F page);
    void ChoosePreset();
    void ChooseOverlap(const D2D1_RECT_F& control);
    D2D1_RECT_F overlapRect_{};    ///< The overlap drop-down, page coordinates.
    void PushUndo();
    void Undo();
    size_t PlacerMonitor(const layoutedit::LayoutText& layout) const;
    void CommitName();
    bool OnNameKey(WPARAM vk);
    void OnNameChar(wchar_t c);

    void SetToggle(int index, bool on);
    void ChooseFromMenu(int index);
    void SetHotkey(int index, const std::wstring& text);
    bool WriteValue(const Item& item, const std::wstring& literal);
    bool WriteLiteral(const std::vector<std::wstring>& path, const std::wstring& literal,
                      const std::wstring& what);

    void Invalidate() const {
        if (hwnd_) ::InvalidateRect(hwnd_, nullptr, FALSE);
    }

    HINSTANCE instance_ = nullptr;
    HWND controller_ = nullptr;
    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    bool mica_ = false;
    Theme theme_;

    Com<ID2D1Factory> d2d_;
    Com<IDWriteFactory> dwrite_;
    Com<ID2D1HwndRenderTarget> target_;
    Com<ID2D1SolidColorBrush> brush_;
    Com<IDWriteTextFormat> fmtTitle_;
    Com<IDWriteTextFormat> fmtBody_;
    Com<IDWriteTextFormat> fmtBodyStrong_;
    Com<IDWriteTextFormat> fmtCaption_;
    Com<IDWriteTextFormat> fmtIcon_;
    Com<IDWriteTextFormat> fmtIconSmall_;
    Com<IDWriteTextFormat> fmtIconLarge_;  ///< Finger-sized arrows of the placement fields.
    Com<IDWriteTextFormat> fmtAppName_;

    std::vector<Page> pages_;
    int page_ = 0;
    float scroll_ = 0.0f;
    float contentHeight_ = 0.0f;
    D2D1_SIZE_F size_{};

    Target hover_;
    Target pressed_;
    Target focus_;
    bool focusVisible_ = false;
    int recording_ = -1;           ///< Hotkey item that is recording, or -1.
    bool trackingLeave_ = false;
    bool panning_ = false;        ///< A touch pan is scrolling the page.
    LONG panLastY_ = 0;           ///< Last pan position, screen pixels.

    std::wstring fileError_;       ///< The file does not parse; nothing can be written.
    std::wstring writeError_;      ///< The last write failed.
    std::wstring hint_;            ///< Short note under the hotkey field.
    D2D1_RECT_F infoButton_{};     ///< "Open file" of the InfoBar, page coordinates.

    // Layouts page.
    std::vector<layoutedit::LayoutText> sets_[2];  ///< 0 = "layouts", 1 = "touch.layouts".
    std::vector<Region> regions_;  ///< Clickable parts of the last paint.
    int editSet_ = -1;             ///< Set of the layout in the editor, or -1 for the list.
    int editIndex_ = -1;           ///< Index of that layout.
    int selectedZone_ = 0;         ///< Zone the tools act on.
    std::vector<MonitorChoice> monitorChoices_;
    D2D1_RECT_F canvas_{};         ///< The preview screen being worked on, page coordinates.

    /// One monitor of the preview.
    struct Preview {
        size_t monitor = 0;        ///< Index into monitors_.
        D2D1_RECT_F screen{};      ///< Its reference area, page coordinates.
        D2D1_RECT_F frame{};       ///< The whole monitor, page coordinates.
        bool applies = false;      ///< The layout is offered on it.
    };
    std::vector<Preview> previews_;
    int clickZone_ = -1;           ///< Zone pressed in the preview, opened on release.
    size_t clickMonitor_ = 0;      ///< Monitor that zone was pressed on.

    HWND placer_ = nullptr;        ///< Zone placement window, while open.
    Com<ID2D1HwndRenderTarget> placerTarget_;
    Com<ID2D1SolidColorBrush> placerBrush_;
    UINT placerDpi_ = 96;
    bool placerMica_ = false;
    int placeSet_ = -1;            ///< Layout set the placement belongs to.
    int placeLayout_ = -1;         ///< Layout index.
    int placeZone_ = -1;           ///< Zone index; -1 adds a new zone.
    PercentRect placeValue_{};     ///< The window's zone, snapped, as OK would take it.
    bool placeValid_ = false;      ///< placeValue_ could be measured.
    std::wstring placeMonitor_;    ///< Screen the window is on, for the readout.
    Target placeHover_, placePressed_;
    D2D1_RECT_F placeOk_{}, placeCancel_{};
    /** \name Number fields of the placement window: left, top, right and bottom
     *  edge, each sitting at the edge of the window it stands for
     *  @{ */
    HWND placeEdit_[4]{};          ///< Edit controls.
    D2D1_RECT_F placeField_[4]{};  ///< Whole field: less button, box, more button; DIPs.
    D2D1_RECT_F placeLess_[4]{};   ///< Button that lowers the value, left of the box.
    D2D1_RECT_F placeBox_[4]{};    ///< The drawn box the edit sits in.
    D2D1_RECT_F placeMore_[4]{};   ///< Button that raises the value, right of the box.
    int placeLineH_ = 0;           ///< Line height of placeFont_, pixels.
    bool placeTouch_ = false;      ///< Fields finger sized: the last pointer was a finger.
    bool lastPointerTouch_ = false;  ///< The last press in the settings window was a finger.
    HFONT placeFont_ = nullptr;    ///< Font of the edits.
    HBRUSH placeEditBrush_ = nullptr;  ///< Background of the edits.
    bool placeEditBrushDark_ = false;  ///< Theme \ref placeEditBrush_ was made for.
    bool placeFilling_ = false;    ///< Fields are being set by code.
    bool placeDirty_[4]{};         ///< Field typed into and not applied yet.
    bool placeApplying_ = false;   ///< ApplyZone of typed values is running.
    bool placeTyped_ = false;      ///< placeValue_ came from the fields.
    RECT placeTypedRect_{};        ///< Window rectangle the typed values produced.
    HMONITOR placeHMonitor_ = nullptr;  ///< Screen the window is on.
    /** @} */
    D2D1_RECT_F backRect_{};       ///< "Layouts" of the breadcrumb, window coordinates.
    /// Zones of the layout in the editor before each change, newest last.
    std::vector<std::vector<PercentRect>> undo_;
    bool nameEditing_ = false;     ///< The name box has the keyboard.
    std::wstring nameText_;        ///< Text in the name box.
    size_t caret_ = 0;             ///< Caret position in \ref nameText_.
    Target deleteArmed_;           ///< Delete button waiting for its second click.
    D2D1_RECT_F toolRects_[kToolCount]{};  ///< Tools under the canvas, page coordinates.
    std::vector<MonitorEntry> monitors_;   ///< Screens, for the previews and the selectors.
};

/// Timer that disarms a delete button after its first click.
constexpr UINT_PTR kDisarmTimer = 1;

void SettingsWindow::Show(HINSTANCE instance, HWND controller) {
    if (hwnd_) {
        if (::IsIconic(hwnd_)) ::ShowWindow(hwnd_, SW_RESTORE);
        ::SetForegroundWindow(placer_ ? placer_ : hwnd_);
        return;
    }
    instance_ = instance;
    controller_ = controller;

    if (!CreateDeviceIndependent()) return;

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &SettingsWindow::WndProc;
        wc.hInstance = instance;
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;
        wc.hIcon = static_cast<HICON>(::LoadImageW(instance, MAKEINTRESOURCEW(IDI_APPICON),
                                                   IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
        wc.hIconSm = static_cast<HICON>(::LoadImageW(
            instance, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
            ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), 0));
        if (!::RegisterClassExW(&wc)) {
            WRITE_ERROR_LOG(L"Settings window class could not be registered",
                            log::dformat(L"error {}", ::GetLastError()));
            return;
        }
        registered = true;
    }

    pages_ = BuildPages();
    page_ = 0;
    scroll_ = 0.0f;
    hover_ = pressed_ = focus_ = Target{};
    focusVisible_ = false;
    recording_ = -1;
    LoadValues();

    // Size for the screen the pointer is on, centred there - the tray icon
    // was just clicked, so that is where the user is looking.
    POINT pt{};
    ::GetCursorPos(&pt);
    const UINT dpi = DpiForPoint(pt);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    ::GetMonitorInfoW(::MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& work = mi.rcWork;

    RECT frame{0, 0, MulDiv(static_cast<int>(kInitialWidth), dpi, 96),
               MulDiv(static_cast<int>(kInitialHeight), dpi, 96)};
    ::AdjustWindowRectEx(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0);
    const int w = std::min<int>(frame.right - frame.left, work.right - work.left);
    const int h = std::min<int>(frame.bottom - frame.top, work.bottom - work.top);

    hwnd_ = ::CreateWindowExW(WS_EX_APPWINDOW, kClassName, L"MinFlyout Settings",
                              WS_OVERLAPPEDWINDOW,
                              work.left + std::max(0L, ((work.right - work.left) - w) / 2),
                              work.top + std::max(0L, ((work.bottom - work.top) - h) / 2), w, h,
                              nullptr, nullptr, instance, this);
    if (!hwnd_) {
        WRITE_ERROR_LOG(L"Settings window could not be created",
                        log::dformat(L"error {}", ::GetLastError()));
        return;
    }

    dpi_ = DpiForWindowCompat(hwnd_);
    darkmode::AllowForWindow(hwnd_);  // the drop-down menus

    // A finger dragging up or down scrolls the page. Without this Windows
    // only pans with a finger when the pan starts sideways first, and a
    // custom-painted window without scroll bars gets no legacy scrolling.
    GESTURECONFIG pan{GID_PAN,
                      GC_PAN | GC_PAN_WITH_SINGLE_FINGER_VERTICALLY | GC_PAN_WITH_INERTIA,
                      GC_PAN_WITH_SINGLE_FINGER_HORIZONTALLY | GC_PAN_WITH_GUTTER};
    ::SetGestureConfig(hwnd_, 0, 1, &pan, sizeof(GESTURECONFIG));
    ApplyBackdrop();
    ApplyTheme();

    ::ShowWindow(hwnd_, SW_SHOWNORMAL);
    ::SetForegroundWindow(hwnd_);
    WRITE_INFO_LOG(L"Settings window opened",
                   log::dformat(L"{}, {}", mica_ ? L"Mica" : L"solid background",
                                theme_.dark ? L"dark" : L"light"));
}

void SettingsWindow::ConfigReloaded() {
    if (!hwnd_) return;
    LoadValues();
    Invalidate();
}

// --- Resources -------------------------------------------------------------

bool SettingsWindow::CreateDeviceIndependent() {
    if (d2d_ && dwrite_) return true;

    HRESULT hr = ::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory),
                                     nullptr, reinterpret_cast<void**>(d2d_.put()));
    if (SUCCEEDED(hr)) {
        hr = ::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_.put()));
    }
    if (FAILED(hr)) {
        WRITE_ERROR_LOG(L"Direct2D / DirectWrite not available, no settings window",
                        log::dformat(L"hr 0x{:08X}", static_cast<unsigned>(hr)));
        d2d_.Reset();
        dwrite_.Reset();
        return false;
    }

    // Windows 11 draws its UI in Segoe UI Variable and its icons from Segoe
    // Fluent Icons; Windows 10 has Segoe UI and Segoe MDL2 Assets, with the
    // same code points for the icons used here.
    const std::wstring text = PickFamily({L"Segoe UI Variable Text", L"Segoe UI"});
    const std::wstring display = PickFamily({L"Segoe UI Variable Display", L"Segoe UI"});
    const std::wstring icons = PickFamily({L"Segoe Fluent Icons", L"Segoe MDL2 Assets"});

    *fmtTitle_.put() = MakeFormat(display.c_str(), 28.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, true);
    *fmtBody_.put() = MakeFormat(text.c_str(), 14.0f, DWRITE_FONT_WEIGHT_NORMAL, true);
    *fmtBodyStrong_.put() = MakeFormat(text.c_str(), 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, true);
    *fmtCaption_.put() = MakeFormat(text.c_str(), 12.0f, DWRITE_FONT_WEIGHT_NORMAL, true);
    *fmtIcon_.put() = MakeFormat(icons.c_str(), 16.0f, DWRITE_FONT_WEIGHT_NORMAL, false);
    *fmtIconSmall_.put() = MakeFormat(icons.c_str(), 12.0f, DWRITE_FONT_WEIGHT_NORMAL, false);
    *fmtIconLarge_.put() = MakeFormat(icons.c_str(), 20.0f, DWRITE_FONT_WEIGHT_NORMAL, false);
    *fmtAppName_.put() = MakeFormat(text.c_str(), 12.0f, DWRITE_FONT_WEIGHT_NORMAL, true);

    if (!fmtTitle_ || !fmtBody_ || !fmtBodyStrong_ || !fmtCaption_ || !fmtIcon_ ||
        !fmtIconSmall_ || !fmtAppName_) {
        WRITE_ERROR_LOG(L"Text formats for the settings window could not be created");
        dwrite_.Reset();
        return false;
    }
    return true;
}

std::wstring SettingsWindow::PickFamily(std::initializer_list<const wchar_t*> candidates) const {
    Com<IDWriteFontCollection> fonts;
    if (SUCCEEDED(dwrite_->GetSystemFontCollection(fonts.put(), FALSE))) {
        for (const wchar_t* name : candidates) {
            UINT32 index = 0;
            BOOL exists = FALSE;
            if (SUCCEEDED(fonts->FindFamilyName(name, &index, &exists)) && exists) return name;
        }
    }
    return *(candidates.end() - 1);
}

IDWriteTextFormat* SettingsWindow::MakeFormat(const wchar_t* family, float size,
                                              DWRITE_FONT_WEIGHT weight, bool trim) {
    IDWriteTextFormat* format = nullptr;
    if (FAILED(dwrite_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, size, L"en-us",
                                         &format))) {
        return nullptr;
    }
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (trim) {
        // Long descriptions end in an ellipsis instead of running under the control.
        IDWriteInlineObject* ellipsis = nullptr;
        if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(format, &ellipsis))) {
            DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            format->SetTrimming(&trimming, ellipsis);
            ellipsis->Release();
        }
    }
    return format;
}

bool SettingsWindow::CreateTarget() {
    if (target_) return true;

    RECT rc{};
    ::GetClientRect(hwnd_, &rc);
    const D2D1_SIZE_U pixels = D2D1::SizeU(static_cast<UINT32>(rc.right - rc.left),
                                           static_cast<UINT32>(rc.bottom - rc.top));

    // Premultiplied alpha: whatever stays transparent shows the Mica backdrop.
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi_), static_cast<float>(dpi_));
    const HRESULT hr = d2d_->CreateHwndRenderTarget(
        props, D2D1::HwndRenderTargetProperties(hwnd_, pixels), target_.put());
    if (FAILED(hr)) {
        WRITE_ERROR_LOG(L"Render target for the settings window failed",
                        log::dformat(L"hr 0x{:08X}", static_cast<unsigned>(hr)));
        return false;
    }
    // ClearType needs an opaque background to blend against; Mica is not one.
    target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target_->CreateSolidColorBrush(theme_.text, brush_.put());
    return static_cast<bool>(brush_);
}

void SettingsWindow::DiscardTarget() {
    brush_.Reset();
    target_.Reset();
}

// --- Theme -----------------------------------------------------------------

void SettingsWindow::ApplyBackdrop() {
    mica_ = SetBackdrop(hwnd_);
    if (placer_) placerMica_ = SetBackdrop(placer_);
}

void SettingsWindow::ApplyTheme() {
    theme_ = MakeTheme(AppsDark() && !HighContrast());
    SetDarkTitle(hwnd_, theme_.dark);
    if (placer_) {
        SetDarkTitle(placer_, theme_.dark);
        ThemePlacerFields();
        ::InvalidateRect(placer_, nullptr, FALSE);
    }
    Invalidate();
}

// --- Values ----------------------------------------------------------------

void SettingsWindow::LoadValues() {
    const Config& config = ConfigStore::Instance().current();
    fileError_ = config.error;

    // The layouts as the editor holds them. Zones beyond the screen are kept
    // as they are; the editor only draws what lies on it.
    auto convert = [](const std::vector<mfly::Layout>& in) {
        std::vector<layoutedit::LayoutText> out;
        for (const mfly::Layout& l : in) {
            layoutedit::LayoutText t;
            t.name = l.name;
            t.monitors = l.monitors;
            t.overlap = l.overlap == Overlap::Front ? L"front"
                        : l.overlap == Overlap::Stack ? L"stack" : L"";
            for (const Zone& z : l.zones) t.zones.push_back({z.left, z.top, z.width, z.height});
            out.push_back(std::move(t));
        }
        return out;
    };
    monitors_ = EnumerateMonitors();
    sets_[0] = convert(config.layouts);
    sets_[1] = convert(config.touch.layouts);
    if (editSet_ >= 0) {
        if (editIndex_ >= static_cast<int>(sets_[editSet_].size())) {
            CloseEditor();
        } else {
            if (!nameEditing_) nameText_ = sets_[editSet_][static_cast<size_t>(editIndex_)].name;
            const int zones = static_cast<int>(sets_[editSet_][static_cast<size_t>(editIndex_)].zones.size());
            selectedZone_ = std::clamp(selectedZone_, 0, std::max(0, zones - 1));
            BuildMonitorChoices();
        }
    }

    for (Page& page : pages_) {
        for (Item& item : page.items) {
            if (item.path.empty()) continue;
            const std::wstring literal = CurrentLiteral(config, item.path);
            switch (item.kind) {
            case Kind::Toggle:
                item.on = literal == L"true";
                break;
            case Kind::Choice: {
                // Drop the custom entry of an earlier value, then find the
                // current one - or add it, so a value typed into the file is
                // shown as it is rather than snapped to the nearest option.
                item.options.erase(
                    std::remove_if(item.options.begin(), item.options.end(),
                                   [](const Option& o) {
                                       return o.label.find(L"(custom)") != std::wstring::npos;
                                   }),
                    item.options.end());
                item.selected = -1;
                for (size_t i = 0; i < item.options.size(); ++i) {
                    if (item.options[i].literal == literal) item.selected = static_cast<int>(i);
                }
                if (item.selected < 0 && !literal.empty()) {
                    const double value = std::wcstod(literal.c_str(), nullptr);
                    size_t at = item.options.size();
                    for (size_t i = 0; i < item.options.size(); ++i) {
                        if (std::wcstod(item.options[i].literal.c_str(), nullptr) > value) {
                            at = i;
                            break;
                        }
                    }
                    if (literal.front() == L'"') at = item.options.size();
                    item.options.insert(item.options.begin() + static_cast<std::ptrdiff_t>(at),
                                        Option{CustomLabel(item.path, literal), literal});
                    item.selected = static_cast<int>(at);
                }
                break;
            }
            case Kind::Hotkey:
                item.hotkey = config.openHotkey;
                break;
            default:
                break;
            }
        }
    }
}

bool SettingsWindow::WriteValue(const Item& item, const std::wstring& literal) {
    return WriteLiteral(item.path, literal, item.title + L" = " + literal);
}

bool SettingsWindow::WriteLiteral(const std::vector<std::wstring>& path,
                                  const std::wstring& literal, const std::wstring& what) {
    std::wstring error;
    if (!ConfigStore::Instance().Write({ConfigEdit{path, literal}}, &error)) {
        writeError_ = error;
        WRITE_WARNING_LOG(L"Setting could not be written", error);
        Invalidate();
        return false;
    }
    writeError_.clear();
    WRITE_INFO_LOG(L"Setting written", what);
    if (controller_) ::PostMessageW(controller_, WM_MFLY_SETTINGS, 0, 0);
    return true;
}

void SettingsWindow::SetToggle(int index, bool on) {
    Item& item = pages_[page_].items[static_cast<size_t>(index)];
    if (item.on == on) return;
    if (WriteValue(item, on ? L"true" : L"false")) item.on = on;
    Invalidate();
}

void SettingsWindow::ChooseFromMenu(int index) {
    Item& item = pages_[page_].items[static_cast<size_t>(index)];
    HMENU menu = ::CreatePopupMenu();
    if (!menu) return;
    for (size_t i = 0; i < item.options.size(); ++i) {
        const bool checked = static_cast<int>(i) == item.selected;
        ::AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0),
                      static_cast<UINT_PTR>(i + 1), item.options[i].label.c_str());
        if (checked) {
            MENUITEMINFOW mii{};
            mii.cbSize = sizeof(mii);
            mii.fMask = MIIM_FTYPE;
            mii.fType = MFT_RADIOCHECK;
            ::SetMenuItemInfoW(menu, static_cast<UINT>(i + 1), FALSE, &mii);
        }
    }

    // Open below the drop-down, aligned to its left edge.
    const float scale = dpi_ / 96.0f;
    POINT pt{static_cast<LONG>(item.control.left * scale),
             static_cast<LONG>((item.control.bottom - scroll_ + 2.0f) * scale)};
    ::ClientToScreen(hwnd_, &pt);
    TPMPARAMS params{};
    params.cbSize = sizeof(params);
    const UINT cmd = static_cast<UINT>(::TrackPopupMenuEx(
        menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_NONOTIFY | TPM_VERPOSANIMATION,
        pt.x, pt.y, hwnd_, &params));
    ::DestroyMenu(menu);

    pressed_ = Target{};
    if (cmd == 0) {
        Invalidate();
        return;
    }
    const int chosen = static_cast<int>(cmd) - 1;
    if (chosen != item.selected &&
        WriteValue(item, item.options[static_cast<size_t>(chosen)].literal)) {
        item.selected = chosen;
    }
    Invalidate();
}

void SettingsWindow::SetHotkey(int index, const std::wstring& text) {
    Item& item = pages_[page_].items[static_cast<size_t>(index)];
    if (text != item.hotkey && WriteValue(item, json::Quote(text))) item.hotkey = text;
}

void SettingsWindow::StopRecording(bool keepFocus) {
    if (recording_ < 0) return;
    recording_ = -1;
    if (!keepFocus) hint_.clear();
    Invalidate();
}

// --- Layout ----------------------------------------------------------------

bool SettingsWindow::IsEnabled(const Item& item) const {
    if (!fileError_.empty()) return item.kind == Kind::Action;
    if (item.master < 0) return true;
    const auto& items = pages_[page_].items;
    return item.master < static_cast<int>(items.size()) && items[item.master].on;
}

void SettingsWindow::Layout() {
    Page& page = pages_[page_];
    const float left = kNavWidth + kContentPad - 16.0f;
    const float right = std::min(size_.width - kContentPad, left + kContentMaxWidth);
    float y = kCardsTop;

    // The InfoBar, when there is something to report.
    if (!fileError_.empty() || !writeError_.empty()) {
        infoButton_ = D2D1::RectF(right - 16.0f - 96.0f, y + 14.0f, right - 16.0f, y + 14.0f + kControlHeight);
        y += 60.0f + 12.0f;
    } else {
        infoButton_ = D2D1::RectF();
    }

    if (page.layouts) {
        // Drawn and measured in one pass by PaintLayouts; contentHeight_ is
        // the one of the previous paint until then.
        scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, contentHeight_ - size_.height));
        return;
    }

    bool first = true;
    for (Item& item : page.items) {
        if (item.kind == Kind::Header) {
            if (!first) y += kHeaderGap - kCardGap;
            item.card = D2D1::RectF(left, y, right, y + kHeaderHeight);
            y += kHeaderHeight;
            first = false;
            continue;
        }
        first = false;

        const float h = item.description.empty() ? kCardHeightShort : kCardHeight;
        item.card = D2D1::RectF(left, y, right, y + h);
        const float cy = y + h / 2.0f;
        const float cr = right - kCardPad;

        switch (item.kind) {
        case Kind::Toggle: {
            // "On" / "Off" sits left of the switch, as in Windows Settings.
            const float label = std::max(TextWidth(L"On", fmtBody_.get()),
                                         TextWidth(L"Off", fmtBody_.get()));
            item.control = D2D1::RectF(cr - kToggleWidth - 12.0f - label, cy - kControlHeight / 2,
                                       cr, cy + kControlHeight / 2);
            break;
        }
        case Kind::Choice: {
            float widest = 0.0f;
            for (const Option& o : item.options) {
                widest = std::max(widest, TextWidth(o.label, fmtBody_.get()));
            }
            const float w = std::max(140.0f, widest + 12.0f + 8.0f + 12.0f + 12.0f);
            item.control = D2D1::RectF(cr - w, cy - kControlHeight / 2, cr, cy + kControlHeight / 2);
            break;
        }
        case Kind::Hotkey: {
            const float w = std::max(200.0f, TextWidth(L"Press a key combination", fmtBody_.get()) + 24.0f);
            item.control = D2D1::RectF(cr - w, cy - kControlHeight / 2, cr, cy + kControlHeight / 2);
            break;
        }
        case Kind::Action: {
            const float w = std::max(96.0f, TextWidth(item.button, fmtBody_.get()) + 24.0f);
            item.control = D2D1::RectF(cr - w, cy - kControlHeight / 2, cr, cy + kControlHeight / 2);
            break;
        }
        default:
            break;
        }
        y += h + kCardGap;
    }
    contentHeight_ = y + 32.0f;
    const float maxScroll = std::max(0.0f, contentHeight_ - size_.height);
    scroll_ = std::clamp(scroll_, 0.0f, maxScroll);
}

// --- Painting --------------------------------------------------------------

void SettingsWindow::FillRound(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c) {
    brush_->SetColor(c);
    target_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush_.get());
}

void SettingsWindow::StrokeRound(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c,
                                 float width) {
    brush_->SetColor(c);
    // Half a pixel inwards, so a 1 DIP line stays inside the shape.
    target_->DrawRoundedRectangle(D2D1::RoundedRect(Inset(r, width / 2.0f), radius, radius),
                                  brush_.get(), width);
}

void SettingsWindow::Text(const std::wstring& s, IDWriteTextFormat* format,
                          const D2D1_RECT_F& r, const D2D1_COLOR_F& c) {
    brush_->SetColor(c);
    target_->DrawText(s.c_str(), static_cast<UINT32>(s.size()), format, r, brush_.get(),
                      D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

float SettingsWindow::TextWidth(const std::wstring& s, IDWriteTextFormat* format) {
    Com<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), format,
                                         10000.0f, 100.0f, layout.put()))) {
        return 0.0f;
    }
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return std::ceil(m.widthIncludingTrailingWhitespace);
}

void SettingsWindow::PaintFocus(const D2D1_RECT_F& r, float radius) {
    // The WinUI focus visual: a 2 DIP ring just outside the control.
    StrokeRound(Inset(r, -3.0f), radius + 3.0f, theme_.focus, 2.0f);
}

void SettingsWindow::Paint() {
    if (!CreateTarget()) return;

    target_->BeginDraw();
    target_->SetTransform(D2D1::Matrix3x2F::Identity());
    target_->Clear(mica_ ? D2D1::ColorF(0, 0, 0, 0) : theme_.background);

    size_ = target_->GetSize();
    Layout();
    PaintPage();
    PaintNav();

    const HRESULT hr = target_->EndDraw();
    if (hr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        DiscardTarget();
        Invalidate();
    }
}

void SettingsWindow::PaintNav() {
    // App name in the corner, where Windows Settings shows the account.
    Text(L"MinFlyout", fmtBodyStrong_.get(),
         D2D1::RectF(kNavMargin + 16.0f, 14.0f, kNavWidth, 34.0f), theme_.text);
    Text(L"Settings", fmtAppName_.get(), D2D1::RectF(kNavMargin + 16.0f, 32.0f, kNavWidth, 50.0f),
         theme_.textSecondary);

    for (size_t i = 0; i < pages_.size(); ++i) {
        const float y = kNavTop + static_cast<float>(i) * (kNavItemHeight + kNavItemGap);
        const D2D1_RECT_F r = D2D1::RectF(kNavMargin, y, kNavWidth - kNavMargin, y + kNavItemHeight);
        const Target self{Target::Nav, static_cast<int>(i)};
        const bool selected = static_cast<int>(i) == page_;

        if (selected) {
            FillRound(r, kRadius, hover_ == self ? theme_.subtleHover : theme_.subtleSelected);
            // The accent pill on the left edge of the selected item.
            FillRound(D2D1::RectF(r.left, y + 10.0f, r.left + 3.0f, y + kNavItemHeight - 10.0f),
                      1.5f, theme_.accent);
        } else if (pressed_ == self) {
            FillRound(r, kRadius, theme_.subtleSelected);
        } else if (hover_ == self) {
            FillRound(r, kRadius, theme_.subtleHover);
        }

        const wchar_t glyph[2] = {pages_[i].glyph, 0};
        Text(glyph, fmtIcon_.get(), D2D1::RectF(r.left + 16.0f, y, r.left + 36.0f, r.bottom),
             theme_.text);
        Text(pages_[i].name, fmtBody_.get(), D2D1::RectF(r.left + 48.0f, y, r.right - 8.0f, r.bottom),
             theme_.text);

        if (focusVisible_ && focus_ == self) PaintFocus(r, kRadius);
    }
}

void SettingsWindow::PaintToggle(const Item& item, bool enabled, bool hover, bool pressed) {
    PaintSwitch(item.control, item.on, enabled, hover, pressed);
}

void SettingsWindow::PaintSwitch(const D2D1_RECT_F& c, bool on, bool enabled, bool hover,
                                 bool pressed) {
    const float top = (c.top + c.bottom) / 2.0f - kToggleHeight / 2.0f - scroll_;
    const D2D1_RECT_F track = D2D1::RectF(c.right - kToggleWidth, top, c.right, top + kToggleHeight);
    const float r = kToggleHeight / 2.0f;

    // "On" / "Off" right next to the switch, as in Windows Settings.
    const std::wstring label = on ? L"On" : L"Off";
    const float labelW = TextWidth(label, fmtBody_.get());
    Text(label, fmtBody_.get(),
         D2D1::RectF(track.left - 12.0f - labelW, c.top - scroll_, track.left - 12.0f + 1.0f,
                     c.bottom - scroll_),
         enabled ? theme_.text : theme_.textDisabled);

    // The knob grows a little under the pointer and stretches towards the
    // middle while pressed.
    const bool live = enabled && (hover || pressed);
    const float knobH = live ? 14.0f : 12.0f;
    const float knobW = enabled && pressed ? 17.0f : knobH;
    const float cy = top + r;

    if (on) {
        FillRound(track, r, enabled ? (hover ? theme_.accentHover : theme_.accent) : theme_.textDisabled);
        const float right = track.right - r + knobH / 2.0f;
        FillRound(D2D1::RectF(right - knobW, cy - knobH / 2.0f, right, cy + knobH / 2.0f),
                  knobH / 2.0f, theme_.onAccent);
    } else {
        if (hover && enabled) FillRound(track, r, theme_.controlHover);
        StrokeRound(track, r, enabled ? theme_.strongStroke : theme_.textDisabled);
        const float left = track.left + r - knobH / 2.0f;
        FillRound(D2D1::RectF(left, cy - knobH / 2.0f, left + knobW, cy + knobH / 2.0f),
                  knobH / 2.0f, enabled ? theme_.knobOff : theme_.textDisabled);
    }
}

void SettingsWindow::PaintDropButton(const D2D1_RECT_F& r, const std::wstring& text, bool enabled,
                                     bool hover, bool pressed, bool active, bool chevron) {
    const D2D1_COLOR_F fill = !enabled ? theme_.controlPressed
                              : pressed ? theme_.controlPressed
                              : hover   ? theme_.controlHover
                                        : theme_.control;
    FillRound(r, kRadius, fill);
    StrokeRound(r, kRadius, theme_.controlStroke);
    if (enabled && !pressed) {
        // The slightly darker bottom edge that gives WinUI controls their depth.
        target_->PushAxisAlignedClip(D2D1::RectF(r.left, r.bottom - 1.0f, r.right, r.bottom),
                                     D2D1_ANTIALIAS_MODE_ALIASED);
        StrokeRound(r, kRadius, theme_.controlStrokeBottom);
        target_->PopAxisAlignedClip();
    }
    if (active) {
        // Recording a hotkey: an accent underline, like a focused text box.
        FillRound(D2D1::RectF(r.left + 1.0f, r.bottom - 2.0f, r.right - 1.0f, r.bottom), 1.0f,
                  theme_.accent);
    }

    const D2D1_COLOR_F textColor = enabled ? (pressed ? theme_.textSecondary : theme_.text)
                                           : theme_.textDisabled;
    const float textRight = chevron ? r.right - 36.0f : r.right - 12.0f;
    Text(text, fmtBody_.get(), D2D1::RectF(r.left + 12.0f, r.top, textRight, r.bottom), textColor);
    if (chevron) {
        Text(L"\xE70D", fmtIconSmall_.get(),
             D2D1::RectF(r.right - 28.0f, r.top + (pressed ? 1.0f : 0.0f), r.right - 12.0f,
                         r.bottom + (pressed ? 1.0f : 0.0f)),
             enabled ? theme_.textSecondary : theme_.textDisabled);
    }
}

void SettingsWindow::PaintCard(Item& item, bool enabled, const Target& self) {
    const D2D1_RECT_F card = D2D1::RectF(item.card.left, item.card.top - scroll_, item.card.right,
                                         item.card.bottom - scroll_);
    const bool hover = hover_ == self;
    const bool pressed = pressed_ == self;

    FillRound(card, kRadius, theme_.card);
    StrokeRound(card, kRadius, theme_.cardStroke);

    const D2D1_RECT_F control = D2D1::RectF(item.control.left, item.control.top - scroll_,
                                            item.control.right, item.control.bottom - scroll_);
    const float textRight = control.left - 16.0f;
    const D2D1_COLOR_F titleColor = enabled ? theme_.text : theme_.textDisabled;
    const D2D1_COLOR_F descColor = enabled ? theme_.textSecondary : theme_.textDisabled;

    if (item.description.empty()) {
        Text(item.title, fmtBody_.get(),
             D2D1::RectF(card.left + kCardPad, card.top, textRight, card.bottom), titleColor);
    } else {
        const float mid = (card.top + card.bottom) / 2.0f;
        Text(item.title, fmtBody_.get(),
             D2D1::RectF(card.left + kCardPad, mid - 20.0f, textRight, mid), titleColor);
        Text(item.description, fmtCaption_.get(),
             D2D1::RectF(card.left + kCardPad, mid, textRight, mid + 18.0f), descColor);
    }

    switch (item.kind) {
    case Kind::Toggle:
        PaintToggle(item, enabled, hover, pressed);
        break;
    case Kind::Choice: {
        const std::wstring text =
            item.selected >= 0 ? item.options[static_cast<size_t>(item.selected)].label : L"";
        PaintDropButton(control, text, enabled, hover, pressed, false, true);
        break;
    }
    case Kind::Hotkey: {
        const bool recording = recording_ == self.index;
        const std::wstring text = recording          ? std::wstring(L"Press a key combination")
                                  : item.hotkey.empty() ? std::wstring(L"Off")
                                                        : item.hotkey;
        PaintDropButton(control, text, enabled, hover, pressed, recording, false);
        if (recording || !hint_.empty()) {
            // The note goes under the card's description line, right-aligned
            // under the field, so the card does not have to grow.
            const std::wstring note = hint_.empty() ? std::wstring(L"Esc cancels") : hint_;
            const float w = TextWidth(note, fmtCaption_.get());
            Text(note, fmtCaption_.get(),
                 D2D1::RectF(control.right - w, control.bottom + 1.0f, control.right + 1.0f,
                             card.bottom),
                 hint_.empty() ? theme_.textSecondary : theme_.errorIcon);
        }
        break;
    }
    case Kind::Action:
        PaintDropButton(control, item.button, enabled, hover, pressed, false, false);
        break;
    default:
        break;
    }

    if (focusVisible_ && focus_ == self) {
        if (item.kind == Kind::Toggle) {
            const float top = (control.top + control.bottom) / 2.0f - kToggleHeight / 2.0f;
            PaintFocus(D2D1::RectF(control.right - kToggleWidth, top, control.right,
                                   top + kToggleHeight),
                       kToggleHeight / 2.0f);
        } else {
            PaintFocus(control, kRadius);
        }
    }
}

void SettingsWindow::PaintPage() {
    Page& page = pages_[page_];

    // Title stays put; the cards scroll underneath it.
    const float left = kNavWidth + kContentPad - 16.0f;
    backRect_ = D2D1::RectF();
    if (page.layouts && editSet_ >= 0) {
        // Breadcrumb, as Windows Settings shows a sub-page: the parent in the
        // secondary colour and clickable, then a chevron and the layout.
        const float w = TextWidth(page.name, fmtTitle_.get());
        backRect_ = D2D1::RectF(left, kTitleTop, left + w, kTitleTop + kTitleHeight);
        const Target back{Target::Back, 0};
        Text(page.name, fmtTitle_.get(), backRect_,
             hover_ == back ? theme_.text : theme_.textSecondary);
        if (focusVisible_ && focus_ == back) PaintFocus(backRect_, kRadius);
        Text(L"\xE76C", fmtIcon_.get(),
             D2D1::RectF(backRect_.right + 10.0f, kTitleTop + 4.0f, backRect_.right + 34.0f,
                         kTitleTop + kTitleHeight),
             theme_.textSecondary);
        const layoutedit::LayoutText* l = Editing();
        Text(l ? l->name : std::wstring(), fmtTitle_.get(),
             D2D1::RectF(backRect_.right + 42.0f, kTitleTop, size_.width - kContentPad,
                         kTitleTop + kTitleHeight),
             theme_.text);
    } else {
        Text(page.name, fmtTitle_.get(),
             D2D1::RectF(left, kTitleTop, size_.width - kContentPad, kTitleTop + kTitleHeight),
             theme_.text);
    }

    const D2D1_RECT_F clip = D2D1::RectF(kNavWidth - 8.0f, kCardsTop - 12.0f, size_.width, size_.height);
    target_->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);

    if (!fileError_.empty() || !writeError_.empty()) {
        // InfoBar, severity error.
        const float right = infoButton_.right + 16.0f;
        const D2D1_RECT_F bar = D2D1::RectF(left, kCardsTop - scroll_, right, kCardsTop + 60.0f - scroll_);
        FillRound(bar, kRadius, theme_.errorBack);
        StrokeRound(bar, kRadius, theme_.cardStroke);
        Text(L"\xEA39", fmtIcon_.get(),
             D2D1::RectF(bar.left + 16.0f, bar.top, bar.left + 36.0f, bar.bottom), theme_.errorIcon);
        const D2D1_RECT_F button = D2D1::RectF(infoButton_.left, infoButton_.top - scroll_,
                                               infoButton_.right, infoButton_.bottom - scroll_);
        const std::wstring title = fileError_.empty() ? L"The setting could not be saved"
                                                      : L"The configuration file has an error";
        const std::wstring detail = fileError_.empty() ? writeError_
                                                       : fileError_ + L" - fix it in the file to change settings here.";
        const float mid = (bar.top + bar.bottom) / 2.0f;
        Text(title, fmtBodyStrong_.get(), D2D1::RectF(bar.left + 48.0f, mid - 20.0f, button.left - 12.0f, mid),
             theme_.text);
        Text(detail, fmtCaption_.get(), D2D1::RectF(bar.left + 48.0f, mid, button.left - 12.0f, mid + 18.0f),
             theme_.text);
        const Target self{Target::InfoButton, 0};
        PaintDropButton(button, L"Open file", true, hover_ == self, pressed_ == self, false, false);
        if (focusVisible_ && focus_ == self) PaintFocus(button, kRadius);
    }

    if (page.layouts) PaintLayouts();

    for (size_t i = 0; i < page.items.size(); ++i) {
        Item& item = page.items[i];
        if (item.card.bottom - scroll_ < clip.top || item.card.top - scroll_ > size_.height) continue;
        if (item.kind == Kind::Header) {
            Text(item.title, fmtBodyStrong_.get(),
                 D2D1::RectF(item.card.left + 2.0f, item.card.top - scroll_, item.card.right,
                             item.card.bottom - scroll_ - 4.0f),
                 theme_.text);
            continue;
        }
        PaintCard(item, IsEnabled(item), Target{Target::Control, static_cast<int>(i)});
    }

    target_->PopAxisAlignedClip();

    // A thin scroll indicator when the page is taller than the window.
    const float viewport = size_.height - kCardsTop;
    const float range = contentHeight_ - kCardsTop;
    if (range > viewport + 1.0f) {
        const float trackTop = kCardsTop;
        const float trackH = viewport - 8.0f;
        const float thumbH = std::max(32.0f, trackH * viewport / range);
        const float maxScroll = contentHeight_ - size_.height;
        const float thumbTop = trackTop + (trackH - thumbH) * (scroll_ / maxScroll);
        FillRound(D2D1::RectF(size_.width - 7.0f, thumbTop, size_.width - 4.0f, thumbTop + thumbH),
                  1.5f, theme_.textSecondary);
    }
}


// --- Layouts page ----------------------------------------------------------

namespace {

/// \return The selectors of a layout in words, for the list.
std::wstring MonitorSummary(const std::vector<std::wstring>& monitors) {
    if (monitors.empty()) return L"All monitors";
    std::wstring out;
    for (const std::wstring& m : monitors) {
        if (!out.empty()) out += L", ";
        if (::lstrcmpiW(m.c_str(), L"primary") == 0) {
            out += L"Primary screen";
        } else if (::lstrcmpiW(m.c_str(), L"secondary") == 0) {
            out += L"Other screens";
        } else if (!m.empty() && std::all_of(m.begin(), m.end(), ::iswdigit)) {
            out += L"Screen " + m;
        } else {
            out += m;
        }
    }
    return out;
}

/// \return \c true if \p list holds \p selector, ignoring case.
bool HasSelector(const std::vector<std::wstring>& list, const std::wstring& selector) {
    return std::any_of(list.begin(), list.end(), [&](const std::wstring& m) {
        return ::lstrcmpiW(m.c_str(), selector.c_str()) == 0;
    });
}

/// \return Width x height of a rectangle as text.
std::wstring SizeText(const RECT& r) {
    return std::to_wstring(r.right - r.left) + L"x" + std::to_wstring(r.bottom - r.top);
}

}  // namespace

layoutedit::LayoutText* SettingsWindow::Editing() {
    if (editSet_ < 0 || editSet_ > 1) return nullptr;
    auto& set = sets_[editSet_];
    if (editIndex_ < 0 || editIndex_ >= static_cast<int>(set.size())) return nullptr;
    return &set[static_cast<size_t>(editIndex_)];
}

void SettingsWindow::WriteLayouts(int set) {
    if (set < 0 || set > 1) return;
    const std::vector<std::wstring> path =
        set == 0 ? std::vector<std::wstring>{L"layouts"}
                 : std::vector<std::wstring>{L"touch", L"layouts"};
    WriteLiteral(path, layoutedit::ToJson(sets_[set]),
                 log::dformat(L"{}: {} layouts", set == 0 ? L"layouts" : L"touch.layouts",
                              sets_[set].size()));
    Invalidate();
}

void SettingsWindow::BuildMonitorChoices() {
    monitorChoices_.clear();
    auto add = [this](std::wstring selector, std::wstring title, std::wstring detail) {
        for (const MonitorChoice& c : monitorChoices_) {
            if (::lstrcmpiW(c.selector.c_str(), selector.c_str()) == 0) return;
        }
        monitorChoices_.push_back({std::move(selector), std::move(title), std::move(detail)});
    };

    add(L"primary", L"Primary screen", L"Whichever screen is the main display");
    add(L"secondary", L"Every other screen", L"All screens except the primary one");
    for (const MonitorEntry& m : monitors_) {
        const std::wstring device = m.shortDevice();
        if (device.empty()) continue;
        add(device, L"Screen " + std::to_wstring(m.index) + L" (" + device + L")",
            SizeText(m.rect) + (m.primary ? L", primary, connected now" : L", connected now"));
    }
    for (const MonitorEntry& m : monitors_) {
        const std::wstring size = SizeText(m.rect);
        add(size, L"Every " + size + L" screen", L"Any screen with this resolution");
    }
    if (const layoutedit::LayoutText* l = Editing()) {
        for (const std::wstring& m : l->monitors) add(m, m, L"From the configuration file");
    }
}

float SettingsWindow::PreviewAspect(const layoutedit::LayoutText& layout) const {
    const bool work = ConfigStore::Instance().current().useWorkArea;
    const MonitorEntry* pick = nullptr;
    for (const std::wstring& sel : layout.monitors) {
        for (const MonitorEntry& m : monitors_) {
            if (!pick && MonitorMatchesSelector(m, sel)) pick = &m;
        }
    }
    for (const MonitorEntry& m : monitors_) {
        if (!pick && m.primary) pick = &m;
    }
    if (!pick && !monitors_.empty()) pick = &monitors_.front();
    if (!pick) return 16.0f / 9.0f;
    const RECT& a = pick->area(work);
    const float w = static_cast<float>(a.right - a.left);
    const float h = static_cast<float>(a.bottom - a.top);
    return (w > 0 && h > 0) ? std::clamp(w / h, 0.4f, 4.0f) : 16.0f / 9.0f;
}

void SettingsWindow::OpenEditor(int set, int index) {
    CommitName();
    editSet_ = set;
    editIndex_ = index;
    selectedZone_ = 0;
    undo_.clear();
    scroll_ = 0.0f;
    nameEditing_ = false;
    deleteArmed_ = Target{};
    if (const layoutedit::LayoutText* l = Editing()) nameText_ = l->name;
    BuildMonitorChoices();
    focus_ = Target{};
    Invalidate();
}

void SettingsWindow::CloseEditor() {
    if (editSet_ < 0) return;
    CommitName();
    editSet_ = editIndex_ = -1;
    undo_.clear();
    deleteArmed_ = Target{};
    scroll_ = 0.0f;
    focus_ = Target{};
    Invalidate();
}

void SettingsWindow::CommitName() {
    if (!nameEditing_) return;
    nameEditing_ = false;
    layoutedit::LayoutText* l = Editing();
    if (!l) return;

    size_t a = nameText_.find_first_not_of(L" \t");
    size_t b = nameText_.find_last_not_of(L" \t");
    std::wstring name = a == std::wstring::npos ? std::wstring() : nameText_.substr(a, b - a + 1);
    if (name.empty() || name == l->name) {
        nameText_ = l->name;  // an empty name is not a name; keep the old one
    } else {
        l->name = nameText_ = name;
        WriteLayouts(editSet_);
    }
    Invalidate();
}

bool SettingsWindow::OnNameKey(WPARAM vk) {
    switch (vk) {
    case VK_BACK:
        if (caret_ > 0) nameText_.erase(--caret_, 1);
        break;
    case VK_DELETE:
        if (caret_ < nameText_.size()) nameText_.erase(caret_, 1);
        break;
    case VK_LEFT:  if (caret_ > 0) --caret_; break;
    case VK_RIGHT: if (caret_ < nameText_.size()) ++caret_; break;
    case VK_HOME:  caret_ = 0; break;
    case VK_END:   caret_ = nameText_.size(); break;
    case VK_RETURN:
        CommitName();
        break;
    case VK_ESCAPE:
        nameEditing_ = false;
        if (const layoutedit::LayoutText* l = Editing()) nameText_ = l->name;
        break;
    case VK_TAB:
        CommitName();
        return false;  // and move on
    default:
        return true;   // the character arrives as WM_CHAR
    }
    Invalidate();
    return true;
}

void SettingsWindow::OnNameChar(wchar_t c) {
    if (c < 0x20 || c == 0x7F || nameText_.size() >= 60) return;
    nameText_.insert(caret_++, 1, c);
    Invalidate();
}

bool SettingsWindow::PreviewAt(D2D1_POINT_2F page, size_t& preview) const {
    for (size_t k = 0; k < previews_.size(); ++k) {
        if (previews_[k].applies && Contains(Inset(previews_[k].screen, -6.0f), page)) {
            preview = k;
            return true;
        }
    }
    return false;
}

void SettingsWindow::CanvasDown(D2D1_POINT_2F page) {
    layoutedit::LayoutText* l = Editing();
    clickZone_ = -1;
    size_t k = 0;
    if (!l || !fileError_.empty() || !PreviewAt(page, k)) return;
    canvas_ = previews_[k].screen;

    // The zone under the pointer - the front one where zones overlap, as
    // drawn. It is selected now and opened in the placement window on
    // release. Sizes only ever change through that window, with OK.
    const float w = canvas_.right - canvas_.left;
    const float h = canvas_.bottom - canvas_.top;
    const double px = (page.x - canvas_.left) / w * 100.0;
    const double py = (page.y - canvas_.top) / h * 100.0;
    for (size_t i = 0; i < l->zones.size(); ++i) {
        const PercentRect& z = l->zones[i];
        if (px >= z.left && px < z.left + z.width && py >= z.top && py < z.top + z.height) {
            selectedZone_ = static_cast<int>(i);
            clickZone_ = static_cast<int>(i);
            clickMonitor_ = previews_[k].monitor;
        }
    }
    Invalidate();
}

void SettingsWindow::PushUndo() {
    if (const layoutedit::LayoutText* l = Editing()) {
        undo_.push_back(l->zones);
        if (undo_.size() > 50) undo_.erase(undo_.begin());
    }
}

void SettingsWindow::Undo() {
    layoutedit::LayoutText* l = Editing();
    if (!l || undo_.empty()) return;
    l->zones = std::move(undo_.back());
    undo_.pop_back();
    selectedZone_ = std::clamp(selectedZone_, 0, std::max(0, static_cast<int>(l->zones.size()) - 1));
    WriteLayouts(editSet_);
}

size_t SettingsWindow::PlacerMonitor(const layoutedit::LayoutText& layout) const {
    // The screen the settings window is on, if the layout is offered there;
    // otherwise the first one it is offered on.
    const HMONITOR here = ::MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    size_t pick = monitors_.size();
    for (size_t k = 0; k < monitors_.size(); ++k) {
        if (!Applies(layout, monitors_[k])) continue;
        if (pick == monitors_.size() || monitors_[k].handle == here) pick = k;
    }
    return pick;
}

namespace {

/// The overlap modes as the editor offers them: file value and label.
const std::pair<const wchar_t*, const wchar_t*> kOverlapModes[] = {
    {L"", L"Smallest zone wins (default)"},
    {L"front", L"Front zone wins"},
    {L"stack", L"Choose from the stack"},
};

/// \return The label of a layout's overlap mode.
const wchar_t* OverlapLabel(const std::wstring& value) {
    for (const auto& m : kOverlapModes) {
        if (value == m.first) return m.second;
    }
    return kOverlapModes[0].second;
}

}  // namespace

void SettingsWindow::ChooseOverlap(const D2D1_RECT_F& control) {
    layoutedit::LayoutText* l = Editing();
    if (!l) return;
    HMENU menu = ::CreatePopupMenu();
    if (!menu) return;
    UINT id = 1;
    for (const auto& m : kOverlapModes) {
        const bool checked = l->overlap == m.first || (l->overlap == L"smallest" && id == 1);
        ::AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0), id++, m.second);
    }
    const float scale = dpi_ / 96.0f;
    POINT pt{static_cast<LONG>(control.left * scale),
             static_cast<LONG>((control.bottom - scroll_ + 2.0f) * scale)};
    ::ClientToScreen(hwnd_, &pt);
    const UINT cmd = static_cast<UINT>(::TrackPopupMenuEx(
        menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_NONOTIFY, pt.x, pt.y, hwnd_, nullptr));
    ::DestroyMenu(menu);
    pressed_ = Target{};
    if (cmd == 0 || cmd > ARRAYSIZE(kOverlapModes)) {
        Invalidate();
        return;
    }
    const std::wstring value = kOverlapModes[cmd - 1].first;
    if (value != l->overlap) {
        l->overlap = value;
        WriteLayouts(editSet_);
    }
    Invalidate();
}

void SettingsWindow::ChoosePreset() {
    layoutedit::LayoutText* l = Editing();
    if (!l) return;
    HMENU menu = ::CreatePopupMenu();
    if (!menu) return;
    const std::vector<std::wstring> names = layoutedit::PresetNames();
    for (size_t i = 0; i < names.size(); ++i) {
        ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(i + 1), names[i].c_str());
    }
    const float scale = dpi_ / 96.0f;
    const D2D1_RECT_F& r = toolRects_[kToolPreset];
    POINT pt{static_cast<LONG>(r.left * scale), static_cast<LONG>((r.bottom - scroll_ + 2.0f) * scale)};
    ::ClientToScreen(hwnd_, &pt);
    const UINT cmd = static_cast<UINT>(::TrackPopupMenuEx(
        menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_NONOTIFY, pt.x, pt.y, hwnd_, nullptr));
    ::DestroyMenu(menu);
    pressed_ = Target{};
    if (cmd == 0) {
        Invalidate();
        return;
    }
    PushUndo();
    l->zones = layoutedit::Preset(cmd - 1);
    selectedZone_ = 0;
    WriteLayouts(editSet_);
}

void SettingsWindow::ActivateLayouts(const Target& t) {
    if (!fileError_.empty() && t.type != Target::Back) return;
    const int set = t.index / kSetStride;
    const int index = t.index % kSetStride;

    // Deleting needs a second click within three seconds: there is no undo.
    auto armed = [this, &t]() {
        if (deleteArmed_ == t) {
            ::KillTimer(hwnd_, kDisarmTimer);
            deleteArmed_ = Target{};
            return true;
        }
        deleteArmed_ = t;
        ::SetTimer(hwnd_, kDisarmTimer, 3000, nullptr);
        Invalidate();
        return false;
    };

    switch (t.type) {
    case Target::LayoutOpen:
        OpenEditor(set, index);
        break;
    case Target::LayoutUp:
    case Target::LayoutDown: {
        auto& list = sets_[set];
        const int other = index + (t.type == Target::LayoutUp ? -1 : 1);
        if (other < 0 || other >= static_cast<int>(list.size())) break;
        std::swap(list[static_cast<size_t>(index)], list[static_cast<size_t>(other)]);
        focus_ = Target{t.type, set * kSetStride + other};
        WriteLayouts(set);
        break;
    }
    case Target::LayoutDelete:
        if (!armed()) break;
        sets_[set].erase(sets_[set].begin() + index);
        focus_ = Target{};
        WriteLayouts(set);
        break;
    case Target::LayoutAdd: {
        layoutedit::LayoutText fresh{L"New layout", {}, L"", layoutedit::Preset(0)};
        sets_[set].push_back(fresh);
        WriteLayouts(set);
        OpenEditor(set, static_cast<int>(sets_[set].size()) - 1);
        // Straight into the name, as the first thing anyone changes.
        nameEditing_ = true;
        caret_ = nameText_.size();
        focus_ = Target{Target::NameBox, 0};
        break;
    }
    case Target::Back:
        CloseEditor();
        break;
    case Target::NameBox:
        if (!nameEditing_) {
            nameEditing_ = true;
            caret_ = nameText_.size();
            focus_ = t;
            Invalidate();
        }
        break;
    case Target::AllMonitors:
        if (layoutedit::LayoutText* l = Editing()) {
            // Leaving "all" needs at least one selector, or nothing would
            // change; the primary screen is the safe first pick.
            if (l->monitors.empty()) {
                l->monitors.push_back(L"primary");
            } else {
                l->monitors.clear();
            }
            BuildMonitorChoices();
            WriteLayouts(editSet_);
        }
        break;
    case Target::MonitorToggle:
        if (layoutedit::LayoutText* l = Editing()) {
            if (t.index < 0 || t.index >= static_cast<int>(monitorChoices_.size())) break;
            const std::wstring& sel = monitorChoices_[static_cast<size_t>(t.index)].selector;
            auto it = std::find_if(l->monitors.begin(), l->monitors.end(), [&](const std::wstring& m) {
                return ::lstrcmpiW(m.c_str(), sel.c_str()) == 0;
            });
            if (it != l->monitors.end()) {
                l->monitors.erase(it);  // the last one off means "all monitors" again
            } else {
                l->monitors.push_back(sel);
            }
            WriteLayouts(editSet_);
        }
        break;
    case Target::Tool:
        if (layoutedit::LayoutText* l = Editing()) {
            const size_t z = static_cast<size_t>(std::max(0, selectedZone_));
            bool changed = false;
            switch (t.index) {
            case kToolAdd: {
                const size_t pick = PlacerMonitor(*l);
                if (pick < monitors_.size()) OpenPlacer(pick, -1);
                break;
            }
            case kToolSplitSide:
                PushUndo();
                changed = layoutedit::Split(l->zones, z, true);
                break;
            case kToolSplitStack:
                PushUndo();
                changed = layoutedit::Split(l->zones, z, false);
                break;
            case kToolUndo:
                Undo();
                break;
            case kToolRemove:
                PushUndo();
                changed = layoutedit::Remove(l->zones, z);
                selectedZone_ = std::min(selectedZone_, static_cast<int>(l->zones.size()) - 1);
                break;
            case kToolPreset: ChoosePreset(); break;
            default: break;
            }
            if (changed) {
                WriteLayouts(editSet_);
            } else if (t.index != kToolUndo && t.index != kToolPreset && t.index != kToolAdd &&
                       !undo_.empty()) {
                undo_.pop_back();  // nothing happened, nothing to undo
            }
        }
        break;
    case Target::TreeRow:
        selectedZone_ = index;
        Invalidate();
        break;
    case Target::ZoneForward:
    case Target::ZoneBackward:
        if (layoutedit::LayoutText* l = Editing()) {
            // Later in the list is drawn later, so it is in front.
            const int other = index + (t.type == Target::ZoneForward ? 1 : -1);
            if (index < 0 || other < 0 || other >= static_cast<int>(l->zones.size())) break;
            PushUndo();
            std::swap(l->zones[static_cast<size_t>(index)], l->zones[static_cast<size_t>(other)]);
            selectedZone_ = other;
            focus_ = Target{t.type, other};
            WriteLayouts(editSet_);
        }
        break;
    case Target::OverlapChoice:
        ChooseOverlap(overlapRect_);
        break;
    case Target::ZoneEdit:
        if (const layoutedit::LayoutText* l = Editing()) {
            const size_t pick = PlacerMonitor(*l);
            if (pick < monitors_.size()) OpenPlacer(pick, index);
        }
        break;
    case Target::DeleteLayout:
        if (!armed()) break;
        if (editSet_ >= 0 && Editing()) {
            const int s = editSet_;
            sets_[s].erase(sets_[s].begin() + editIndex_);
            nameEditing_ = false;
            CloseEditor();
            WriteLayouts(s);
        }
        break;
    default:
        break;
    }
}

// --- Layouts page: painting -------------------------------------------------

void SettingsWindow::PaintCardFrame(const D2D1_RECT_F& card, const std::wstring& title,
                                    const std::wstring& description, float textRight,
                                    bool enabled) {
    FillRound(card, kRadius, theme_.card);
    StrokeRound(card, kRadius, theme_.cardStroke);
    const D2D1_COLOR_F titleColor = enabled ? theme_.text : theme_.textDisabled;
    if (description.empty()) {
        Text(title, fmtBody_.get(), D2D1::RectF(card.left + kCardPad, card.top, textRight, card.bottom),
             titleColor);
        return;
    }
    const float mid = (card.top + card.bottom) / 2.0f;
    Text(title, fmtBody_.get(), D2D1::RectF(card.left + kCardPad, mid - 20.0f, textRight, mid),
         titleColor);
    Text(description, fmtCaption_.get(),
         D2D1::RectF(card.left + kCardPad, mid, textRight, mid + 18.0f),
         enabled ? theme_.textSecondary : theme_.textDisabled);
}

void SettingsWindow::PaintIconButton(const D2D1_RECT_F& r, wchar_t glyph, const Target& self,
                                     bool enabled, bool armed) {
    if (armed) {
        FillRound(r, kRadius, theme_.errorBack);
    } else if (enabled && pressed_ == self) {
        FillRound(r, kRadius, theme_.controlPressed);
    } else if (enabled && hover_ == self) {
        FillRound(r, kRadius, theme_.controlHover);
    }
    const wchar_t text[2] = {glyph, 0};
    const float w = TextWidth(text, fmtIcon_.get());
    const float cx = (r.left + r.right) / 2.0f;
    Text(text, fmtIcon_.get(), D2D1::RectF(cx - w / 2.0f, r.top, cx + w / 2.0f + 1.0f, r.bottom),
         armed ? theme_.errorIcon : enabled ? theme_.text : theme_.textDisabled);
    if (focusVisible_ && focus_ == self) PaintFocus(r, kRadius);
}

void SettingsWindow::PaintZones(const D2D1_RECT_F& screen, const std::vector<PercentRect>& zones,
                                int selected, bool numbers) {
    FillRound(screen, 2.0f, theme_.dark ? White(0.03f) : Black(0.035f));
    StrokeRound(screen, 2.0f, theme_.cardStroke);
    target_->PushAxisAlignedClip(screen, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    const float w = screen.right - screen.left;
    const float h = screen.bottom - screen.top;
    const float gap = numbers ? 3.0f : 1.5f;
    for (size_t i = 0; i < zones.size(); ++i) {
        const PercentRect& z = zones[i];
        const D2D1_RECT_F r = D2D1::RectF(
            screen.left + static_cast<float>(z.left) / 100.0f * w + gap,
            screen.top + static_cast<float>(z.top) / 100.0f * h + gap,
            screen.left + static_cast<float>(z.left + z.width) / 100.0f * w - gap,
            screen.top + static_cast<float>(z.top + z.height) / 100.0f * h - gap);
        if (r.right <= r.left || r.bottom <= r.top) continue;
        const bool sel = static_cast<int>(i) == selected;
        const float radius = numbers ? kRadius : 1.5f;
        FillRound(r, radius, sel ? theme_.accent : (theme_.dark ? White(0.10f) : White(0.95f)));
        StrokeRound(r, radius, sel ? theme_.accent : theme_.controlStrokeBottom);
        if (numbers) {
            const std::wstring label = std::to_wstring(i + 1);
            const float tw = TextWidth(label, fmtBodyStrong_.get());
            const float cx = (r.left + r.right) / 2.0f;
            const float cy = (r.top + r.bottom) / 2.0f;
            Text(label, fmtBodyStrong_.get(),
                 D2D1::RectF(cx - tw / 2.0f, cy - 12.0f, cx + tw / 2.0f + 1.0f, cy + 12.0f),
                 sel ? theme_.onAccent : theme_.text);
        }
    }
    target_->PopAxisAlignedClip();
}


void SettingsWindow::PaintZoneTree(const layoutedit::LayoutText& layout, float left, float right,
                                   float top) {
    // A tree like a layer panel: the layout as the root, its zones below it,
    // front first. Order in the file is drawing order, so the last zone in
    // the file is the top row.
    float y = top;
    const D2D1_RECT_F root = Shift(D2D1::RectF(left, y, right, y + kTreeRow));
    Text(L"\xE70D", fmtIconSmall_.get(), D2D1::RectF(root.left + 6.0f, root.top, root.left + 22.0f, root.bottom),
         theme_.textSecondary);
    Text(layout.name, fmtBodyStrong_.get(), D2D1::RectF(root.left + 28.0f, root.top, root.right - 4.0f, root.bottom),
         theme_.text);
    y += kTreeRow;

    const int n = static_cast<int>(layout.zones.size());
    for (int row = 0; row < n; ++row) {
        const int zi = n - 1 - row;
        const PercentRect& z = layout.zones[static_cast<size_t>(zi)];
        const D2D1_RECT_F r = D2D1::RectF(left, y, right, y + kTreeRow);
        const Target self{Target::TreeRow, zi};
        const bool selected = zi == selectedZone_;

        // Buttons of the selected row: forward, backward, edit.
        D2D1_RECT_F edit{}, back{}, fwd{};
        if (selected) {
            const float cy = y + kTreeRow / 2.0f;
            edit = D2D1::RectF(right - 30.0f, cy - 14.0f, right - 2.0f, cy + 14.0f);
            back = D2D1::RectF(edit.left - 30.0f, edit.top, edit.left - 2.0f, edit.bottom);
            fwd = D2D1::RectF(back.left - 30.0f, edit.top, back.left - 2.0f, edit.bottom);
            if (zi < n - 1) AddRegion(Target{Target::ZoneForward, zi}, fwd);
            if (zi > 0) AddRegion(Target{Target::ZoneBackward, zi}, back);
            AddRegion(Target{Target::ZoneEdit, zi}, edit);
        }
        AddRegion(self, r);

        const D2D1_RECT_F rs = Shift(r);
        if (selected) {
            FillRound(rs, kRadius, theme_.subtleSelected);
            FillRound(D2D1::RectF(rs.left, rs.top + 9.0f, rs.left + 3.0f, rs.bottom - 9.0f), 1.5f,
                      theme_.accent);
        } else if (hover_ == self) {
            FillRound(rs, kRadius, theme_.subtleHover);
        }
        const float textRight = selected ? Shift(fwd).left - 4.0f : rs.right - 4.0f;
        const std::wstring name = L"Zone " + std::to_wstring(zi + 1);
        Text(name, fmtBody_.get(), D2D1::RectF(rs.left + 28.0f, rs.top, textRight, rs.bottom), theme_.text);
        const float nameW = TextWidth(name, fmtBody_.get());
        Text(json::NumberLiteral(z.width) + L" × " + json::NumberLiteral(z.height) + L" %",
             fmtCaption_.get(), D2D1::RectF(rs.left + 28.0f + nameW + 10.0f, rs.top, textRight, rs.bottom),
             theme_.textSecondary);
        if (selected) {
            PaintIconButton(Shift(fwd), 0xE70E, Target{Target::ZoneForward, zi}, zi < n - 1, false);
            PaintIconButton(Shift(back), 0xE70D, Target{Target::ZoneBackward, zi}, zi > 0, false);
            PaintIconButton(Shift(edit), 0xE70F, Target{Target::ZoneEdit, zi}, true, false);
        }
        if (focusVisible_ && focus_ == self) PaintFocus(rs, kRadius);
        y += kTreeRow;
    }
    Text(L"Top of the list is in front", fmtCaption_.get(),
         Shift(D2D1::RectF(left + 28.0f, y + 2.0f, right, y + 22.0f)), theme_.textSecondary);
}

void SettingsWindow::PaintLayouts() {
    regions_.clear();
    const float left = kNavWidth + kContentPad - 16.0f;
    const float right = std::min(size_.width - kContentPad, left + kContentMaxWidth);
    float y = kCardsTop + ((!fileError_.empty() || !writeError_.empty()) ? 72.0f : 0.0f);

    if (Editing()) {
        PaintLayoutEditor(left, right, y);
    } else {
        if (editSet_ >= 0) editSet_ = editIndex_ = -1;
        PaintLayoutList(left, right, y);
    }
    contentHeight_ = y + 32.0f;

    // A file that does not parse cannot be written; only the way back stays.
    if (!fileError_.empty()) regions_.clear();
}

void SettingsWindow::PaintLayoutList(float left, float right, float& y) {
    static const wchar_t* kHeads[2] = {L"Flyout layouts", L"Touch layouts"};
    static const wchar_t* kAddDetail[2] = {
        L"Shown as miniatures in the flyout, on the screens they are meant for",
        L"While dragging by finger the first matching one unfolds; without any, the flyout layouts are used"};

    for (int set = 0; set < 2; ++set) {
        if (set) y += kHeaderGap - kCardGap;
        Text(kHeads[set], fmtBodyStrong_.get(),
             Shift(D2D1::RectF(left + 2.0f, y, right, y + kHeaderHeight - 4.0f)), theme_.text);
        y += kHeaderHeight;

        const auto& list = sets_[set];
        for (size_t i = 0; i < list.size(); ++i) {
            const layoutedit::LayoutText& l = list[i];
            const int id = set * kSetStride + static_cast<int>(i);
            const D2D1_RECT_F card = D2D1::RectF(left, y, right, y + 76.0f);
            const float cy = y + 38.0f;
            const Target open{Target::LayoutOpen, id};

            // Buttons right to left: chevron (not a button), delete, down, up.
            float bx = right - kCardPad - 16.0f;
            const D2D1_RECT_F chevron = D2D1::RectF(bx, card.top, bx + 16.0f, card.bottom);
            bx -= 16.0f;
            const D2D1_RECT_F del = D2D1::RectF(bx - 32.0f, cy - 16.0f, bx, cy + 16.0f);
            const D2D1_RECT_F down = D2D1::RectF(del.left - 36.0f, cy - 16.0f, del.left - 4.0f, cy + 16.0f);
            const D2D1_RECT_F up = D2D1::RectF(down.left - 36.0f, cy - 16.0f, down.left - 4.0f, cy + 16.0f);
            const bool canUp = i > 0;
            const bool canDown = i + 1 < list.size();
            if (canUp) AddRegion(Target{Target::LayoutUp, id}, up);
            if (canDown) AddRegion(Target{Target::LayoutDown, id}, down);
            AddRegion(Target{Target::LayoutDelete, id}, del);
            AddRegion(open, card);

            const D2D1_RECT_F cs = Shift(card);
            if (cs.bottom >= kCardsTop - 12.0f && cs.top <= size_.height) {
                FillRound(cs, kRadius, hover_ == open ? theme_.cardHover : theme_.card);
                StrokeRound(cs, kRadius, theme_.cardStroke);

                const float ph = 44.0f;
                const float pw = std::min(110.0f, ph * PreviewAspect(l));
                const D2D1_RECT_F preview =
                    D2D1::RectF(cs.left + kCardPad, cs.top + 16.0f, cs.left + kCardPad + pw, cs.top + 16.0f + ph);
                PaintZones(preview, l.zones, -1, false);

                const float tx = cs.left + kCardPad + 110.0f + 16.0f;
                const float tr = Shift(up).left - 16.0f;
                Text(l.name.empty() ? std::wstring(L"(no name)") : l.name, fmtBody_.get(),
                     D2D1::RectF(tx, cs.top + 18.0f, tr, cs.top + 38.0f), theme_.text);
                const size_t n = l.zones.size();
                Text(MonitorSummary(l.monitors) + L"  \u00B7  " + std::to_wstring(n) +
                         (n == 1 ? L" zone" : L" zones"),
                     fmtCaption_.get(), D2D1::RectF(tx, cs.top + 38.0f, tr, cs.top + 56.0f),
                     theme_.textSecondary);

                PaintIconButton(Shift(up), 0xE70E, Target{Target::LayoutUp, id}, canUp, false);
                PaintIconButton(Shift(down), 0xE70D, Target{Target::LayoutDown, id}, canDown, false);
                const Target delT{Target::LayoutDelete, id};
                PaintIconButton(Shift(del), 0xE74D, delT, true, deleteArmed_ == delT);
                Text(L"\xE76C", fmtIconSmall_.get(), Shift(chevron), theme_.textSecondary);
                if (focusVisible_ && focus_ == open) PaintFocus(cs, kRadius);
            }
            y += 76.0f + kCardGap;
        }

        // "Add a layout".
        const D2D1_RECT_F card = D2D1::RectF(left, y, right, y + kCardHeight);
        const float cy = y + kCardHeight / 2.0f;
        const float bw = std::max(96.0f, TextWidth(L"Add layout", fmtBody_.get()) + 24.0f);
        const D2D1_RECT_F button = D2D1::RectF(right - kCardPad - bw, cy - kControlHeight / 2,
                                               right - kCardPad, cy + kControlHeight / 2);
        const Target add{Target::LayoutAdd, set * kSetStride};
        AddRegion(add, button);
        const D2D1_RECT_F bs = Shift(button);
        PaintCardFrame(Shift(card), set == 0 ? L"Add a flyout layout" : L"Add a touch layout",
                       kAddDetail[set], bs.left - 16.0f, true);
        PaintDropButton(bs, L"Add layout", true, hover_ == add, pressed_ == add, false, false);
        if (focusVisible_ && focus_ == add) PaintFocus(bs, kRadius);
        y += kCardHeight + kCardGap;
    }
}

void SettingsWindow::PaintLayoutEditor(float left, float right, float& y) {
    layoutedit::LayoutText& l = *Editing();

    auto controlRect = [&](float cardTop, float cardH, float w) {
        const float cy = cardTop + cardH / 2.0f;
        return D2D1::RectF(right - kCardPad - w, cy - kControlHeight / 2, right - kCardPad,
                           cy + kControlHeight / 2);
    };
    auto header = [&](const wchar_t* text) {
        y += kHeaderGap - kCardGap;
        Text(text, fmtBodyStrong_.get(),
             Shift(D2D1::RectF(left + 2.0f, y, right, y + kHeaderHeight - 4.0f)), theme_.text);
        y += kHeaderHeight;
    };
    auto switchCard = [&](const Target& t, const std::wstring& title, const std::wstring& detail,
                          bool on) {
        const float h = detail.empty() ? kCardHeightShort : kCardHeight;
        const float labelW = std::max(TextWidth(L"On", fmtBody_.get()), TextWidth(L"Off", fmtBody_.get()));
        const D2D1_RECT_F control = controlRect(y, h, kToggleWidth + 12.0f + labelW);
        AddRegion(t, control);
        const D2D1_RECT_F cs = Shift(control);
        PaintCardFrame(Shift(D2D1::RectF(left, y, right, y + h)), title, detail, cs.left - 16.0f, true);
        PaintSwitch(control, on, true, hover_ == t, pressed_ == t);
        if (focusVisible_ && focus_ == t) {
            const float top = (cs.top + cs.bottom) / 2.0f - kToggleHeight / 2.0f;
            PaintFocus(D2D1::RectF(cs.right - kToggleWidth, top, cs.right, top + kToggleHeight),
                       kToggleHeight / 2.0f);
        }
        y += h + kCardGap;
    };

    // Zones first: they are what this page is opened for.
    {
        const float h = kCardHeightShort;
        const D2D1_RECT_F card = D2D1::RectF(left, y, right, y + h);
        const float cy = y + h / 2.0f;
        static const wchar_t* kLabels[kToolCount] = {L"Add zone", L"Split left/right",
                                                     L"Split top/bottom", L"Remove", L"Preset",
                                                     L"Undo"};
        float bx = left + kCardPad;
        for (int k = 0; k < kToolCount; ++k) {
            const float w = TextWidth(kLabels[k], fmtBody_.get()) + 24.0f + (k == kToolPreset ? 24.0f : 0.0f);
            if (k == kToolUndo) {
                // Undo on its own, at the right end.
                toolRects_[k] = D2D1::RectF(right - kCardPad - w, cy - kControlHeight / 2,
                                            right - kCardPad, cy + kControlHeight / 2);
            } else {
                toolRects_[k] = D2D1::RectF(bx, cy - kControlHeight / 2, bx + w, cy + kControlHeight / 2);
                bx += w + 8.0f;
            }
        }
        const bool canRemove = l.zones.size() > 1;
        const bool canUndo = !undo_.empty();
        for (int k = 0; k < kToolCount; ++k) {
            if (k == kToolRemove && !canRemove) continue;
            if (k == kToolUndo && !canUndo) continue;
            AddRegion(Target{Target::Tool, k}, toolRects_[k]);
        }
        FillRound(Shift(card), kRadius, theme_.card);
        StrokeRound(Shift(card), kRadius, theme_.cardStroke);
        for (int k = 0; k < kToolCount; ++k) {
            const Target t{Target::Tool, k};
            const D2D1_RECT_F r = Shift(toolRects_[k]);
            const bool enabled = (k != kToolRemove || canRemove) && (k != kToolUndo || canUndo);
            PaintDropButton(r, kLabels[k], enabled, hover_ == t, pressed_ == t, false, k == kToolPreset);
            if (focusVisible_ && focus_ == t) PaintFocus(r, kRadius);
        }
        y += h + kCardGap;
    }
    {
        // The preview: every screen in its real arrangement, as the flyout
        // shows them, with the zones on each screen the layout is offered on.
        previews_.clear();
        const bool work = ConfigStore::Instance().current().useWorkArea;
        RECT bounds{};
        for (const MonitorEntry& m : monitors_) {
            if (bounds.right <= bounds.left) {
                bounds = m.rect;
            } else {
                ::UnionRect(&bounds, &bounds, &m.rect);
            }
        }
        const float bw = static_cast<float>(std::max(1L, bounds.right - bounds.left));
        const float bh = static_cast<float>(std::max(1L, bounds.bottom - bounds.top));
        const float treeRight = left + kCardPad + kTreeWidth;
        const float availW = right - kCardPad - treeRight - 16.0f;
        const float scale = std::min(availW / bw, 420.0f / bh);
        const float w = bw * scale;
        const float h = bh * scale;
        const float treeH = kTreeRow * static_cast<float>(l.zones.size() + 1) + 24.0f;
        const float cardH = std::max(h, treeH) + 2.0f * kCardPad + 26.0f;
        const D2D1_RECT_F card = D2D1::RectF(left, y, right, y + cardH);
        const float ox = treeRight + 16.0f + (availW - w) / 2.0f;
        const float oy = y + kCardPad;
        auto map = [&](const RECT& r) {
            return D2D1::RectF(ox + static_cast<float>(r.left - bounds.left) * scale + 3.0f,
                               oy + static_cast<float>(r.top - bounds.top) * scale + 3.0f,
                               ox + static_cast<float>(r.right - bounds.left) * scale - 3.0f,
                               oy + static_cast<float>(r.bottom - bounds.top) * scale - 3.0f);
        };
        for (size_t k = 0; k < monitors_.size(); ++k) {
            Preview p;
            p.monitor = k;
            p.frame = map(monitors_[k].rect);
            p.screen = map(monitors_[k].area(work));
            p.applies = Applies(l, monitors_[k]);
            previews_.push_back(p);
            if (p.applies) {
                AddRegion(Target{Target::Canvas, static_cast<int>(k)}, Inset(p.screen, -6.0f), false);
            }
        }

        const D2D1_RECT_F cs = Shift(card);
        FillRound(cs, kRadius, theme_.card);
        StrokeRound(cs, kRadius, theme_.cardStroke);
        PaintZoneTree(l, left + kCardPad, treeRight, y + kCardPad);
        for (const Preview& p : previews_) {
            const MonitorEntry& m = monitors_[p.monitor];
            const D2D1_RECT_F frame = Shift(p.frame);
            StrokeRound(frame, 3.0f, theme_.controlStrokeBottom);
            if (p.applies) {
                PaintZones(Shift(p.screen), l.zones, selectedZone_, true);
            } else {
                FillRound(frame, 3.0f, theme_.dark ? White(0.02f) : Black(0.02f));
                const std::wstring note = L"Not offered here";
                const float tw = TextWidth(note, fmtCaption_.get());
                const float cx = (frame.left + frame.right) / 2.0f;
                const float cy = (frame.top + frame.bottom) / 2.0f;
                Text(note, fmtCaption_.get(),
                     D2D1::RectF(cx - tw / 2.0f, cy - 9.0f, cx + tw / 2.0f + 1.0f, cy + 9.0f),
                     theme_.textDisabled);
            }
            // Screen number and device in the corner, as in the flyout caption.
            Text(std::to_wstring(m.index) + L"  " + m.shortDevice(), fmtCaption_.get(),
                 D2D1::RectF(frame.left + 6.0f, frame.bottom - 20.0f, frame.right - 6.0f,
                             frame.bottom - 2.0f),
                 theme_.textSecondary);
        }

        std::wstring readout =
            L"Click a zone to place it with a window.";
        if (selectedZone_ >= 0 && selectedZone_ < static_cast<int>(l.zones.size())) {
            const PercentRect& z = l.zones[static_cast<size_t>(selectedZone_)];
            readout = L"Zone " + std::to_wstring(selectedZone_ + 1) + L": left " +
                      json::NumberLiteral(z.left) + L" %, top " + json::NumberLiteral(z.top) +
                      L" %, " + json::NumberLiteral(z.width) + L" × " +
                      json::NumberLiteral(z.height) + L" %.   " + readout;
        }
        Text(readout, fmtCaption_.get(),
             D2D1::RectF(cs.left + kCardPad, cs.bottom - kCardPad - 18.0f, cs.right - kCardPad,
                         cs.bottom - kCardPad + 2.0f),
             theme_.textSecondary);
        y += cardH + kCardGap;
    }

    // Name.
    y += kHeaderGap - kCardGap;
    {
        const Target t{Target::NameBox, 0};
        const D2D1_RECT_F box = controlRect(y, kCardHeightShort, 280.0f);
        AddRegion(t, box);
        const D2D1_RECT_F bs = Shift(box);
        PaintCardFrame(Shift(D2D1::RectF(left, y, right, y + kCardHeightShort)), L"Name", L"",
                       bs.left - 16.0f, true);
        FillRound(bs, kRadius, nameEditing_ ? (theme_.dark ? Black(0.30f) : White(1.0f))
                               : hover_ == t ? theme_.controlHover
                                             : theme_.control);
        StrokeRound(bs, kRadius, theme_.controlStroke);
        FillRound(D2D1::RectF(bs.left + 1.0f, bs.bottom - (nameEditing_ ? 2.0f : 1.0f), bs.right - 1.0f,
                              bs.bottom),
                  1.0f, nameEditing_ ? theme_.accent : theme_.controlStrokeBottom);
        const D2D1_RECT_F textRect = D2D1::RectF(bs.left + 12.0f, bs.top, bs.right - 12.0f, bs.bottom);
        Text(nameText_, fmtBody_.get(), textRect, theme_.text);
        if (nameEditing_) {
            const float cx = textRect.left + TextWidth(nameText_.substr(0, caret_), fmtBody_.get());
            brush_->SetColor(theme_.text);
            target_->DrawLine(D2D1::Point2F(cx + 0.5f, bs.top + 8.0f),
                              D2D1::Point2F(cx + 0.5f, bs.bottom - 8.0f), brush_.get(), 1.0f);
        }
        if (focusVisible_ && focus_ == t && !nameEditing_) PaintFocus(bs, kRadius);
        y += kCardHeightShort + kCardGap;
    }

    // Overlap.
    {
        const Target t{Target::OverlapChoice, 0};
        float widest = 0.0f;
        for (const auto& m : kOverlapModes) widest = std::max(widest, TextWidth(m.second, fmtBody_.get()));
        overlapRect_ = controlRect(y, kCardHeight, widest + 56.0f);
        AddRegion(t, overlapRect_);
        const D2D1_RECT_F bs = Shift(overlapRect_);
        PaintCardFrame(Shift(D2D1::RectF(left, y, right, y + kCardHeight)), L"When zones overlap",
                       L"Which zone a pointer over several of them means, in the flyout and by touch",
                       bs.left - 16.0f, true);
        PaintDropButton(bs, OverlapLabel(l.overlap), true, hover_ == t, pressed_ == t, false, true);
        if (focusVisible_ && focus_ == t) PaintFocus(bs, kRadius);
        y += kCardHeight + kCardGap;
    }

    // Monitors.
    header(L"Monitors");
    switchCard(Target{Target::AllMonitors, 0}, L"All monitors",
               L"Offer this layout on every screen", l.monitors.empty());
    if (!l.monitors.empty()) {
        for (size_t k = 0; k < monitorChoices_.size(); ++k) {
            const MonitorChoice& c = monitorChoices_[k];
            switchCard(Target{Target::MonitorToggle, static_cast<int>(k)}, c.title, c.detail,
                       HasSelector(l.monitors, c.selector));
        }
    }

    // Delete.
    y += kHeaderGap - kCardGap;
    {
        const Target t{Target::DeleteLayout, 0};
        const bool isArmed = deleteArmed_ == t;
        const std::wstring caption = isArmed ? L"Click again to delete" : L"Delete";
        const float bw = std::max(96.0f, TextWidth(caption, fmtBody_.get()) + 24.0f);
        const D2D1_RECT_F button = controlRect(y, kCardHeightShort, bw);
        AddRegion(t, button);
        const D2D1_RECT_F bs = Shift(button);
        PaintCardFrame(Shift(D2D1::RectF(left, y, right, y + kCardHeightShort)), L"Delete this layout",
                       L"", bs.left - 16.0f, true);
        if (isArmed) {
            FillRound(bs, kRadius, theme_.errorBack);
            StrokeRound(bs, kRadius, theme_.errorIcon);
            Text(caption, fmtBody_.get(), D2D1::RectF(bs.left + 12.0f, bs.top, bs.right - 12.0f, bs.bottom),
                 theme_.errorIcon);
        } else {
            PaintDropButton(bs, caption, true, hover_ == t, pressed_ == t, false, false);
        }
        if (focusVisible_ && focus_ == t) PaintFocus(bs, kRadius);
        y += kCardHeightShort + kCardGap;
    }
}

// --- Zone placement window ---------------------------------------------------

bool SettingsWindow::Applies(const layoutedit::LayoutText& layout,
                             const MonitorEntry& monitor) const {
    if (layout.monitors.empty()) return true;
    for (const std::wstring& sel : layout.monitors) {
        if (MonitorMatchesSelector(monitor, sel)) return true;
    }
    return false;
}

void SettingsWindow::OpenPlacer(size_t monitor, int zone) {
    layoutedit::LayoutText* l = Editing();
    if (!l || monitor >= monitors_.size() || !fileError_.empty()) return;
    if (placer_) {
        ::SetForegroundWindow(placer_);
        return;
    }
    CommitName();

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &SettingsWindow::PlacerProc;
        wc.hInstance = instance_;
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kPlacerClass;
        wc.hIcon = static_cast<HICON>(::LoadImageW(instance_, MAKEINTRESOURCEW(IDI_APPICON),
                                                   IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
        if (!::RegisterClassExW(&wc)) {
            WRITE_ERROR_LOG(L"Placement window class could not be registered",
                            log::dformat(L"error {}", ::GetLastError()));
            return;
        }
        registered = true;
    }

    placeSet_ = editSet_;
    placeLayout_ = editIndex_;
    const bool existing = zone >= 0 && zone < static_cast<int>(l->zones.size());
    placeZone_ = existing ? zone : -1;
    const PercentRect start = existing ? l->zones[static_cast<size_t>(zone)]
                                       : PercentRect{33.33, 25.0, 33.34, 50.0};
    placeHover_ = placePressed_ = Target{};
    placeTyped_ = false;
    for (bool& d : placeDirty_) d = false;
    placeTouch_ = lastPointerTouch_ || SlateWithTouch();

    // Created on the target screen right away, so it already has that
    // screen's DPI when ApplyZone sizes it there.
    const MonitorEntry& m = monitors_[monitor];
    const std::wstring title =
        (existing ? L"Zone " + std::to_wstring(zone + 1) : std::wstring(L"New zone")) + L" - " + l->name;
    placer_ = ::CreateWindowExW(WS_EX_TOPMOST, kPlacerClass, title.c_str(),
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                m.work.left + 40, m.work.top + 40, 480, 320, hwnd_, nullptr,
                                instance_, this);
    if (!placer_) {
        WRITE_ERROR_LOG(L"Placement window could not be created",
                        log::dformat(L"error {}", ::GetLastError()));
        return;
    }
    placerDpi_ = DpiForWindowCompat(placer_);
    placerMica_ = SetBackdrop(placer_);
    SetDarkTitle(placer_, theme_.dark);
    CreatePlacerFields();

    ::ShowWindow(placer_, SW_SHOWNORMAL);
    const Zone z{start.left, start.top, start.width, start.height};
    if (!ApplyZone(placer_, z, m.handle, ConfigStore::Instance().current().useWorkArea)) {
        WRITE_WARNING_LOG(L"Placement window could not be put on its zone", m.device);
    }
    ::EnableWindow(hwnd_, FALSE);  // one thing at a time; OK or Cancel ends it
    UpdatePlacerReadout();
    RedrawPlacerFields();
    ::SetForegroundWindow(placer_);
    WRITE_INFO_LOG(L"Zone placement opened", title);
}

void SettingsWindow::ClosePlacer(bool accept) {
    if (!placer_) return;
    if (accept) {
        UpdatePlacerReadout();
        layoutedit::LayoutText* l = Editing();
        if (placeValid_ && l && placeSet_ == editSet_ && placeLayout_ == editIndex_) {
            PushUndo();
            if (placeZone_ >= 0 && placeZone_ < static_cast<int>(l->zones.size())) {
                l->zones[static_cast<size_t>(placeZone_)] = placeValue_;
                selectedZone_ = placeZone_;
            } else {
                l->zones.push_back(placeValue_);
                selectedZone_ = static_cast<int>(l->zones.size()) - 1;
            }
            WriteLayouts(editSet_);
        }
    }

    // Re-enable first, or Windows hands the activation to some other
    // application when the placement window goes.
    ::EnableWindow(hwnd_, TRUE);
    HWND placer = placer_;
    ::DestroyWindow(placer);
    ::SetForegroundWindow(hwnd_);
    Invalidate();
}

void SettingsWindow::UpdatePlacerReadout() {
    if (!placer_ || placeApplying_) return;
    Zone z;
    HMONITOR monitor = nullptr;
    placeValid_ = ZoneFromWindow(placer_, ConfigStore::Instance().current().useWorkArea, z, &monitor);
    if (monitor) placeHMonitor_ = monitor;

    // Typed values stand as typed for as long as the window stays where they
    // put it; moving or resizing it by hand measures again.
    RECT now{};
    ::GetWindowRect(placer_, &now);
    if (placeTyped_ && !::EqualRect(&now, &placeTypedRect_)) placeTyped_ = false;

    if (placeValid_ && !placeTyped_) {
        // Hands are not precise to the pixel: every edge goes to the nearest
        // whole percent, or to a quarter, third or half within one percent.
        const double l = layoutedit::Snap(z.left);
        const double t = layoutedit::Snap(z.top);
        const double r = layoutedit::Snap(z.left + z.width);
        const double b = layoutedit::Snap(z.top + z.height);
        placeValue_ = PercentRect{l, t, std::max(1.0, r - l), std::max(1.0, b - t)};
    }
    placeMonitor_.clear();
    for (const MonitorEntry& m : monitors_) {
        if (m.handle == monitor) {
            placeMonitor_ = L"Screen " + std::to_wstring(m.index) + L" (" + m.shortDevice() + L")";
        }
    }
    FillPlacerFields();
    ::InvalidateRect(placer_, nullptr, FALSE);
}

namespace {
constexpr int kPlaceEditId = 200;   ///< First edit control id; +0..3.

/// Size of one number field and its two step buttons, DIPs.
struct FieldMetrics {
    float button;   ///< Width and height of a step button.
    float box;      ///< Width of the box with the number.
    float gap;      ///< Between a button and the box.
    float width() const { return 2.0f * button + 2.0f * gap + box; }
};

/// Field size: finger sized in touch mode.
FieldMetrics PlaceFieldMetrics(bool touch) {
    return touch ? FieldMetrics{44.0f, 76.0f, 4.0f} : FieldMetrics{30.0f, 64.0f, 4.0f};
}

/// Background of a number box; the edit inside paints the same colour.
COLORREF PlaceBoxColor(bool dark) { return dark ? RGB(45, 45, 45) : RGB(255, 255, 255); }

/// Target index of a step button: 2 + 2 * field for less, + 1 for more.
constexpr int kPlaceStepBase = 2;

/// Auto-repeat of a held step button, milliseconds.
constexpr UINT kPlaceRepeatFirst = 400;
constexpr UINT kPlaceRepeatNext = 60;
constexpr UINT_PTR kPlaceRepeatTimer = 1;

/// The four edges of a zone in field order: left, top, right, bottom.
void EdgesOf(const PercentRect& z, double out[4]) {
    out[0] = z.left;
    out[1] = z.top;
    out[2] = z.left + z.width;
    out[3] = z.top + z.height;
}
}  // namespace

void SettingsWindow::CreatePlacerFields() {
    for (int i = 0; i < 4; ++i) {
        // WS_EX_LAYERED with full opacity: the window extends its frame into
        // the client area for Mica, and there GDI pixels carry alpha 0 - DWM
        // adds them to the backdrop, so black text vanished on a light Mica.
        // A layered child (Windows 8 and later) is composited as its own
        // opaque surface instead. Borderless: the box around it is drawn,
        // so the number can sit in its vertical middle.
        placeEdit_[i] = ::CreateWindowExW(
            WS_EX_LAYERED, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_CENTER, 0, 0, 10, 10, placer_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kPlaceEditId + i)), instance_, nullptr);
        if (!placeEdit_[i]) continue;
        ::SetLayeredWindowAttributes(placeEdit_[i], 0, 255, LWA_ALPHA);
        ::SetWindowSubclass(placeEdit_[i], &SettingsWindow::PlacerEditProc, 1,
                            static_cast<DWORD_PTR>(i));
    }
    ThemePlacerFields();
    LayoutPlacer();
}

void SettingsWindow::ThemePlacerFields() {
    if (placeFont_) ::DeleteObject(placeFont_);
    // Larger with touch, where the field is taller and a single-line edit
    // cannot centre its text vertically.
    const int fontPx = placeTouch_ ? 20 : 14;
    placeFont_ = ::CreateFontW(-MulDiv(fontPx, static_cast<int>(placerDpi_), 96), 0, 0, 0, FW_NORMAL,
                               FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                               L"Segoe UI Variable Text");
    for (int i = 0; i < 4; ++i) {
        if (placeEdit_[i]) {
            ::SendMessageW(placeEdit_[i], WM_SETFONT, reinterpret_cast<WPARAM>(placeFont_), TRUE);
            ThemeControl(placeEdit_[i], theme_.dark, L"DarkMode_CFD");
        }
    }
    placeLineH_ = 0;
    if (HDC dc = ::GetDC(placer_)) {
        HGDIOBJ old = ::SelectObject(dc, placeFont_);
        TEXTMETRICW tm{};
        if (::GetTextMetricsW(dc, &tm)) placeLineH_ = tm.tmHeight;
        ::SelectObject(dc, old);
        ::ReleaseDC(placer_, dc);
    }
    RedrawPlacerFields();
    if (placeEditBrush_) {
        ::DeleteObject(placeEditBrush_);
        placeEditBrush_ = nullptr;
    }
}

void SettingsWindow::LayoutPlacer() {
    if (!placer_) return;
    RECT rc{};
    ::GetClientRect(placer_, &rc);
    const float scale = static_cast<float>(placerDpi_) / 96.0f;
    const float width = static_cast<float>(rc.right) / scale;
    const float height = static_cast<float>(rc.bottom) / scale;

    // Buttons bottom right; OK is the accent button, as in a Windows dialog.
    const float bw = 96.0f;
    placeOk_ = D2D1::RectF(width - 16.0f - bw, height - 16.0f - kControlHeight, width - 16.0f,
                           height - 16.0f);
    placeCancel_ = D2D1::RectF(placeOk_.left - 8.0f - bw, placeOk_.top, placeOk_.left - 8.0f,
                               placeOk_.bottom);

    // Each field at the edge it stands for: left and right in the middle of
    // their side, top at the top, bottom at the bottom - beside the buttons
    // if there is room, above them otherwise.
    const FieldMetrics fm = PlaceFieldMetrics(placeTouch_);
    const float ew = fm.width();
    const float eh = fm.button;
    const float cx = width / 2.0f;
    const float cy = (height - kControlHeight - 16.0f) / 2.0f;
    placeField_[0] = D2D1::RectF(12.0f, cy - eh / 2.0f, 12.0f + ew, cy + eh / 2.0f);
    placeField_[2] = D2D1::RectF(width - 12.0f - ew, cy - eh / 2.0f, width - 12.0f, cy + eh / 2.0f);
    placeField_[1] = D2D1::RectF(cx - ew / 2.0f, 12.0f, cx + ew / 2.0f, 12.0f + eh);
    const float bottomTop = cx + ew / 2.0f + 8.0f <= placeCancel_.left
                                ? placeOk_.top + (kControlHeight - eh) / 2.0f
                                : placeOk_.top - 8.0f - eh;
    placeField_[3] = D2D1::RectF(cx - ew / 2.0f, bottomTop, cx + ew / 2.0f, bottomTop + eh);

    for (int i = 0; i < 4; ++i) {
        const D2D1_RECT_F& f = placeField_[i];
        placeLess_[i] = D2D1::RectF(f.left, f.top, f.left + fm.button, f.bottom);
        placeBox_[i] = D2D1::RectF(placeLess_[i].right + fm.gap, f.top,
                                   placeLess_[i].right + fm.gap + fm.box, f.bottom);
        placeMore_[i] = D2D1::RectF(placeBox_[i].right + fm.gap, f.top, f.right, f.bottom);
        if (!placeEdit_[i]) continue;

        // The edit inside the box, one line high and in its vertical middle.
        const D2D1_RECT_F& b = placeBox_[i];
        const int left = static_cast<int>((b.left + 6.0f) * scale);
        const int right = static_cast<int>((b.right - 6.0f) * scale);
        const int top = static_cast<int>(b.top * scale);
        const int boxH = static_cast<int>((b.bottom - b.top) * scale);
        const int lineH = placeLineH_ > 0 ? std::min(placeLineH_, boxH - 4) : boxH - 4;
        ::MoveWindow(placeEdit_[i], left, top + (boxH - lineH) / 2, right - left, lineH, TRUE);
    }
    RedrawPlacerFields();
}

void SettingsWindow::SetPlacerTouch(bool touch) {
    // Follows the pointer, as the Windows 11 controls do: a finger press
    // makes the fields finger sized, the mouse makes them compact again.
    if (touch == placeTouch_ || !placer_) return;
    placeTouch_ = touch;
    ThemePlacerFields();  // font size
    LayoutPlacer();
    ::InvalidateRect(placer_, nullptr, FALSE);
}

void SettingsWindow::RedrawPlacerFields() {
    // Layered children are not painted along with a parent that becomes
    // visible or moves them; without this they stayed blank until the
    // first change.
    for (HWND w : placeEdit_) {
        if (w) ::RedrawWindow(w, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_UPDATENOW);
    }
}

void SettingsWindow::FillPlacerFields() {
    if (!placeEdit_[0]) return;
    double values[4];
    EdgesOf(placeValue_, values);
    placeFilling_ = true;
    for (int i = 0; i < 4; ++i) {
        if (!placeEdit_[i] || placeDirty_[i]) continue;
        const std::wstring text = placeValid_ ? json::NumberLiteral(values[i]) : std::wstring();
        wchar_t current[64]{};
        ::GetWindowTextW(placeEdit_[i], current, 64);
        // Only on a real change, or the caret jumps while the user looks at it.
        if (text != current) ::SetWindowTextW(placeEdit_[i], text.c_str());
    }
    placeFilling_ = false;
}

void SettingsWindow::RevertPlacerFields() {
    for (bool& d : placeDirty_) d = false;
    FillPlacerFields();
}

bool SettingsWindow::ApplyPlacerFields() {
    if (!placer_) return false;
    double values[4];
    EdgesOf(placeValue_, values);
    for (int i = 0; i < 4; ++i) {
        if (!placeEdit_[i]) return false;
        wchar_t text[64]{};
        ::GetWindowTextW(placeEdit_[i], text, 64);
        for (wchar_t* c = text; *c; ++c) {
            if (*c == L',') *c = L'.';  // a German keyboard types a comma
        }
        wchar_t* end = nullptr;
        const double v = std::wcstod(text, &end);
        while (end && *end == L' ') ++end;
        if (end == text || (end && *end && *end != L'%')) {
            ::MessageBeep(MB_ICONWARNING);
            ::SetFocus(placeEdit_[i]);
            ::SendMessageW(placeEdit_[i], EM_SETSEL, 0, -1);
            return false;
        }
        values[i] = v;
    }
    // Edges may reach a neighbour screen, as zones in the file may, but the
    // zone keeps at least one percent in each direction.
    values[0] = std::clamp(values[0], -100.0, 199.0);
    values[1] = std::clamp(values[1], -100.0, 199.0);
    values[2] = std::clamp(values[2], values[0] + 1.0, 200.0);
    values[3] = std::clamp(values[3], values[1] + 1.0, 200.0);
    const double w = values[2] - values[0];
    const double h = values[3] - values[1];

    HMONITOR monitor = placeHMonitor_ ? placeHMonitor_
                                      : ::MonitorFromWindow(placer_, MONITOR_DEFAULTTONEAREST);
    const Zone z{values[0], values[1], w, h};
    placeApplying_ = true;
    const bool moved = ApplyZone(placer_, z, monitor, ConfigStore::Instance().current().useWorkArea);
    placeApplying_ = false;

    placeValue_ = PercentRect{values[0], values[1], w, h};
    placeValid_ = true;
    placeTyped_ = true;
    ::GetWindowRect(placer_, &placeTypedRect_);
    for (bool& d : placeDirty_) d = false;
    if (!moved) WRITE_WARNING_LOG(L"Placement window could not take the typed zone", L"");
    UpdatePlacerReadout();
    return true;
}

void SettingsWindow::StepPlacerField(int field, int delta) {
    if (field < 0 || field > 3 || !placeEdit_[field]) return;
    wchar_t text[64]{};
    ::GetWindowTextW(placeEdit_[field], text, 64);
    for (wchar_t* c = text; *c; ++c) {
        if (*c == L',') *c = L'.';
    }
    wchar_t* end = nullptr;
    double v = std::wcstod(text, &end);
    if (end == text) {
        double values[4];
        EdgesOf(placeValue_, values);
        v = values[field];
    }
    // Whole percents: from 33.33 one step up is 34, down is 33.
    v = delta > 0 ? std::floor(v + 1e-9) + delta : std::ceil(v - 1e-9) + delta;
    const std::wstring next = json::NumberLiteral(v);
    placeFilling_ = true;
    ::SetWindowTextW(placeEdit_[field], next.c_str());
    placeFilling_ = false;
    placeDirty_[field] = true;
    ApplyPlacerFields();
}

LRESULT CALLBACK SettingsWindow::PlacerEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                                UINT_PTR, DWORD_PTR data) {
    SettingsWindow& self = Instance();
    const int field = static_cast<int>(data);
    switch (msg) {
    case WM_LBUTTONDOWN:
        self.SetPlacerTouch(MessageFromTouch());
        break;
    case WM_KEYDOWN:
        if (wParam == VK_RETURN) {
            // Enter takes typed values; with nothing typed it is the OK of
            // the window. Posted, because OK destroys this very control.
            if (std::any_of(std::begin(self.placeDirty_), std::end(self.placeDirty_),
                            [](bool d) { return d; })) {
                self.ApplyPlacerFields();
            } else if (self.placer_) {
                ::PostMessageW(self.placer_, WM_KEYDOWN, VK_RETURN, 0);
            }
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            if (std::any_of(std::begin(self.placeDirty_), std::end(self.placeDirty_),
                            [](bool d) { return d; })) {
                self.RevertPlacerFields();
            } else if (self.placer_) {
                ::PostMessageW(self.placer_, WM_KEYDOWN, VK_ESCAPE, 0);
            }
            return 0;
        }
        if (wParam == VK_UP || wParam == VK_DOWN) {
            self.StepPlacerField(field, wParam == VK_UP ? 1 : -1);
            return 0;
        }
        if (wParam == VK_TAB) {
            const bool back = ::GetKeyState(VK_SHIFT) < 0;
            const int next = (field + (back ? 3 : 1)) % 4;
            if (self.placeEdit_[next]) {
                ::SetFocus(self.placeEdit_[next]);
                ::SendMessageW(self.placeEdit_[next], EM_SETSEL, 0, -1);
            }
            return 0;
        }
        break;
    case WM_CHAR:
        // Handled on WM_KEYDOWN; swallow them here, or the edit beeps.
        if (wParam == L'\r' || wParam == 0x1B || wParam == L'\t') return 0;
        break;
    case WM_NCDESTROY:
        ::RemoveWindowSubclass(hwnd, &SettingsWindow::PlacerEditProc, 1);
        break;
    default:
        break;
    }
    return ::DefSubclassProc(hwnd, msg, wParam, lParam);
}

void SettingsWindow::PaintPlacer() {
    if (!placerTarget_) {
        RECT rc{};
        ::GetClientRect(placer_, &rc);
        const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            static_cast<float>(placerDpi_), static_cast<float>(placerDpi_));
        if (FAILED(d2d_->CreateHwndRenderTarget(
                props,
                D2D1::HwndRenderTargetProperties(
                    placer_, D2D1::SizeU(static_cast<UINT32>(rc.right), static_cast<UINT32>(rc.bottom))),
                placerTarget_.put()))) {
            return;
        }
        placerTarget_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        placerTarget_->CreateSolidColorBrush(theme_.text, placerBrush_.put());
        if (!placerBrush_) return;
    }

    // The drawing helpers work on target_ and brush_; lend them this window's.
    target_.Swap(placerTarget_);
    brush_.Swap(placerBrush_);

    target_->BeginDraw();
    target_->SetTransform(D2D1::Matrix3x2F::Identity());
    target_->Clear(placerMica_ ? D2D1::ColorF(0, 0, 0, 0) : theme_.background);
    const D2D1_SIZE_F size = target_->GetSize();

    // An accent frame, so the window reads as "the zone" and not as an app.
    StrokeRound(D2D1::RectF(0, 0, size.width, size.height), 0.0f, theme_.accent, 3.0f);

    auto centred = [&](const std::wstring& text, IDWriteTextFormat* format, float top, float h,
                       const D2D1_COLOR_F& color) {
        // Between the left and the right field.
        const float room = std::max(40.0f, size.width - 2.0f * (12.0f + PlaceFieldMetrics(placeTouch_).width() + 8.0f));
        const float w = std::min(TextWidth(text, format), room);
        const float cx = size.width / 2.0f;
        Text(text, format, D2D1::RectF(cx - w / 2.0f, top, cx + w / 2.0f + 1.0f, top + h), color);
    };

    // Buttons and fields are laid out by LayoutPlacer on every size change.
    const Target ok{Target::Control, 0};
    const Target cancel{Target::Control, 1};
    {
        const float w = TextWidth(L"OK", fmtBody_.get());
        const float cx = (placeOk_.left + placeOk_.right) / 2.0f;
        FillRound(placeOk_, kRadius, placePressed_ == ok ? theme_.textSecondary
                                                  : placeHover_ == ok  ? theme_.accentHover
                                                                       : theme_.accent);
        Text(L"OK", fmtBody_.get(), D2D1::RectF(cx - w / 2.0f, placeOk_.top, cx + w / 2.0f + 1.0f, placeOk_.bottom),
             theme_.onAccent);
    }
    PaintDropButton(placeCancel_, L"Cancel", true, placeHover_ == cancel, placePressed_ == cancel,
                    false, false);

    // The four number fields: a box the edit sits in, a step button on
    // each side. Left and right edges step with left and right chevrons,
    // top and bottom with up and down - always "less" on the left.
    {
        const COLORREF boxRef = PlaceBoxColor(theme_.dark);
        const D2D1_COLOR_F boxColor = D2D1::ColorF(GetRValue(boxRef) / 255.0f, GetGValue(boxRef) / 255.0f,
                                                   GetBValue(boxRef) / 255.0f, 1.0f);
        IDWriteTextFormat* arrows = placeTouch_ ? fmtIconLarge_.get() : fmtIcon_.get();
        for (int i = 0; i < 4; ++i) {
            const D2D1_RECT_F& b = placeBox_[i];
            FillRound(b, kRadius, boxColor);
            StrokeRound(b, kRadius, theme_.controlStroke);
            if (placeEdit_[i] && ::GetFocus() == placeEdit_[i]) {
                FillRound(D2D1::RectF(b.left + 1.0f, b.bottom - 2.0f, b.right - 1.0f, b.bottom), 1.0f,
                          theme_.accent);
            }
            const bool horizontal = i == 0 || i == 2;
            const wchar_t* glyphs[2] = {horizontal ? L"\xE76B" : L"\xE70E",
                                        horizontal ? L"\xE76C" : L"\xE70D"};
            const D2D1_RECT_F* rects[2] = {&placeLess_[i], &placeMore_[i]};
            for (int k = 0; k < 2; ++k) {
                const Target t{Target::Control, kPlaceStepBase + 2 * i + k};
                const D2D1_RECT_F& r = *rects[k];
                FillRound(r, kRadius, placePressed_ == t ? theme_.controlPressed
                                      : placeHover_ == t ? theme_.controlHover
                                                         : theme_.control);
                StrokeRound(r, kRadius, theme_.controlStroke);
                const float w = TextWidth(glyphs[k], arrows);
                const float gx = (r.left + r.right) / 2.0f;
                Text(glyphs[k], arrows, D2D1::RectF(gx - w / 2.0f, r.top, gx + w / 2.0f + 1.0f, r.bottom),
                     placePressed_ == t ? theme_.textSecondary : theme_.text);
            }
        }
    }

    // The text block, centred in what is left above the buttons.
    const layoutedit::LayoutText* l = Editing();
    const std::wstring title = placeZone_ >= 0 ? L"Zone " + std::to_wstring(placeZone_ + 1)
                                               : std::wstring(L"New zone");
    std::wstring readout = L"Not on a screen";
    if (placeValid_) {
        // The edges are in the fields; the size is what they add up to.
        readout = L"Size " + json::NumberLiteral(placeValue_.width) + L" × " +
                  json::NumberLiteral(placeValue_.height) + L" %";
    }
    // The text block sits between the four fields.
    const float textTop = placeField_[1].bottom + 4.0f;
    const float avail = std::min(placeField_[3].top, placeOk_.top) - 4.0f - textTop;
    const bool roomy = avail >= 150.0f;
    const float block = roomy ? 44.0f + 24.0f + 24.0f + 20.0f + 28.0f : 44.0f + 24.0f;
    float y = textTop + std::max(0.0f, (avail - block) / 2.0f);
    centred(title, fmtTitle_.get(), y, 44.0f, theme_.text);
    y += 44.0f;
    if (roomy) {
        centred(l ? l->name : std::wstring(), fmtBody_.get(), y, 24.0f, theme_.textSecondary);
        y += 24.0f;
    }
    centred(readout, fmtBodyStrong_.get(), y, 24.0f, theme_.text);
    y += 24.0f;
    if (roomy) {
        centred(placeMonitor_, fmtCaption_.get(), y, 20.0f, theme_.textSecondary);
        y += 28.0f;
        centred(L"Move and resize this window, or type the values in percent.", fmtCaption_.get(), y,
                20.0f, theme_.textSecondary);
    }

    const HRESULT hr = target_->EndDraw();
    target_.Swap(placerTarget_);
    brush_.Swap(placerBrush_);
    if (hr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        placerBrush_.Reset();
        placerTarget_.Reset();
        ::InvalidateRect(placer_, nullptr, FALSE);
    }
}

LRESULT CALLBACK SettingsWindow::PlacerProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    return Instance().HandlePlacer(hwnd, msg, wParam, lParam);
}

LRESULT SettingsWindow::HandlePlacer(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) placer_ = hwnd;
    if (hwnd != placer_) return ::DefWindowProcW(hwnd, msg, wParam, lParam);

    auto hit = [&](LPARAM lp) {
        const float scale = 96.0f / static_cast<float>(placerDpi_);
        const D2D1_POINT_2F pt = D2D1::Point2F(static_cast<float>(GET_X_LPARAM(lp)) * scale,
                                               static_cast<float>(GET_Y_LPARAM(lp)) * scale);
        if (Contains(placeOk_, pt)) return Target{Target::Control, 0};
        if (Contains(placeCancel_, pt)) return Target{Target::Control, 1};
        for (int i = 0; i < 4; ++i) {
            if (Contains(placeLess_[i], pt)) return Target{Target::Control, kPlaceStepBase + 2 * i};
            if (Contains(placeMore_[i], pt)) return Target{Target::Control, kPlaceStepBase + 2 * i + 1};
        }
        return Target{};
    };
    // A step button: which field, and which way.
    auto step = [&](const Target& t) {
        const int k = t.index - kPlaceStepBase;
        StepPlacerField(k / 2, k % 2 == 1 ? 1 : -1);
    };

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        ::BeginPaint(hwnd, &ps);
        PaintPlacer();
        ::EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        if (placerTarget_) placerTarget_->Resize(D2D1::SizeU(LOWORD(lParam), HIWORD(lParam)));
        LayoutPlacer();
        UpdatePlacerReadout();
        return 0;
    case WM_ENTERSIZEMOVE:
        // Hands on the window: typed but not applied values give way.
        for (bool& d : placeDirty_) d = false;
        return 0;
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        const COLORREF back = PlaceBoxColor(theme_.dark);
        if (!placeEditBrush_ || placeEditBrushDark_ != theme_.dark) {
            if (placeEditBrush_) ::DeleteObject(placeEditBrush_);
            placeEditBrush_ = ::CreateSolidBrush(back);
            placeEditBrushDark_ = theme_.dark;
        }
        ::SetTextColor(dc, theme_.dark ? RGB(255, 255, 255) : RGB(0, 0, 0));
        ::SetBkColor(dc, back);
        return reinterpret_cast<LRESULT>(placeEditBrush_);
    }
    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        if (id >= kPlaceEditId && id < kPlaceEditId + 4) {
            const int field = id - kPlaceEditId;
            if (HIWORD(wParam) == EN_CHANGE && !placeFilling_) placeDirty_[field] = true;
            if (HIWORD(wParam) == EN_KILLFOCUS && placeDirty_[field]) ApplyPlacerFields();
            // The accent line under the focused box.
            if (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS) {
                ::InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        break;
    }
    case WM_MOVE:
        UpdatePlacerReadout();
        return 0;
    case WM_DPICHANGED: {
        placerDpi_ = HIWORD(wParam);
        if (placerTarget_) {
            placerTarget_->SetDpi(static_cast<float>(placerDpi_), static_cast<float>(placerDpi_));
        }
        ThemePlacerFields();  // the font follows the DPI
        const auto* r = reinterpret_cast<const RECT*>(lParam);
        ::SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                       SWP_NOZORDER | SWP_NOACTIVATE);
        LayoutPlacer();
        return 0;
    }
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
        ::TrackMouseEvent(&tme);
        {
            // A mouse that really moves means the mouse is in use again.
            // Moves Windows sends when the window slides under a resting
            // pointer do not count.
            static POINT lastPos{-32768, -32768};
            const DWORD pos = ::GetMessagePos();
            const POINT now{GET_X_LPARAM(pos), GET_Y_LPARAM(pos)};
            if (!MessageFromTouch() && (now.x != lastPos.x || now.y != lastPos.y) &&
                lastPos.x != -32768) {
                SetPlacerTouch(false);
            }
            lastPos = now;
        }
        const Target t = hit(lParam);
        if (t != placeHover_) {
            placeHover_ = t;
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        placeHover_ = Target{};
        ::InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        ::SetFocus(hwnd);  // out of a field, which applies what was typed
        if (placeTouch_ != MessageFromTouch()) {
            // The look changes under the pointer; this press only switches
            // it, or it might land on a button that just moved there.
            SetPlacerTouch(MessageFromTouch());
            return 0;
        }
        placePressed_ = hit(lParam);
        placeHover_ = placePressed_;  // a finger brings no hover first
        if (placePressed_.type != Target::None) ::SetCapture(hwnd);
        if (placePressed_.index >= kPlaceStepBase) {
            // Steps on press, then repeats while held - like a spinner.
            step(placePressed_);
            ::SetTimer(hwnd, kPlaceRepeatTimer, kPlaceRepeatFirst, nullptr);
        }
        ::InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_TIMER:
        if (wParam == kPlaceRepeatTimer) {
            if (placePressed_.index >= kPlaceStepBase && placeHover_ == placePressed_) {
                step(placePressed_);
                ::SetTimer(hwnd, kPlaceRepeatTimer, kPlaceRepeatNext, nullptr);
            } else if (placePressed_.type == Target::None) {
                ::KillTimer(hwnd, kPlaceRepeatTimer);
            }
            return 0;
        }
        break;
    case WM_LBUTTONUP: {
        ::KillTimer(hwnd, kPlaceRepeatTimer);
        const Target was = placePressed_;
        placePressed_ = Target{};
        if (::GetCapture() == hwnd) ::ReleaseCapture();
        const Target t = hit(lParam);
        ::InvalidateRect(hwnd, nullptr, FALSE);
        if (t.type != Target::None && t == was && t.index < kPlaceStepBase) ClosePlacer(t.index == 0);
        return 0;
    }
    case WM_KEYDOWN:
        if (wParam == VK_RETURN) {
            ClosePlacer(true);
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            ClosePlacer(false);
            return 0;
        }
        break;
    case WM_CLOSE:
        ClosePlacer(false);
        return 0;
    case WM_DESTROY:
        placerBrush_.Reset();
        placerTarget_.Reset();
        placer_ = nullptr;
        for (HWND& e : placeEdit_) e = nullptr;  // children go with it
        if (placeFont_) ::DeleteObject(placeFont_);
        placeFont_ = nullptr;
        if (placeEditBrush_) ::DeleteObject(placeEditBrush_);
        placeEditBrush_ = nullptr;
        placeHMonitor_ = nullptr;
        if (hwnd_) ::EnableWindow(hwnd_, TRUE);
        return 0;
    default:
        break;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

// --- Input -----------------------------------------------------------------

D2D1_POINT_2F SettingsWindow::ToDip(LPARAM lParam) const {
    const float scale = 96.0f / static_cast<float>(dpi_);
    return D2D1::Point2F(static_cast<float>(GET_X_LPARAM(lParam)) * scale,
                         static_cast<float>(GET_Y_LPARAM(lParam)) * scale);
}

Target SettingsWindow::HitTest(D2D1_POINT_2F pt) const {
    if (Contains(backRect_, pt)) return Target{Target::Back, 0};
    if (pt.x < kNavWidth) {
        for (size_t i = 0; i < pages_.size(); ++i) {
            const float y = kNavTop + static_cast<float>(i) * (kNavItemHeight + kNavItemGap);
            if (Contains(D2D1::RectF(kNavMargin, y, kNavWidth - kNavMargin, y + kNavItemHeight), pt)) {
                return Target{Target::Nav, static_cast<int>(i)};
            }
        }
        return Target{};
    }
    if (pt.y < kCardsTop - 12.0f) return Target{};

    const D2D1_POINT_2F page = D2D1::Point2F(pt.x, pt.y + scroll_);
    if ((!fileError_.empty() || !writeError_.empty()) && Contains(infoButton_, page)) {
        return Target{Target::InfoButton, 0};
    }
    if (pages_[page_].layouts) {
        // First match wins: buttons are registered before the card under them.
        for (const Region& r : regions_) {
            if (Contains(r.rect, page)) return r.target;
        }
        return Target{};
    }
    const auto& items = pages_[page_].items;
    for (size_t i = 0; i < items.size(); ++i) {
        const Item& item = items[i];
        if (item.kind == Kind::Header || !IsEnabled(item)) continue;
        if (Contains(Inset(item.control, -2.0f), page)) {
            return Target{Target::Control, static_cast<int>(i)};
        }
    }
    return Target{};
}

void SettingsWindow::SetHover(const Target& t) {
    if (t == hover_) return;
    hover_ = t;
    Invalidate();
}

void SettingsWindow::SelectPage(int page) {
    if (page < 0 || page >= static_cast<int>(pages_.size())) return;
    StopRecording(false);
    hint_.clear();
    CommitName();
    if (page != page_) {
        page_ = page;
        scroll_ = 0.0f;
        CloseEditor();
        regions_.clear();
    }
    Invalidate();
}

void SettingsWindow::Activate(const Target& t) {
    switch (t.type) {
    case Target::Nav:
        SelectPage(t.index);
        break;
    case Target::InfoButton:
        ConfigStore::Instance().OpenInEditor();
        break;
    case Target::LayoutOpen: case Target::LayoutUp: case Target::LayoutDown:
    case Target::LayoutDelete: case Target::LayoutAdd: case Target::Back:
    case Target::NameBox: case Target::AllMonitors: case Target::MonitorToggle:
    case Target::Tool: case Target::DeleteLayout:
    case Target::TreeRow: case Target::ZoneForward: case Target::ZoneBackward: case Target::ZoneEdit:
    case Target::OverlapChoice:
        ActivateLayouts(t);
        break;
    case Target::Control: {
        Item& item = pages_[page_].items[static_cast<size_t>(t.index)];
        if (!IsEnabled(item)) break;
        switch (item.kind) {
        case Kind::Toggle: SetToggle(t.index, !item.on); break;
        case Kind::Choice: ChooseFromMenu(t.index); break;
        case Kind::Hotkey:
            if (recording_ == t.index) {
                StopRecording(false);
            } else {
                recording_ = t.index;
                hint_.clear();
                focus_ = t;
                Invalidate();
            }
            break;
        case Kind::Action:
            if (item.action == ActionId::OpenFile) ConfigStore::Instance().OpenInEditor();
            break;
        default:
            break;
        }
        break;
    }
    default:
        break;
    }
}

void SettingsWindow::ScrollBy(float dy) {
    const float maxScroll = std::max(0.0f, contentHeight_ - size_.height);
    const float next = std::clamp(scroll_ + dy, 0.0f, maxScroll);
    if (next != scroll_) {
        scroll_ = next;
        Invalidate();
    }
}

void SettingsWindow::ScrollIntoView(const Item& item) {
    if (item.card.top - scroll_ < kCardsTop) {
        ScrollBy(item.card.top - kCardsTop - scroll_);
    } else if (item.card.bottom - scroll_ > size_.height - 8.0f) {
        ScrollBy(item.card.bottom - (size_.height - 8.0f) - scroll_);
    }
}

std::vector<Target> SettingsWindow::FocusOrder() const {
    // Like NavigationView: the selected navigation item is one tab stop,
    // the arrow keys move within the list; then every control of the page.
    std::vector<Target> order;
    order.push_back(Target{Target::Nav, page_});
    if (backRect_.right > backRect_.left) order.push_back(Target{Target::Back, 0});
    if (!fileError_.empty() || !writeError_.empty()) order.push_back(Target{Target::InfoButton, 0});
    for (const Region& r : regions_) {
        if (r.focusable) order.push_back(r.target);
    }
    const auto& items = pages_[page_].items;
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i].kind != Kind::Header && IsEnabled(items[i])) {
            order.push_back(Target{Target::Control, static_cast<int>(i)});
        }
    }
    return order;
}

void SettingsWindow::MoveFocus(bool forward) {
    const std::vector<Target> order = FocusOrder();
    if (order.empty()) return;
    Target current = focus_;
    if (current.type == Target::Nav) current.index = page_;
    auto it = std::find(order.begin(), order.end(), current);
    size_t pos = 0;
    if (it == order.end()) {
        pos = forward ? 0 : order.size() - 1;
    } else {
        const size_t at = static_cast<size_t>(it - order.begin());
        pos = forward ? (at + 1) % order.size() : (at + order.size() - 1) % order.size();
    }
    focus_ = order[pos];
    focusVisible_ = true;
    if (focus_.type == Target::Control) {
        ScrollIntoView(pages_[page_].items[static_cast<size_t>(focus_.index)]);
    }
    for (const Region& r : regions_) {
        if (r.target == focus_) {
            Item probe;
            probe.card = r.rect;
            ScrollIntoView(probe);
            break;
        }
    }
    Invalidate();
}

bool SettingsWindow::OnKey(WPARAM vk, bool system) {
    if (nameEditing_ && !system && OnNameKey(vk)) return true;
    if (recording_ >= 0) {
        const int index = recording_;
        if (vk == VK_ESCAPE) {
            StopRecording(true);
            return true;
        }
        if (vk == VK_BACK || vk == VK_DELETE) {
            StopRecording(true);
            SetHotkey(index, L"");
            return true;
        }
        if (vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT || vk == VK_LWIN ||
            vk == VK_RWIN || vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_LMENU ||
            vk == VK_RMENU || vk == VK_LSHIFT || vk == VK_RSHIFT) {
            return true;  // wait for the actual key
        }

        HotkeyChord chord;
        chord.key = static_cast<unsigned>(vk);
        if (::GetKeyState(VK_CONTROL) & 0x8000) chord.modifiers |= kHotkeyCtrl;
        if (::GetKeyState(VK_MENU) & 0x8000) chord.modifiers |= kHotkeyAlt;
        if (::GetKeyState(VK_SHIFT) & 0x8000) chord.modifiers |= kHotkeyShift;
        if ((::GetKeyState(VK_LWIN) & 0x8000) || (::GetKeyState(VK_RWIN) & 0x8000)) {
            chord.modifiers |= kHotkeyWin;
        }

        // Round trip through the parser: only what the file can say is accepted.
        const std::wstring text = FormatHotkey(chord);
        HotkeyChord parsed;
        std::wstring error;
        if (chord.modifiers == 0) {
            hint_ = L"Add Ctrl, Alt, Shift or Win";
        } else if (text.empty() || !ParseHotkey(text, parsed, &error) || !(parsed == chord)) {
            hint_ = L"This key cannot be used";
        } else {
            hint_.clear();
            StopRecording(true);
            SetHotkey(index, text);
        }
        Invalidate();
        return true;
    }
    if (system) return false;

    if (vk == 'Z' && editSet_ >= 0 && (::GetKeyState(VK_CONTROL) & 0x8000) &&
        !(::GetKeyState(VK_MENU) & 0x8000)) {
        Undo();
        return true;
    }

    switch (vk) {
    case VK_TAB:
        MoveFocus((::GetKeyState(VK_SHIFT) & 0x8000) == 0);
        return true;
    case VK_UP:
    case VK_DOWN:
        if (focus_.type == Target::Nav) {
            const int next = page_ + (vk == VK_DOWN ? 1 : -1);
            if (next >= 0 && next < static_cast<int>(pages_.size())) {
                SelectPage(next);
                focus_ = Target{Target::Nav, page_};
                focusVisible_ = true;
            }
        } else {
            MoveFocus(vk == VK_DOWN);
        }
        return true;
    case VK_SPACE:
    case VK_RETURN:
        if (focus_.type != Target::None) {
            focusVisible_ = true;
            Activate(focus_);
        }
        return true;
    case VK_PRIOR: ScrollBy(-(size_.height - kCardsTop) * 0.9f); return true;
    case VK_NEXT:  ScrollBy((size_.height - kCardsTop) * 0.9f); return true;
    case VK_HOME:  ScrollBy(-contentHeight_); return true;
    case VK_END:   ScrollBy(contentHeight_); return true;
    case VK_ESCAPE:
        // In the layout editor Esc goes back to the list, like the breadcrumb.
        if (editSet_ >= 0) {
            CloseEditor();
            return true;
        }
        ::DestroyWindow(hwnd_);
        return true;
    default:
        return false;
    }
}

// --- Window procedure ------------------------------------------------------

LRESULT CALLBACK SettingsWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SettingsWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<SettingsWindow*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<SettingsWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!self) return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    if (msg == WM_NCDESTROY) {
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    return self->Handle(hwnd, msg, wParam, lParam);
}

LRESULT SettingsWindow::Handle(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        ::BeginPaint(hwnd_, &ps);
        Paint();
        ::EndPaint(hwnd_, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;  // Direct2D paints everything

    case WM_SIZE:
        if (target_) {
            target_->Resize(D2D1::SizeU(LOWORD(lParam), HIWORD(lParam)));
        }
        Invalidate();
        return 0;

    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        RECT frame{0, 0, MulDiv(static_cast<int>(kMinWidth), dpi_, 96),
                   MulDiv(static_cast<int>(kMinHeight), dpi_, 96)};
        ::AdjustWindowRectEx(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0);
        info->ptMinTrackSize.x = frame.right - frame.left;
        info->ptMinTrackSize.y = frame.bottom - frame.top;
        return 0;
    }

    case WM_DPICHANGED: {
        dpi_ = HIWORD(wParam);
        if (target_) target_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        ::SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                       suggested->right - suggested->left, suggested->bottom - suggested->top,
                       SWP_NOZORDER | SWP_NOACTIVATE);
        Invalidate();
        return 0;
    }

    case WM_SETTINGCHANGE:
        // Light/dark app mode switched while the window is open.
        if (lParam && ::lstrcmpiW(reinterpret_cast<const wchar_t*>(lParam), L"ImmersiveColorSet") == 0) {
            ApplyTheme();
        }
        // Keyboard attached or detached on a convertible.
        if (lParam && ::lstrcmpiW(reinterpret_cast<const wchar_t*>(lParam), L"ConvertibleSlateMode") == 0) {
            SetPlacerTouch(SlateWithTouch());
        }
        return 0;

    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
        // High contrast on or off: the backdrop goes or comes back.
        ApplyBackdrop();
        ApplyTheme();
        return 0;

    case WM_DWMCOLORIZATIONCOLORCHANGED:
        ApplyTheme();  // new accent colour
        return 0;

    case WM_MOUSEMOVE: {
        if (!trackingLeave_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            trackingLeave_ = ::TrackMouseEvent(&tme) != FALSE;
        }
        SetHover(HitTest(ToDip(lParam)));
        return 0;
    }

    case WM_MOUSELEAVE:
        trackingLeave_ = false;
        SetHover(Target{});
        return 0;

    case WM_LBUTTONDOWN: {
        lastPointerTouch_ = MessageFromTouch();  // the placement window opens in that look
        const Target t = HitTest(ToDip(lParam));
        if (nameEditing_ && t.type != Target::NameBox) CommitName();
        if (deleteArmed_.type != Target::None && t != deleteArmed_) {
            deleteArmed_ = Target{};
            Invalidate();
        }
        if (t.type == Target::Canvas) {
            const D2D1_POINT_2F pt = ToDip(lParam);
            focusVisible_ = false;
            CanvasDown(D2D1::Point2F(pt.x, pt.y + scroll_));
            ::SetCapture(hwnd_);
            return 0;
        }
        if (recording_ >= 0 && !(t.type == Target::Control && t.index == recording_)) {
            StopRecording(false);
        }
        focusVisible_ = false;
        pressed_ = t;
        if (t.type != Target::None) {
            focus_ = t;
            ::SetCapture(hwnd_);
        }
        Invalidate();
        return 0;
    }

    case WM_LBUTTONUP: {
        if (clickZone_ >= 0) {
            // A click on a zone of the preview: place it with a real window.
            if (::GetCapture() == hwnd_) ::ReleaseCapture();
            const int zone = clickZone_;
            clickZone_ = -1;
            OpenPlacer(clickMonitor_, zone);
            return 0;
        }
        // Read the pressed target before releasing the capture: ReleaseCapture
        // sends WM_CAPTURECHANGED synchronously, and that clears pressed_.
        const Target was = pressed_;
        pressed_ = Target{};
        if (::GetCapture() == hwnd_) ::ReleaseCapture();
        const Target t = HitTest(ToDip(lParam));
        Invalidate();
        if (t.type != Target::None && t == was) Activate(t);
        return 0;
    }

    case WM_CAPTURECHANGED:
        if (pressed_.type != Target::None) {
            pressed_ = Target{};
            Invalidate();
        }
        return 0;

    case WM_GESTURE: {
        GESTUREINFO gi{};
        gi.cbSize = sizeof(gi);
        const HGESTUREINFO handle = reinterpret_cast<HGESTUREINFO>(lParam);
        if (!::GetGestureInfo(handle, &gi) || gi.dwID != GID_PAN) break;
        if (gi.dwFlags & GF_BEGIN) {
            panning_ = true;
            panLastY_ = gi.ptsLocation.y;
            // The finger that started the pan may have pressed something or
            // touched a zone first; a scroll is not a click.
            pressed_ = Target{};
            clickZone_ = -1;
            if (::GetCapture() == hwnd_) ::ReleaseCapture();
            SetHover(Target{});
        } else if (panning_) {
            // Inertia keeps sending pan messages after the finger is gone.
            const LONG dy = gi.ptsLocation.y - panLastY_;
            panLastY_ = gi.ptsLocation.y;
            if (dy != 0) ScrollBy(-static_cast<float>(dy) * 96.0f / static_cast<float>(dpi_));
        }
        if (gi.dwFlags & GF_END) panning_ = false;
        ::CloseGestureInfoHandle(handle);
        return 0;
    }

    case WM_MOUSEWHEEL:
        ScrollBy(-static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA * kWheelStep);
        // The content moved under the pointer.
        {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ::ScreenToClient(hwnd_, &pt);
            SetHover(HitTest(ToDip(MAKELPARAM(pt.x, pt.y))));
        }
        return 0;

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (OnKey(wParam, msg == WM_SYSKEYDOWN)) return 0;
        break;

    case WM_SYSCHAR:
    case WM_CHAR:
        // While recording, Alt+letter must not beep or open the system menu.
        if (recording_ >= 0) return 0;
        if (msg == WM_CHAR && nameEditing_) {
            OnNameChar(static_cast<wchar_t>(wParam));
            return 0;
        }
        break;

    case WM_SETCURSOR:
        // A hand over the preview, an I-beam over the name.
        if (LOWORD(lParam) == HTCLIENT && pages_[page_].layouts && editSet_ >= 0) {
            POINT pt{};
            ::GetCursorPos(&pt);
            ::ScreenToClient(hwnd_, &pt);
            const D2D1_POINT_2F dip = ToDip(MAKELPARAM(pt.x, pt.y));
            const D2D1_POINT_2F page = D2D1::Point2F(dip.x, dip.y + scroll_);
            size_t preview = 0;
            if (PreviewAt(page, preview)) {
                ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));  // a click opens the zone
                return TRUE;
            }
            if (HitTest(dip).type == Target::NameBox) {
                ::SetCursor(::LoadCursorW(nullptr, IDC_IBEAM));
                return TRUE;
            }
        }
        break;

    case WM_TIMER:
        if (wParam == kDisarmTimer) {
            ::KillTimer(hwnd_, kDisarmTimer);
            deleteArmed_ = Target{};
            Invalidate();
            return 0;
        }
        break;

    case WM_KILLFOCUS:
        StopRecording(false);
        CommitName();
        return 0;

    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS;

    case WM_DESTROY:
        DiscardTarget();
        hwnd_ = nullptr;
        recording_ = -1;
        nameEditing_ = false;
        editSet_ = editIndex_ = -1;
        regions_.clear();
        deleteArmed_ = Target{};
        writeError_.clear();
        hint_.clear();
        WRITE_INFO_LOG(L"Settings window closed");
        return 0;

    default:
        break;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

void ShowSettingsWindow(HINSTANCE instance, HWND controller) {
    SettingsWindow::Instance().Show(instance, controller);
}

void SettingsWindowConfigReloaded() {
    SettingsWindow::Instance().ConfigReloaded();
}

bool IsSettingsWindow(HWND window) {
    if (!window) return false;
    wchar_t cls[64] = {};
    ::GetClassNameW(window, cls, ARRAYSIZE(cls));
    return ::lstrcmpiW(cls, kClassName) == 0 || ::lstrcmpiW(cls, kPlacerClass) == 0;
}

}  // namespace mfly
