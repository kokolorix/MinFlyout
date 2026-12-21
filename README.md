# MinFlyout

A system-wide flyout above the **minimize** button – the counterpart to the Snap Layouts
that Windows shows above the maximize button. Pure Win32/C++20, GDI rendering, no third-party
libraries. The flyout previews the monitors with their configured zones; the layouts
live in a JSONC file in the user profile and can be tied to particular screens. Beside
the zones it can resize a window a step at a time — from the border, the wheel, a hotkey
or its own toolbar.

## How it works

```
[hook thread]                 [controller UI thread]
WH_MOUSE_LL ──PostMessage──▶  HandleMouseMove()
(does NOTHING but post)        ├─ WindowFromPoint + GetAncestor(GA_ROOT)
                               ├─ ask:     WM_NCHITTEST == HTMINBUTTON
                               │           then edge search => button rect
                               │           (gated by nothing of ours)
                               ├─ else, and only inside the caption button
                               │  region: compute from the DWM block, the
                               │  title bar strip or the frame
                               ├─ hover delay  ──▶  monitors + layouts + items
                               └─ FlyoutWindow::Show(content, buttonRect, dpi)
```

Key points:

* **No DLL injection, no CBT hooks.** Nothing is loaded into a foreign process. Detection asks
  through `WM_NCHITTEST` via `SendMessageTimeout` (`SMTO_ABORTIFHUNG`), the documented
  interface that Windows itself uses to evaluate the caption buttons, and otherwise reads
  public window data.
* **The button rect** is determined by searching outward from the cursor in all four
  directions for how far `HTMINBUTTON` still applies – first coarsely (4 px steps), then
  refined by binary search. This works regardless of theme, DPI and window border width.
* **And where nobody answers, the position is computed** instead – from the caption button
  block DWM reports, from the title bar strip, or in the end from the visible frame and the
  system caption height. See [How the button is located](#how-the-button-is-located).
* **Hooks run in their own thread** (`HookThread`). Low-level hooks are processed
  synchronously in the input path; if the same thread sent `SendMessageTimeout` to a hung
  window, the mouse would stutter system-wide and Windows would disable the hook after
  `LowLevelHooksTimeout`. The callbacks therefore do nothing but `PostMessage`.
* **The flyout never activates itself** (`WS_EX_NOACTIVATE` + `MA_NOACTIVATE`); the target
  window keeps the focus.
* **Flush edges.** When a zone is applied, the invisible shadow border from
  `DWMWA_EXTENDED_FRAME_BOUNDS` is subtracted – otherwise a gap opens up between two windows
  placed side by side.
* **The target monitor is explicit.** A zone click carries the `HMONITOR` it was drawn for, so
  moving a window to another screen and sizing it there is a single `SetWindowPos`.

## Configuration

On first start `%APPDATA%\MinFlyout\config.jsonc` is created with a commented template.
The format is JSONC – comments and trailing commas are allowed:

```jsonc
{
  "hoverDelayMs": 350,       // hover delay before opening
  "closeGraceMs": 260,       // grace period before closing
  "showBuiltinItems": true,  // show minimize, notification area, ... below the layouts
  "useWorkArea": true,       // compute percentages without the taskbar
  "showAllMonitors": true,   // offer every screen, not just the current one
  "uiScale": 1.0,            // size factor of the flyout, on top of the DPI scaling
  "openHotkey": "Ctrl+Alt+Z", // open the flyout for the active window; "" = off
  "buttonDetection": "auto", // ask the window, compute when it stays silent
  "checkForUpdates": true,   // look for a newer release on GitHub now and then

  "layouts": [
    {
      "name": "Halves",
      "zones": [
        { "left":  0, "top": 0, "width": 50, "height": 100 },
        { "left": 50, "top": 0, "width": 50, "height": 100 },
      ],
    },
    {
      "name": "Large + two",
      "monitors": [ "3840x2160" ],   // only offered on the wide screen
      "zones": [
        { "left":  0, "top":  0, "width": 66, "height": 100 },
        { "left": 66, "top":  0, "width": 34, "height":  50 },
        { "left": 66, "top": 50, "width": 34, "height":  50 },
      ],
    },
  ],
}
```

A **layout** is drawn as a miniature of the monitor, each of its **zones** as a tile inside
it. All four zone values are percentages of the monitor the miniature stands for.

A zone may reach beyond its monitor: negative values, or `left + width` / `top + height`
beyond 100, put part of the window on the neighbouring screen —
`{ "left": -10, "top": 0, "width": 60, "height": 100 }` starts a tenth of a screen to the left.
Allowed are `left`/`top` −400…99 and `width`/`height` 1…500; at least 1 % of each axis has to
stay on the zone's own monitor. The overhang is measured in the size of *that* monitor, not of
the neighbour. The miniature only draws the part on its own screen; such a tile touches the
frame of the miniature on the side where it runs over. Note that Windows assigns a window to
the monitor holding its larger part — a DPI-aware application landing mostly on a screen with
a different scale factor may resize itself afterwards. The touch trigger field stays on screen
(0…99 / 1…100).

| Field | Meaning |
|---|---|
| `name` | caption below the miniature |
| `zones` | the tiles: `left`, `top`, `width`, `height`, each in percent |
| `monitors` | which screens the layout is offered on – omit it for all of them |
| `showAllMonitors` | `true` draws one row per monitor, `false` only the current one |
| `useWorkArea` | `true` leaves the taskbar out of the reference area |

Zones are meant to tile the screen without overlapping, the way the Windows snap layouts do —
but nothing enforces that. Where zones do overlap (halves and thirds in one layout, say), the
layout's `overlap` key decides which one a point means. Later zones in the list are drawn in
front of earlier ones.

| `overlap` | Flyout | Touch overlay |
|---|---|---|
| `"smallest"` (default) | the smallest zone under the cursor wins, so a small tile drawn on top of a large one stays reachable | the same |
| `"front"` | the front zone wins, the way it is drawn | the same |
| `"stack"` | the front zone is highlighted with a badge *k/n*; the **mouse wheel** pages through the zones under the cursor | a **stack picker** opens above the finger: one miniature per covered zone, front first, numbered. Move the finger onto an entry to pick it and let go anywhere in the picker — or on the way there — to drop the window into that zone |

The settings window offers the same three choices per layout under *When zones overlap*.

### Making the flyout bigger

Windows sizes the flyout for the resolution of the screen, which on a small panel means
small — correct in millimetres, and awkward to hit. `"uiScale"` multiplies that:

```jsonc
  "uiScale": 1.4,
```

The factor is folded into the DPI the flyout is laid out for, and every metric of it
already goes through that DPI. So fonts, paddings, corner radii and the miniatures grow
together and nothing can be pulled out of proportion — it is the same multiplication a
higher-resolution screen would apply. Accepted range is 0.75 to 3; values below 1 shrink
it.

A factor is a wish, not an instruction. On the very screen it is meant for it may ask
for more room than there is, so after measuring, the flyout compares itself with the
work area and walks the factor back until it fits — but never below 1.0, so asking for a
larger flyout can never hand you a smaller one. In a build with logging compiled in, a
reduction says so in the log.

The touch overlay has no such setting: its trigger field and zones are given in percent
of the screen, so they are already as large as the screen is.

If the `layouts` section is missing entirely, five built-in layouts are used (halves, thirds,
large + two, quarters, full screen). An explicitly empty list `[]` hides the miniature area
and leaves only the text items.

### Opening the flyout from the keyboard

**Ctrl+Alt+Z** opens the flyout for the active window, below its minimize button — as if the
pointer had rested there. The button is located the way the detection computes it for windows
that do not answer the hit test; a window without a minimize button gets the flyout below the
middle of its title bar. The same keys again, `ESC`, a click elsewhere or switching to another
window close it; where the pointer happens to be does not matter.

The combination is set with `"openHotkey"`: modifiers `Ctrl`, `Alt`, `Shift`, `Win`, keys
`A`–`Z`, `0`–`9`, `F1`–`F24`, `Space`, `Enter`, `Tab`, `Insert`, `Delete`, `Home`, `End`,
`PageUp`, `PageDown` and the arrows (German names like `Strg`, `Leertaste` or `Entf` work
too). Anything but a function key needs Ctrl, Alt or Win, and `Esc` is refused. `""` switches
the hotkey off. If another program already holds the combination, a balloon says so after the
reload — the tray menu entry *Open flyout for the active window* keeps working, and through
**Win+B**, the arrow keys and Enter it needs no mouse either. Opening the tray menu puts the
taskbar in front, so the menu acts on the window that was in front before; MinFlyout keeps
track of it through a WinEvent hook on `EVENT_SYSTEM_FOREGROUND`.

### Moving through the flyout with the keyboard

The flyout never takes the focus — the window below keeps it — so its keys come through the
keyboard hook that is installed while it is open:

| Key | Effect |
|---|---|
| `Tab` / `Shift+Tab` | next / previous monitor; the resize toolbar and the text items are stops too, and it wraps around |
| `→` `↓` / `←` `↑` | next / previous element within that stop, wrapping around |
| `Home` / `End` | first / last element |
| `Enter` / `Space` | choose the highlighted element, exactly as a click would |
| `Esc` | close |

Opened from the keyboard, the first zone of the monitor the window is on is highlighted right
away. Opened by hovering, nothing is: the first arrow or `Tab` shows where the focus is, and
only from then on do `Enter` and `Space` belong to the flyout — so one that merely popped up
under a resting pointer does not eat the Enter meant for the window below. `Tab` from one
monitor to the next keeps the position: the left half on screen 1 becomes the left half on
screen 2. Keyboard focus and mouse hover are one highlight; whichever moved last wins.

Keys with `Ctrl`, `Alt` or `Win` held are left alone, so `Alt+Tab` and the resize hotkeys keep
working — let go of `Ctrl+Alt` after opening before using the arrows.

### Writing a zone down without counting pixels

Guessing percentages for a zone is tedious, so there is a hotkey for it. Drag a window to
where it belongs, size it by hand, and press **Ctrl+Alt+F11** — the line

```jsonc
        { "left": 2.03, "top": 65.74, "width": 96.15, "height": 28.7 },
```

is on the clipboard, indented and with the trailing comma already in place, ready to be pasted
between two zones. A balloon shows what was copied. The tray menu entry *Copy zone of the
active window* does the same for the window that was in front when the menu opened, which is
the way out when Ctrl+Alt+F11 already belongs to something else.

Measured is the **foreground window**; if that one cannot be measured — our own flyout has the
focus, the window is minimized — the window under the cursor is used instead. What gets
measured is the *visible* frame, the same rectangle `ApplyZone` positions, so the invisible
shadow border cancels out and pasting the line back reproduces the window exactly. The
reference area follows `useWorkArea`, so the numbers mean the same thing they do everywhere
else in the file.

Values are rounded to two decimals with trailing zeros dropped, and limited to the ranges the
parser accepts (`left`/`top` −400…99, `width`/`height` 1…500). A window hanging over the edge
of its screen is captured as it is, with values below 0 or beyond 100, so pasting the line
back reproduces the overhang.

### Dragging a window into a zone by finger

A finger has no hover, and the minimize button is around 11 pixels wide at 100 % —
the flyout is out of reach on a tablet. So touch gets a second route that starts from
something a finger is good at: picking a window up and carrying it.

Drag a window by its title bar. A field appears in the middle of the screen. Rest the
finger in it for a moment and the zones unfold across the whole monitor; let go over
one of them and the window lands there. Let go anywhere else and nothing happens —
the drag stays an ordinary drag.

```
  [None] ──window picked up by its caption──▶ [Watching] ──finger rests──▶ [Zones]
     ▲          (touch, resizable)                 │                          │
     └─────────────────────────────────────────────┴──────────────────────────┘
         let go, ESC, or the move loop ended — a zone under the finger is applied
```

Nothing about it sits in the input path, and nothing is loaded into the dragged
application:

* **Windows announces the drag.** `EVENT_SYSTEM_MOVESIZESTART` and `...MOVESIZEEND`
  bracket the modal loop `DefWindowProc` runs while a window is being moved. The
  WinEvent hook is registered `WINEVENT_OUTOFCONTEXT`, so the callback arrives on our
  own message loop — the same promise the button detection makes.
* **The overlay never takes input.** `WS_EX_TRANSPARENT` plus `WS_EX_NOACTIVATE`: every
  touch point passes straight through to the window being dragged. Where the finger is
  comes from the mouse hook that already exists, in screen coordinates. Nothing the
  overlay does can interrupt the drag it is drawn for.
* **It is composited.** `WS_EX_LAYERED` hands the surface to DWM, so the window
  travelling underneath does not make it flicker. Transparency is a color key plus one
  constant alpha rather than per-pixel alpha, which keeps ordinary `WM_PAINT` drawing
  working — GDI text writes no alpha channel, so per-pixel alpha would mean composing
  every label by hand.
* **Move is told from resize** by where the press landed. `MOVESIZESTART` brackets both,
  so the hit test happens at the moment of the press, before the window disappears into
  its loop and stops answering. That test costs one message, and only for a press that
  could start a touch drag at all. It is asked as a *blacklist* — is this one of the eight
  border codes or the size box? — and not as the obvious `HTCAPTION` whitelist: an
  application that draws its own title bar answers `HTCLIENT` there and starts the move
  loop itself, and Explorer is exactly that application.
* **The drop waits for the loop to end.** A window still finishing its move loop would
  overwrite anything positioned during it. `MOVESIZEEND` is the signal; if an app never
  sends one, a 250 ms grace after the finger lifts applies the zone anyway.

Configuration lives in a `"touch"` block:

```jsonc
  "touch": {
    "enabled": true,
    "alsoMouse": false,     // also react to a window dragged with the mouse
    "dwellMs": 250,         // rest in the field before the zones unfold
    "trigger": { "left": 40, "top": 40, "width": 20, "height": 20 },
    "layouts": [
      {
        "name": "Touch",
        "zones": [
          { "left":  0, "top":  0, "width": 50, "height": 100 },
          { "left": 50, "top":  0, "width": 50, "height":  50 },
          { "left": 50, "top": 50, "width": 50, "height":  50 },
        ],
      },
    ],
  },
```

| Field | Meaning |
|---|---|
| `enabled` | whether the drag route is offered at all |
| `alsoMouse` | react to a mouse drag too — off by default, on for trying it out on a desktop |
| `dwellMs` | how long the finger must rest in the field; too short and merely carrying a window across the middle of the screen unfolds the zones |
| `trigger` | where the field sits, in percent of the same reference area the zones use |
| `layouts` | the zone sets offered while dragging; same shape as `layouts` above |

Touch has its own layouts because it is a different task. Picking one of five miniatures
with a mouse is a menu; doing it with a window already in mid-drag is not. So there is
exactly **one** drop target: the first layout in `touch.layouts` whose `monitors`
selector matches the screen the finger is on. That is also how a tablet gets one
arrangement upright and another on its side — `"monitors": ["1920x1200"]` against
`"monitors": ["1200x1920"]`. Leave `layouts` out entirely and the flyout's layouts are
used instead, so an existing configuration gains the drag route without being touched.

`alsoMouse` is the way to try all of this without a touchscreen: drag any window by its
title bar with the mouse and the same field appears.

### Nudging a window wider

A zone is a destination. Windows can put a window into half a screen and it can maximize
one vertically when its upper border is double clicked, and between those two there is
nothing that means *a bit wider* — for that you have to pick the window up by a border
three pixels wide and aim.

So there is a step, `stepPx` pixels of it, and four ways to ask for one:

```
  Ctrl + click on a border ──┐
  wheel over a border ───────┤
  Ctrl+Alt+arrow ────────────┼──▶  move these edges by ±stepPx
  a button in the flyout ────┘     clamp to the screen, or maximize if it fills it
```

**Ctrl or Shift and a click on the border.** Ctrl grows, Shift shrinks. On the left or
right border that changes the width and leaves the centre where it is; on the top or
bottom, the height. Hold **Alt** as well and only the edge you clicked moves, so the
opposite side of the window stays put.

The click is *not* swallowed. Deciding that it should be would mean asking the window
under the cursor whether that is a border, and the low-level hook does nothing but post
(see [How it works](#how-it-works)). A press on a border starts the window's own sizing
loop instead; with no movement it ends where it began, and the step is applied about
80 ms later — long enough for that loop to unwind, because a position set during it is
discarded when it ends. A press that actually travelled further than `SM_CXDRAG` is left
alone: that was a real resize drag, and adding a step on top would undo the aiming.

**The wheel over a border.** No modifier, and it moves the one edge you are pointing at;
a corner moves both of its edges.

**The pointer travels with the edge.** Without that, a border gesture works exactly once:
the edge moves ten pixels out from under the pointer, and the next click or notch lands on
the client area and does nothing at all. So after every step the pointer is moved along —
by however far the edge *really* went, which is shorter than a step where the screen
stopped it, and not at all where the step ended in a maximize. It is skipped when the
pointer has wandered more than sixteen pixels in the meantime, which is the difference
between a hand resting on a mouse and a hand that has moved on. `"followEdge": false`
switches it off.

The wheel gets a second mechanism on top: its hit test is remembered for 400 ms and the
remembered point is updated to wherever the pointer was just put. So a notch never has to
ask a window that has not finished moving yet, and it can never end up resizing whatever
window the departing edge has just uncovered.

Clicking the same edge again before the previous step has landed does not lose it: the two
are added together and applied as one, so three quick clicks move the edge three steps and
the pointer follows the whole distance in one go.

**Ctrl+Alt+arrow.** `Left` and `Right` narrow and widen the foreground window, `Up` and
`Down` shorten and lengthen it, and `Ctrl+Alt+Shift+Right` toggles the full width. A
combination somebody else already owns is written to the log and stays unavailable; the
rest keep working.

**The buttons at the top of the flyout.** Seven of them — larger, smaller, wider,
narrower, taller, shorter, and full width — drawn rather than loaded, so they follow the
DPI and the theme like everything else. This is the one click in the flyout that does
**not** close it: nudging a window two hundred pixels wider means pressing the same
button twenty times, and reopening the flyout for each of them is not an interface. The
line below the row names whatever is hovered, because a window that must never take the
focus cannot have tooltips.

Whichever route, the same rules apply at the end of it:

* What moves is the **visible** frame, the same rectangle a zone click positions — so a
  window grown against a screen edge really touches it, shadow border and all.
* Growing is **clamped** to the reference area (`useWorkArea` decides whether that
  includes the taskbar). A window walks up to the edge and stops there.
* A window that would fill the whole area afterwards is **maximized** properly, rather
  than left as a normal window that happens to cover everything.
* A maximized window cannot grow; shrinking one restores it, and the next step then works
  on the restored frame.

**Double click on the left or right border** stretches the window across the full width
of the screen; double click again and it goes back where it was. That is the missing half
of what Windows already does vertically. A low-level hook never sees `WM_LBUTTONDBLCLK` —
that message is synthesised further along, inside the window's own queue — so the pair is
reconstructed from two presses within `GetDoubleClickTime` and `SM_CXDOUBLECLK` of each
other. The frame to go back to is remembered here rather than as a window property on the
target: setting one would mean leaving something of ours behind in a process we do not
control, and this application makes a point of not doing that. It is only used while the
window still *is* at full width, so a window moved in between starts over.

```jsonc
  "resize": {
    "enabled": true,
    "stepPx": 10,
    "borderModifiers": true,
    "wheel": true,
    "followEdge": true,
    "doubleClickMaximizes": true,
    "hotkeys": true,
    "toolbar": true,
  },
```

| Field | Meaning |
|---|---|
| `enabled` | whether step resizing is offered at all; `false` switches off all four routes |
| `stepPx` | how far one step moves an edge, 1–200 pixels |
| `borderModifiers` | Ctrl / Shift (+ Alt) and a click on a window border |
| `wheel` | the wheel over a border moves that edge |
| `followEdge` | move the pointer along with the edge, so the next step needs no aiming |
| `doubleClickMaximizes` | double click on the left or right border toggles the full width |
| `hotkeys` | register the Ctrl+Alt+arrow combinations |
| `toolbar` | draw the button row at the top of the flyout |

The two border routes cost one `WM_NCHITTEST` per mouse press — the same message the
button detection sends, with the same `SMTO_ABORTIFHUNG` timeout. Turn both of them off
and a press sends nothing at all.

### Carrying the configuration between machines

A machine keeps its configuration in `%APPDATA%`; a person keeps several machines. Two
tray menu entries bridge that, and both appear **only where they can work**:

| Entry | Appears when | Does |
|---|---|---|
| *Back up configuration as `<COMPUTERNAME>`.config.jsonc* | `P:\Sachen\Settings` exists | copies `config.jsonc` to `P:\Sachen\Settings\MinFlyout\<COMPUTERNAME>.config.jsonc` |
| *Compare with the backup in Beyond Compare* | that folder exists **and** Beyond Compare 5 is installed | opens `P:\Sachen\Settings\MinFlyout` against `%APPDATA%\MinFlyout` |

One file per machine, named after it, so a single folder holds them all without them ever
colliding. The file is **copied**, not written afresh from the parsed values — half of a
JSONC configuration is its comments, and a backup you cannot read is not much of one. An
existing backup for this computer is overwritten; that is the point of it.

The share is a mapped network drive, and `GetFileAttributesW` on one whose host has gone
away can sit there for seconds. So the two questions — is the share mounted, is the
comparer installed — are answered on a worker thread and only the *answer* is read while
the menu is built. It is refreshed once at startup and again after each time the menu
closes, which means a drive mounted while MinFlyout runs shows up the next time the menu
is opened rather than needing a restart. Nothing ever waits for the drive.

Beyond Compare is looked for generously and accepted strictly: the installer's registry
key, the default install folder, and the shared `App Paths\BCompare.exe` entry, in that
order. The first two name the version themselves; the last one does not, so a path found
that way is only accepted once the executable's own version resource says 5. Without that
check a machine with **Beyond Compare 4** installed would light up a menu entry for a
program it does not have. `version.dll` is resolved at run time like every other optional
dependency here.

`P:\Sachen\Settings` is a single constant at the top of `src/SettingsBackup.h`, and
everything else is derived from it.

### How the button is located

`buttonDetection` chooses how MinFlyout finds the minimize button of a foreign window.

| Value | Meaning |
|---|---|
| `"auto"` | ask the window; compute the position when it stays silent – the default |
| `"hittest"` | only ask – a window with its own title bar is then not detected |
| `"computed"` | never ask, always compute |

**Asking** sends `WM_NCHITTEST` and, when `HTMINBUTTON` comes back, measures the button by
probing outwards. That is exact, because the window itself draws the answer – but it needs a
window that answers. Standard Win32 windows do, and so do most Chromium-based apps, VS Code
among them.

It runs **first and unconditionally**. No assumption of ours stands in front of it: the region
test and the caption arithmetic below rest on how Windows normally lays a title bar out, and an
assumption that is wrong for some app would otherwise hide a window that answers perfectly well.
The region test guards the computed path only.

**Computing** needs nobody's cooperation. The caption buttons are not placed by taste: Windows
puts them in one block flush against the upper right corner of the visible frame, in a fixed
order, each slot equally wide. Three sources feed that, from precise to approximate:

1. `DWMWA_CAPTION_BUTTON_BOUNDS` – DWM reports the whole block, which is then divided into as
   many equal slots as the window styles call for.
2. `GetTitleBarInfo` – an API, not a message, so it also answers for a foreign process. It
   gives the exact title bar strip; only the button width is derived from its height.
3. The visible frame plus the system caption height – the last resort.

Which source produced a rectangle goes into the log on every detection. When none of them
does, the log notes the window class and the `HT` code the window returned, so a window that
stays undetected can be diagnosed instead of guessed about.

The sibling message `WM_GETTITLEBARINFOEX` would hand over the individual button rectangles in
one call, but it carries a pointer into the receiving window's address space and Windows is not
documented to marshal it between processes – so it is deliberately not used.

Which windows qualify for the **computed** path is decided by the styles alone: `WS_MINIMIZEBOX`
or `WS_MAXIMIZEBOX` on a non-child window. Neither `WS_CAPTION` nor `WS_SYSMENU` is required —
an app that draws its own title bar commonly drops both and keeps the boxes (VS Code reports
`0x14C70000`), and those are exactly the windows the computed path exists for. For the hit decision the computed rectangle gets a little slack downwards, because such an
app often draws its buttons a few pixels taller than the system does; sideways there is none,
that space belongs to the maximize button.

The computation assumes the system layout. An app that puts its caption buttons somewhere else
entirely — or sizes them quite differently — stays out of reach.

### When a window stays undetected

Point at the button that does not react and press **Ctrl+Alt+F12**. MinFlyout then walks the
whole decision chain for the window under the cursor and writes the result to the clipboard and
to `minflyout-diagnosis.txt` next to the configuration; a balloon confirms both. The tray menu
entry *Open diagnosis file* does the same and opens the file.

This works in a plain release build. The `WRITE_*_LOG` macros do not: they are compiled in only
with `_DEBUG` or `_RELEASE_WITH_DEBUG_LOG`, so `MinFlyout.exe-Debug.log` stays empty in a release build no
matter what `logToFile` says. The diagnosis reports which of the two cases you are in on its
second line.

The report prints **two DPI values**, and the difference explains a whole class of
failures. `GetDpiForWindow` answers with the DPI a window *thinks* in — its awareness
context — which for an app that is not per-monitor aware is 96 however large DWM actually
draws it. MinFlyout is PerMonitorV2 and reads physical coordinates, so everything it
measures against the glass uses the screen's DPI. Where the two lines differ, the window
is one of those apps.

The report answers, in order: is the window on the ignore list, do its styles allow a minimize
button at all, is the cursor inside the caption button region, what does `WM_NCHITTEST` return,
what do `GetTitleBarInfo` and DWM report, where would the computed rectangle be — and a plain
verdict naming the step that failed. It also carries the build stamp, so a stale EXE gives
itself away immediately; the same stamp is in the tray tooltip.

`"traceDetection": true` adds one line per gate of the detection — which window is under the
cursor, whether it is on the ignore list, whether the cursor is inside the caption button
region — one line per change, not per movement. That is what answers "where does the mouse
movement die?" when nothing at all reaches the probe.

**When the hook goes quiet.** Two things silence the detection without any error showing up.
Windows removes a low-level hook whose owner did not answer within `LowLevelHooksTimeout` —
which happens to every process that sits at a debugger breakpoint. And the throttle that keeps
at most one movement message in the queue would stay armed forever if that message were ever
lost. A watchdog on the 400 ms poll timer now catches both: if the cursor moves for three ticks
running without the hook reporting anything, MinFlyout clears the flag and reinstalls the hook,
and says so in the log. The diagnosis reports the hook state in its header — how many movements
the callback has seen, how many were posted, whether one is still unacknowledged.

If you want to watch the raw message traffic of a foreign window, use **Spy++** from the Visual
Studio tools — it injects a hook into the target process, which MinFlyout deliberately does not.
Note that Spy++ comes in two bitnesses: `spyxx.exe` only sees 32-bit processes, and on a system
where everything is 64-bit it shows nothing at all. `spyxx_amd64.exe`, next to it in
`Common7\Tools\`, is the one to use — started elevated if the target runs elevated.

### Layouts for one screen

Thirds are useful on an ultrawide panel and cramped on a laptop screen, so a layout can name
the monitors it belongs on. `monitors` takes a single selector or a list of them; without the
key the layout shows up everywhere.

| Selector | Matches |
|---|---|
| `1`, `2`, … | the monitor number the flyout caption shows |
| `"primary"` | the primary screen |
| `"secondary"` | every screen that is not the primary one |
| `"DISPLAY2"` | the device name; in full it needs JSON escaping: `"\\\\.\\DISPLAY2"` |
| `"3840x2160"` | every screen with that resolution |
| `"*"` | every screen – the default |

Entries may be mixed: `"monitors": [1, "secondary"]`. Comparison ignores case and surrounding
blanks, and the resolution accepts `x`, `X` and `×`, so the caption can be pasted straight out
of the flyout.

With more than one screen every row carries that caption — number, device name, resolution and,
on the screen the window is on, *(current)*. Those are exactly the selectors above, so the
configuration can be written from what the flyout shows.

A screen that no layout applies to gets no row at all. That is also how a screen is excluded
entirely: give every layout a list that leaves it out.

### Editing it in VS Code

`res/config.schema.json` describes the whole file. Registered as a schema, VS Code completes
the keys, shows the descriptions on hover and flags typos such as `showAllMonitor`. Add this
to your **user** settings (*Preferences: Open User Settings (JSON)*) — if a `json.schemas`
array already exists, append the entry instead of replacing it:

```json
"json.schemas": [
  {
    "fileMatch": ["**/MinFlyout/config.jsonc"],
    "url": "d:/Projects/MinFlyout/res/config.schema.json"
  }
]
```

Forward slashes work in that path and save the escaping. Alternatively put
`"$schema": "d:/Projects/MinFlyout/res/config.schema.json"` as the first key into
`config.jsonc` — MinFlyout ignores unknown keys, so the file keeps working.

The trailing commas in the template stay marked with a warning: the JSONC mode accepts them,
but VS Code flags them anyway and offers no setting for that single diagnostic. The only
switch is `"json.validate.enable": false`, which would also disable the schema above.

If the file is malformed, the application keeps running with the default values and reports
line and column – in the flyout as a clickable item, on reload as a balloon on the tray icon.

### Saving is enough

The file is watched, so **saving it applies the changes** — no restart, no menu command. A
balloon on the tray icon confirms the reload, or names line and column if the file does not
parse. *Reload configuration* in the tray menu still does the same by hand.

The watch sits on the folder rather than on the file: editors that save by writing a
temporary file and renaming it over the original would otherwise slip through. Entries are
filtered by name (`MinFlyout.exe-Debug.log` lives in the same folder), and 300 ms of silence must pass
before the reload runs, so one save is one reload and not three. `"watchConfig": false` turns
it off — worth knowing if `%APPDATA%` is redirected to a share that reports no changes.

### The settings window

*Settings...* in the tray menu (also a double click on the tray icon) opens a window built
after the Windows 11 Settings app: pages on the left (*General*, *Layouts*, *Window resizing*,
*Touch*, *Advanced*), the settings as cards with toggle switches and drop-downs on the right, on the
Mica backdrop from Windows 11 22H2 on and with a solid background before that. It follows the
light or dark app mode and the accent colour, also when either is changed while it is open.

The file stays the only place the settings live, and the window is just another way to edit
it. Every change is written at once — there is no OK button, as in Windows Settings — and only
the characters of that one value change: comments, indentation, key order and trailing commas
stay as they were, and a key that is missing is appended next to its siblings. A file that does
not parse is never written; the window shows the error and a button that opens the file.
Values that none of the drop-down entries match, typed into the file by hand, appear as an
extra *custom* entry instead of being snapped to the nearest one.

The *Layouts* page lists the flyout layouts and the touch layouts, each with a miniature,
the screens it is meant for and buttons to move it up or down or delete it (a second click
confirms; there is no undo). A click opens the layout: its name, the screens it is offered on
(all of them, or any mix of primary, the other screens, a particular connected screen by
device name, or every screen of a resolution), and — at the top, since that is what the page
is opened for — its zones: a tree on the left with the layout as root and its zones below,
front first, and a preview of all screens in their real arrangement, as the flyout shows them.
The selected row of the tree has buttons to bring the zone forward, send it backward (the
order in the file is the drawing order, so overlapping zones stack as listed) and edit it.

**Clicking a zone opens a placement window** exactly where that zone lies on the real screen:
move and resize it to where the zone belongs — onto another screen, too — and press *OK* (or
Enter) to take it, *Cancel* (or Esc, or the close box) to leave the zone as it was. The window
shows the percentages it will write as you go; every edge snaps to the nearest whole percent,
or to a quarter, third or half within one percent. Since it is an ordinary window, MinFlyout's
own flyout works on it: hover its minimize button and an existing zone is one click away.
*Add zone* opens the same window for a new zone.

The window also has four number fields, one at each of its edges: the left field holds the
left edge, the top field the top edge, and so on, all in percent of the screen. They show the
current values while the window is moved. Each field has a step button on either side — the
one on the left lowers the value, the one on the right raises it, by whole percents, and
repeats while held; the arrow keys do the same. In Windows' touch mode (tablet mode on Windows 10,
a convertible folded or with its keyboard taken off on Windows 11) the fields and buttons
are finger sized; the window switches along when the mode changes. Typed values take effect on Enter, Tab or leaving the field, and
are kept exactly as typed (no snapping) until the window is moved by hand again. Esc in a
field undoes what was typed there; with nothing
typed, Enter and Esc are *OK* and *Cancel* as before.

Sizes change only through that window and its *OK*; nothing in the preview can be dragged by
accident. The buttons above split the chosen zone, remove it (a neighbour takes its place) or
start over from a preset, and *Undo* (or Ctrl+Z) takes back the last zone change, as many
steps as were made since the layout was opened. Each change is written when it is made.

The settings window and the placement window are the only windows of MinFlyout's own that its
detection, step resizing and drag-to-zone treat like any other application window.

The layout arrays are written as a whole, in the style of the template. Comments *inside*
`"layouts"` or `"touch.layouts"` are therefore lost the first time a layout is changed in the
window; everything outside the array stays as it was. Zones reaching onto a neighbouring
screen are kept, but the canvas only shows the part on this one.

The window is drawn with Direct2D and DirectWrite, which are part of Windows, so there is no
WinUI or Windows App SDK dependency and MinGW builds it like the rest. The drop-down lists are
popup menus, dark in dark mode through the same mechanism as the tray menu.

## Updates

MinFlyout asks GitHub for the [latest release](https://github.com/kokolorix/MinFlyout/releases/latest)
a minute after the start and then every six hours (off with `checkForUpdates`, or in the
settings under *Advanced → Updates*). A release is newer when the version in its tag
(`Version1.0.0.80`) is larger than the running one. It is announced once with a balloon at the
tray icon, and the tray menu entry becomes *Update to 1.0.0.80...*. Nothing is installed without
being asked.

*Check for updates...* (tray menu, or *Check now* in the settings) opens the update dialog and
checks right away. There:

- **Update and restart** downloads the ZIP of the release for the running platform
  (`MinFlyout.Version.<version>.x64.zip` or `...ARM64.zip`), checks it against the SHA-256
  GitHub publishes for the asset, and takes every file of its platform folder: `MinFlyout.exe`,
  `MinFlyout.pdb` and `MinFlyout.version.json`. The executable must match the marker (size,
  SHA-256, link time) and the processor of the running build. Each file is written next to
  the running one as `<name>.new`; the running one is renamed to `<name>.old` and the new one
  takes its name. MinFlyout then starts the new executable and ends the regular way, bringing
  back stashed windows; the new one waits for the old process and deletes the `.old` files.
- **Release page** opens the release in the browser, for the release notes or to download the
  ZIP by hand - for example when MinFlyout runs from a folder it cannot write to.

A release therefore needs one ZIP per platform whose name ends in `.<platform>.zip` and which
holds a folder of that name (`x64/`, `ARM64/`) with the files of the Release build. The
[`Release` project](#publishing-a-release) makes them.

## Structure

| File | Content |
|---|---|
| `src/HookThread.*` | WH_MOUSE_LL / WH_KEYBOARD_LL in a dedicated thread, only posts |
| `src/AppController.*` | state machine Idle → Armed → Open, timers, tray menu |
| `src/CaptionProbe.*` | the detection ladder: hit test, DWM block, title bar strip, estimate |
| `src/CaptionGeometry.*` | where the caption buttons have to be; free of Windows dependencies |
| `src/Diagnostics.*` | Ctrl+Alt+F12: the whole decision chain for one window, in plain text |
| `src/DragWatcher.*` | WinEvent hook on the move/size loop of foreign windows, only posts |
| `src/FlyoutWindow.*` | GDI popup: resize toolbar, monitor miniatures, zone tiles, text items |
| `src/ZoneOverlay.*` | the touch drop target: trigger field, then zones, input-transparent |
| `src/OverlayGeometry.*` | percent to pixels, tile gaps, which zone a point hits; free of Windows dependencies |
| `src/Painting.*` | palette, rounded-rectangle primitives and the resize pictograms |
| `src/ItemRegistry.*` | provider registry, merging of the items |
| `src/BuiltinProviders.cpp` | the two providers: core actions and window groups |
| `src/Config.*` | loading/creating `config.jsonc`, schema, default values |
| `src/AboutDialog.*` | the About dialog: version, commit, every key and gesture |
| `src/SettingsWindow.*` | the Windows 11 style settings window, Direct2D on Mica |
| `src/JsonEdit.*` | changes one value in the JSONC text, comments untouched; free of Windows dependencies |
| `src/LayoutEdit.*` | split, remove, snapping, presets, layouts to JSONC (and moving shared lines); free of Windows dependencies |
| `src/Hotkey.*` | `"Ctrl+Alt+Z"` to modifier mask and key code and back; free of Windows dependencies |
| `src/ConfigWatcher.*` | watches the folder, debounces, posts one message per save |
| `src/SettingsBackup.*` | the settings share and the Beyond Compare lookup, probed off the UI thread |
| `src/Updater.*` | update from the latest GitHub release: check, dialog, download, swap, restart |
| `src/GitHubRelease.*` | GitHub's answer, version comparison, the ZIP for a platform; free of Windows dependencies |
| `src/Unzip.*` | small ZIP reader for the update; free of Windows dependencies |
| `src/Json.*` | JSONC parser (comments, trailing commas), no third-party library |
| `src/Log.*` | `WRITE_*_LOG` macros, debugger output and optional log file |
| `src/Monitors.*` | enumerates the monitors shown in the flyout |
| `src/MonitorSelector.*` | which screens a layout applies to; free of Windows dependencies |
| `src/WindowSizer.*` | zone + monitor → screen coordinates and back, step resizing, DWM frame correction |
| `src/TrayStash.*` | “minimize to notification area” including restore |
| `tests/JsonTest.cpp` | 40 checks for the parser, without a test framework |
| `tests/SelectorTest.cpp` | 33 checks for the monitor selectors |
| `tests/GeometryTest.cpp` | 57 checks for the caption button arithmetic |
| `tests/OverlayGeometryTest.cpp` | 31 checks for the overlay arithmetic |
| `tests/JsonEditTest.cpp` | 48 checks for the in-place JSONC edits and the layout editor arithmetic |
| `tests/UpdateTest.cpp` | 38 checks for GitHub's answer, versions and the ZIP reader |
| `release/` | helper project `Release.vcxproj` and the release notes |
| `docs/` | Doxygen main page, module groups, helper project `docs.vcxproj` |
| `res/` | application icon (`minflyout.ico`, `icon.svg`), resource file, manifest |
| `tools/build_icon.py` | generates the `.ico` from code – change motif or color here |

## Application icon

Motif: the minimize stroke, with the unfolding flyout below it. The `.ico` contains nine
sizes (16–256 px); the small ones are **not** downscaled but drawn separately – two instead
of three menu rows and snapped to whole pixels, so the edges stay crisp at 16 px instead of
becoming blurry.

```
python tools\build_icon.py      # writes out\minflyout.ico + preview
copy out\minflyout.ico res\
```

`res/icon.svg` is the editable template of the large size; colors are at the top of both
files (`#3B82F6` → `#1D4ED8`). The icon is bound in via `res/minflyout.rc` (together with the
version info). From there Windows automatically picks the matching size for Explorer, taskbar
and notification area.

## Logging

```cpp
WRITE_INFO_LOG(L"Flyout opened");                                 // message only
WRITE_DEBUG_LOG(L"Button probed", probeTime.ElapsedMs());         // + duration
WRITE_WARNING_LOG(L"Config rejected", config.error);              // + detail
WRITE_ERROR_LOG(L"SetWindowPos failed", detail, elapsed.ElapsedMs());
```

The macros expand to a functor carrying level, `__FUNCTION__`, `__FILE__` and `__LINE__`, so
the call site stays short. Every line is tab separated and can be pasted into a spreadsheet;
the file starts with a header row naming the columns:

```
Zeit                     Prozess           Thread       LogLevel  Duration(ms)  Message              Function            LogSource           Detail  Callstack
2026-08-19 22:14:07.913  7744 (notepad)    9284 (UI)    DEBUG  3         Minimize button detected 46x32  mfly::AppController::HandleMouseMove  C:\Projects\MinFlyout\src\AppController.cpp(193)  'Untitled - Notepad' [Notepad] notepad.exe pid 5312  "1  # minflyout.exe  mfly::AppController::HandleMouseMove  C:\...\AppController.cpp(193)␍2  # ..."
```

* Compiled in when `_DEBUG` or `_RELEASE_WITH_DEBUG_LOG` is defined; otherwise the macros
  discard their arguments **without evaluating them**, and the logging code disappears from
  the binary (≈100 KB smaller in the MinGW release build).
* Output always goes to `OutputDebugStringW` (visible in DebugView or the VS output window).
  `"logToFile": true` in the configuration additionally writes
  `%APPDATA%\MinFlyout\MinFlyout.exe-Debug.log`, UTF-8 with BOM, rotated to `MinFlyout.exe-Debug1.log` at 8 MB.
  A file with a different header row (older versions without the call stack column) is
  moved to `…-Debug1.log` when logging starts.
* **The file is written by a background thread**, as in ClipWatch. A log statement writes the
  debugger output, captures its call stack (`RtlCaptureStackBackTrace`, 24 frames) and queues
  the line; the writer thread resolves the symbols with dbghelp, converts to UTF-8 and appends
  the whole batch in one `WriteFile`. Neither the UI thread nor the hook thread waits for the
  disk. Switching `logToFile` off and `mfly::log::Shutdown()` at the end of `wWinMain` flush the
  queue before the thread ends. Should more than 20 000 lines pile up, further lines are
  dropped and a `WARNING` line says how many.
* **Process**: the program the operation acted on, `7744 (notepad)`, for every statement whose
  detail is `mfly::log::Describe(hwnd)`; otherwise MinFlyout itself, `5312 (MinFlyout)`. So
  LogViewer can filter the log by target program.
* **Thread** as in ClipWatch: `9284 (UI)`. The threads are
  named with `mfly::log::NameCurrentThread` (UI, Hook, ConfigWatcher, SettingsProbe, Log writer),
  which also shows the names in the debugger.
* **Call stack column** (file only), laid out like ClipWatch's: one frame per
  `N  # Module  Symbol  File(Line)`, the frames separated by a bare CR inside a quoted field.
  LogViewer splits it into module, function and source location. Symbol names and lines
  need the PDB next to the EXE; without it the frames show module and address.
* The tray menu opens the log: *Open log* and *Open log folder* (Explorer, file selected).
* *Open log* picks the viewer as ClipWatch does: a `LogViewer` found on the PATH
  (`where LogViewer`, with the machine and user PATH read afresh from the registry, so a
  viewer added after MinFlyout started is found too), else LogViewPlus, else Excel, else
  the `.log` association. The column names follow the ClipWatch spelling and the levels
  are `DEBUG`, `INFO`, `WARNING`, `ERROR`, so both programs' logs read the same.
* `mfly::log::Stopwatch` feeds the duration column from the performance counter;
  `mfly::log::Describe(hwnd)` renders a foreign window as `'title' [class]` for the detail column and
  `pid (program)` for the process column.
* Nothing is logged from the hook callbacks or from the pre-test that runs on every throttled
  mouse move — that would drown the log and slow down the input path.
* Every line has exactly ten columns and never leaves one empty (`-` stands in), so log
  viewers that read it as a delimiter separated file do not trip over gaps.

### LogViewPlus

Parser `DsvParser`, file name pattern `MinFlyout.exe-Debug.log`, *Is RegEx* off, and these parser
arguments — the separators are real tab characters:

```
%d{yyyy-MM-dd HH:mm:ss.fff}	%S{Process}	%t	%p	%s{Duration}	%m	%c	%S{Source}	%S{Detail}	%S{Callstack}
```

LogViewPlus derives the delimiter from the pattern itself: the first non-space character that
is not part of a specifier — here the tab. The ten columns map like this:

| # | Content | Specifier | Why |
|---|---|---|---|
| 1 | `2026-08-19 22:14:07.913` | `%d{yyyy-MM-dd HH:mm:ss.fff}` | `fff` matches exactly three digits |
| 2 | `7744 (notepad)`, `5312 (MinFlyout)` | `%S{Process}` | the target window's process, otherwise MinFlyout's own |
| 3 | `9284 (UI)`, `7716 (Hook)` | `%t` | thread id and name |
| 4 | `DEBUG` `INFO` `WARNING` `ERROR` | `%p` | the level names LogViewPlus knows |
| 5 | duration in ms, or `-` | `%s{Duration}` | own column, sortable |
| 6 | message | `%m` | may contain spaces |
| 7 | function | `%c` | mapped to the logger column, so filtering by origin works |
| 8 | `C:\Projects\MinFlyout\src\AppController.cpp(193)` | `%S{Source}` | full path, so LogViewer can open the file; may contain spaces |
| 9 | detail, or `-` | `%S{Detail}` | window titles contain spaces |
| 10 | call stack in quotes, frames separated by CR | `%S{Callstack}` | LogViewer shows it as a stack; elsewhere it is one long field |

`tools/minflyout-sample.log` holds the header and ten representative lines — one per level and one per
overload — for the *Testing* tab, so the parser can be checked without running the program.

## Building

**Visual Studio 2026** – open `MinFlyout.slnx`, pick a configuration, F7.
(The XML solution format; Visual Studio 2022 opens it from 17.13 on.)

* Projects: `minflyout` (EXE), `json_tests` (the unit tests for the JSONC parser and the
  monitor selectors and the caption
  geometry, run immediately after building; a failing test breaks the build) and
  `docs` (generates the Doxygen documentation; deliberately not part of the default build)
  and `Release` (publishes a GitHub release, see [below](#publishing-a-release); likewise
  built on request only).
* Platforms: `x64` and `ARM64`, each Debug/Release.
* Output: `build\<platform>\<configuration>\minflyout.exe`.
* Release deploys to `P:\Sachen\SW\Tools\MinFlyout\<platform>` when that folder exists
  (pCloud), see `tools\Deploy.ps1`: a MinFlyout running from there is asked to end first (through
  `sudo` if it is elevated), then EXE, PDB and `MinFlyout.version.json` are copied.
* `MinFlyout.version.json`, written by `tools\WriteBuildInfo.ps1` after a Release build, describes
  the EXE next to it (version, commit, link time, size, SHA-256); the updater checks a download
  against it.
* Release links the **static CRT** (`/MT`), so the EXE runs without the VC redist.
* Shared settings live in `MinFlyout.props` – change them there, not in the individual
  projects. `/utf-8` is not optional: the sources contain UTF-8 literals.

**Version information**, as in ClipWatch: before every build `tools\GenerateVersion.ps1`
writes `res\Version.h` from `Version.txt` (major.minor.patch) and git — commit count as the
fourth field, the abbreviated and full hash, the branch and whether the working tree had
uncommitted changes. The version resource, the start-up log line, the Ctrl+Alt+F12 report and
the About dialog (tray menu) all read it; `Version.doxyfile` puts the same into the header of
the Doxygen documentation. Both files are generated and ignored by git; the script only
rewrites a file when something changed. In Visual Studio it is the pre-build
event, in CMake the `version` target.

### Publishing a release

1. Write `release\ReleaseNotes.md`, commit and push.
2. Right click the project `Release` > *Build* (or `msbuild release\Release.vcxproj`).

It builds x64 and ARM64 in Release, then `tools\PublishRelease.ps1` packs each into
`MinFlyout.Version.<version>.<platform>.zip`, creates the tag `Version<version>` on that commit
and the release with the notes as its text. A dirty working tree, a commit that is not on GitHub
yet or an existing tag stops it. It needs the [GitHub CLI](https://cli.github.com), signed in
with `gh auth login`. `msbuild release\Release.vcxproj -p:ReleaseDraft=true` creates a draft
instead, which the updater does not see until it is published.

### CMake and MinGW

**CMake** (alternative, same sources):

```
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release        # unit tests
cmake --build build --target docs        # documentation
```

**MinGW-w64:**

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## Documentation

`doxygen MinFlyout.dox` in the project directory generates `build/doxygen-html/index.html`
(or build the `docs` project in Visual Studio, or the CMake target `docs`). The version in the
page header comes from `Version.doxyfile`, which `MinFlyout.dox` pulls in by `@INCLUDE` and
`tools\GenerateVersion.ps1` writes — the `docs` project and every build of `minflyout` run it
first. Calling doxygen by hand in a fresh clone therefore needs one build or one run of the
script beforehand. Besides the API it carries two hand-written pages:
`docs/mainpage.dox` explains the mechanisms, and `docs/configuration.dox` is the complete
configuration reference — every key with its default and its range, plus example files
for a small laptop, two screens of different shape, a tablet that turns, and a session
spent chasing an app that stays undetected. The configuration is set up for **zero warnings**:
`EXTRACT_ALL` stays off, `WARN_IF_UNDOCUMENTED` and `WARN_NO_PARAMDOC` are on, so missing
comments stand out. Warnings end up in `build/doxygen-warnings.log`.

Graphviz is not required; with `dot` installed, `HAVE_DOT = YES` additionally produces call
and dependency graphs.

## Usage

* Hold the mouse over the minimize button → the flyout unfolds below it. **Ctrl+Alt+Z** opens
  it for the active window from the keyboard, see
  [Opening the flyout from the keyboard](#opening-the-flyout-from-the-keyboard).
* With a finger: drag a window by its title bar, rest it in the field that appears,
  and drop it on a zone. See [Dragging a window into a zone by
  finger](#dragging-a-window-into-a-zone-by-finger).
* The upper part shows one row per monitor: a miniature per layout, in the aspect ratio of
  that screen. Clicking a tile puts the window on **that monitor, into that zone** — one click
  for screen and position together.
* Below the miniatures the text items follow (minimize, notification area, always on top, …).
* Leaving it, clicking elsewhere or `ESC` closes it again.
* `Tab` moves from monitor to monitor, the arrow keys within one, `Enter` chooses — see
  [Moving through the flyout with the keyboard](#moving-through-the-flyout-with-the-keyboard).
* Clicking the button itself minimizes as usual.
* A window without a sizing border (`WS_THICKFRAME`) cannot be tiled; for those the miniature
  area is omitted and only the text items appear.
* At the top a row of seven resize buttons — larger, smaller, wider, narrower, taller,
  shorter, full width. They may be pressed repeatedly; the flyout stays open for them.
* **Ctrl or Shift and a click on a window border** resizes it a step at a time, so does the
  **wheel over a border**, and **double clicking the left or right border** stretches the
  window across the full screen width and back. **Ctrl+Alt+arrow** does the same for the
  foreground window. See [Nudging a window wider](#nudging-a-window-wider).
* **Ctrl+Alt+F11** copies the zone of the active window as one ready-to-paste configuration
  line; **Ctrl+Alt+F12** writes the detection diagnosis for the window under the cursor.
* Tray icon: **double click opens the settings window** (the default action, shown in bold in
  the menu). Right click opens the menu: *Paused*, *Restore all stashed windows*,
  *Settings...*, *Open configuration*, *Reload configuration*, *Copy zone of the active window*,
  *Open flyout for the active window*,
  *Open diagnosis file*, *Check for updates* (*Update to ...* when a newer release is out),
  *About MinFlyout*, *Exit* — plus *Back up configuration* and *Compare with the
  backup in Beyond Compare* where the settings share and the comparer are there, see
  [Carrying the configuration between machines](#carrying-the-configuration-between-machines).

Items shipped alongside the configured sizes: Minimize · Minimize to notification area ·
Always on top · Minimize all windows of this app · Minimize other windows · Show desktop.
With `showBuiltinItems: false` only the size list remains.

## Known limits

* **UIPI:** windows of processes with a higher integrity level do not answer `WM_NCHITTEST`.
  The computed path still reaches them, because reading styles and frame needs no message –
  but for anything beyond detection (minimizing, sizing) MinFlyout itself has to run elevated
  (switch the manifest to `requireAdministrator` or start it as administrator).
* **Custom title bars:** a window that answers `WM_NCHITTEST` with `HTMINBUTTON` is measured
  exactly; for one that does not, the position is computed. The computation assumes the system
  layout – one block of equally wide buttons flush in the upper right corner – so an app that
  places its buttons somewhere else stays out of reach. `"buttonDetection"` selects which way
  is used, and every failed detection lands in the log with the window class and the `HT` code
  the window returned.
* **Non-resizable windows** (without `WS_THICKFRAME`) show the size items greyed out, and
  get neither the miniature area nor the resize toolbar.
* **A modifier click on a border is applied after the fact**, not instead of the sizing
  loop the press starts. Nothing of ours may swallow that click without asking the window
  what is under the cursor, and asking is what the hook must not do — so the window enters
  its loop, leaves it again on the button-up because nothing moved, and the step follows
  80 ms later. On a window that reinterprets its own borders the press is a plain press
  and nothing happens.
* **Windows that are not per-monitor DPI aware rest on the estimate alone.** An older
  program — an MFC application, say — reports 96 dpi however large DWM draws it, answers
  `WM_NCHITTEST` over its caption buttons with `HTCAPTION` rather than `HTMINBUTTON`, and
  `DWMWA_CAPTION_BUTTON_BOUNDS` comes back in a coordinate space that mixes the window's
  own scale with the screen's — a well-formed rectangle placed in the middle of the
  caption. Both of the exact sources therefore drop out, and only the last resort of the
  ladder is left: the visible frame plus the screen's title bar height. It works, but it
  is a computation, so a window of this kind is the one most likely to need
  `"buttonDetection"` tuning or a Ctrl+Alt+F12 report.
* **The touch overlay stays on one screen.** The trigger field follows the finger from
  monitor to monitor, but once the zones are unfolded they belong to the screen they
  opened on — crossing to another one during that phase does not move them. Dropping a
  window on a different screen is what the flyout is for.
* **Touch is told from mouse by a marker**, not by a separate input path: Windows
  promotes contacts to mouse messages and stamps `MSLLHOOKSTRUCT::dwExtraInfo`. Where
  that marker does not arrive, `"alsoMouse": true` makes the drag route work for every
  drag regardless of what caused it.
* Hidden foreign windows (`TrayStash`) are restored on `WM_QUERYENDSESSION`, on exit and when
  the process disappears – a crash of MinFlyout, on the other hand, would leave them behind
  invisible.
