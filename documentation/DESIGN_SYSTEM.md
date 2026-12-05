# The EchOS design system

Milestone 20 gave EchOS a real graphical desktop. This page is the contract
behind its look: one dark, futuristic palette, one set of shapes, one
wallpaper, and a small library of components every application is built from.
Everything here is implemented in C in `user/include/echos/design.h`,
`user/include/echos/wallpaper.h`, `user/lib/wallpaper.c` and
`user/lib/gui.c`; there is no stylesheet, no theme file format and no runtime
theme engine beyond the two palettes.

## The 2026 redesign: "Aurora Glass"

The desktop was rebuilt around a Sequoia-inspired language while staying an
original EchOS identity. The tokens in `user/include/echos/design.h` are the
single source of truth:

- **Colour** — deep navy/graphite wallpaper (`DS_BG_TOP`/`DS_BG_BOTTOM`),
  translucent glass (`DS_GLASS`, `DS_FLOATING`, `DS_GLASS_EDGE`) blended over
  the wallpaper itself, one accent (`DS_ACCENT`) with cyan and violet
  alternates, and semantic good/warn/danger roles.
- **Shape** — `DS_RADIUS_PANEL` (20) for floating panels, `DS_RADIUS_CARD` (12)
  for cards and controls, `DS_CONTROL_SIZE` (12) traffic lights inset 18 px and
  spaced 20 px on a 32 px title bar.
- **Space** — `DS_SPACE_*` steps of 4, 8, 12, 16, 20, 24 and 32 px; the menu bar
  is 30 px, the dock 72 px tall with 48 px icons and 58 px hover icons.
- **Type** — `DS_TYPE_*` sizes (caption 10, small 11, body 12, title 13,
  heading 16) drawn with the toolkit's bitmap face.
- **Motion** — `DS_ANIM_FRAMES` steps for panel reveals; every animation is
  advanced from the shell's event loop, never from a blocking sleep.
- **Depth** — `DS_SHADOW_*` spread/offset tokens; a shadow is only drawn when
  the surface carries a margin for it, so a panel never shows dark notches in
  its rounded corners.

### Shell anatomy

The graphics server stacks three bands: application windows at the bottom, the
menu bar and dock above them (chrome, never focused), and the shell's launcher,
menus, Control Centre, notifications and tooltips above chrome. Panels are real
windows with real surfaces, so a menu is a window, not a painted overlay, and
the dock is a real window with hit testing and hover state.

Components added to the toolkit: `gx_glass` (translucent pane with a highlight
and hairline border), `gx_segment` (two-state control), `gx_menu_row`,
`gx_app_icon` (the five application marks plus Files, Settings, Monitor,
Terminal, Calculator, Editor), `gx_open_chrome`, `gx_active_poll` and
`gx_window_action` (menu-bar actions routed to the focused application).

### Shared surfaces and `fork`

Every window's pixels live in a shared-memory object that the client writes and
the graphics server reads. That invariant has one hard requirement: a mapping
created by `shm_attach` must stay *the same frames* in every process that maps
it, for the whole life of the window.

`fork` broke it. The copy-on-write clone took every writable page in the parent
— including the window surfaces — and made it read-only in both spaces, so the
first store after a fork gave that process a private copy. Losses were quiet and
selective: a window drawn before the fork kept working, while anything the shell
drew afterwards (the Control Centre, the menu-bar clock) never reached the
compositor, which kept showing the surface's creation-time fill. The panel
looked like glass with no content.

Shared surfaces are now mapped with `VMM_SHARED` (`kernel/include/echos/vmm.h`)
and `vmm_space_clone_cow` keeps those pages writable and shared in the child
instead of copying them; a fork therefore cannot detach a client from its own
window. The shell's panels are also composed off screen and copied into the
shared surface in one pass, so a composition that lands mid-draw sees either the
previous frame or the next one, never a half-painted panel.

## Colour tokens

| Token | Value | Used for |
| --- | --- | --- |
| `DS_BG_TOP` | `0x080D18` | top of the wallpaper gradient |
| `DS_BG_BOTTOM` | `0x10192B` | bottom of the wallpaper gradient |
| `DS_SURFACE` | `0x131E30` | cards, sidebars, table headers |
| `DS_WINDOW` | `0x17243A` | a window's client body |
| `DS_FLOATING` | `0x1D2B42` | the dock, the launcher, notification cards |
| `DS_HEADER` | `0x1B2A40` | title bars and the selected list row |
| `DS_ACCENT` | `0x438EFF` | selection, focus, the accent bar, buttons |
| `DS_ACCENT_BRIGHT` | `0x65B4FF` | icons, the running indicator, hover |
| `DS_CYAN` | `0x48D7E8` | data, sparklines, secondary highlights |
| `DS_VIOLET` | `0x8B83FF` | the second aura in the wallpaper |
| `DS_TEXT` | `0xF1F5FC` | primary text |
| `DS_TEXT_SECONDARY` | `0xA6B4C8` | labels |
| `DS_TEXT_MUTED` | `0x718198` | hints, inactive dock icons |
| `DS_SUCCESS` / `DS_WARNING` / `DS_ERROR` | `0x43D6A0` / `0xF5BD5A` / `0xFF647C` | status dots, confirmations, delete |
| `DS_BORDER` | `0x24344C` | 1 px outlines on cards and the dock |
| `DS_BORDER_SOFT` | `0x1B2A3C` | internal separators |

The light palette (`gx_light`) maps the same roles onto a paper surface. It is
a real, complete palette, not an inversion; Settings swaps between the two and
the choice is saved to `/SETTINGS.CFG`.

## Geometry

| Token | Value | Meaning |
| --- | --- | --- |
| `DS_RADIUS_WINDOW` | 10 px | compositor frame corners |
| `DS_RADIUS_PANEL` | 16 px | dock, launcher, notification corners |
| `DS_RADIUS_CARD` | 10 px | cards inside a window |
| `DS_RADIUS_BUTTON` | 7 px | buttons, pills, toggles |
| `DS_TITLE_HEIGHT` | 26 px | title bar height |
| `DS_BORDER_WIDTH` | 1 px | frame outline |
| `DS_SHADOW_SPREAD` / `DS_SHADOW_OFFSET` | 9 px / 5 px | the soft shadow under every floating surface |
| `DS_DOCK_HEIGHT` / `DS_DOCK_ITEM` / `DS_DOCK_GAP` / `DS_DOCK_PAD` | 58 / 44 / 8 / 10 px | the floating dock |
| `DS_LAUNCHER_W` / `DS_LAUNCHER_HEAD` / `DS_LAUNCHER_ROW` | 388 / 56 / 52 px | the launcher panel |
| `DS_TOAST_W` / `DS_TOAST_H` / `DS_TOAST_MARGIN` | 300 / 60 / 18 px | a notification card |

Every rounded shape is drawn with `gx_round`, `gx_round_alpha` or
`gx_round_outline`: a rectangle with the corner squares excluded by an
integer circle test, optionally blended into whatever is underneath. That is
why a rounded corner over the wallpaper shows the wallpaper, not a black
notch. A shadow is the same shape drawn several times with a shrinking alpha
around an offset rectangle.

## Typography

The only font is the 8x8 bitmap font the kernel and the text console already
used. `scale` doubles or triples it (`gfx_text`, `gfx_text_width`), and
`gfx_text_tracked` adds letter spacing for headings and the wordmark. Sizes in
use:

- **display**: 3x scale, tracked — "System Monitor" in the monitor header,
  the boot wordmark.
- **heading**: 2x scale, tracked — launcher "APPLICATIONS", settings page
  titles.
- **body**: 1x scale — everything else.
- **label**: 1x scale in `DS_TEXT_MUTED` — card captions, column headers.

`gx_text_fit` truncates with an ellipsis at a width, so a narrow card never
overflows into the next one.

## The wallpaper

`wallpaper_pixel(width, height, x, y)` is a pure function of the screen size
and the pixel, so the server paints the background once and the desktop shell
samples exactly the same pixels under its rounded, semi-transparent panels:

1. a vertical blend from `0x080D18` to `0x10192B`;
2. a cyan aura centred at `(3/4 w, 2/9 h)` with radii `(w/2, h/2)` and a peak
   of 26/255;
3. a violet aura centred at `(1/6 w, 3/5 h)` with radii `(w/3, h/3)` and a
   peak of 16/255;
4. an emblem ring centred at `(4/5 w, 4/5 h)`, radius `h/9`, 2 px thick,
   blended at alpha 110 with the accent colour, with the lower-left quadrant
   excluded.

`wallpaper_fill` draws those pixels and then the tracked "EchOS" wordmark at
`(16, h - 42)`.

## Components

`user/lib/gui.c` provides the following, all drawn into a client surface and
all parameterised by a `struct gx_theme`:

| Component | What it draws |
| --- | --- |
| `gx_icon` | 14 procedural icons (leaf, folder, gear, activity, terminal, disk, clock, apps, search, close, minimise, maximise, network, chevron) on a 16-unit grid, at any size |
| `gx_list_row` | icon + title + trailing label, with selected and hover states |
| `gx_sidebar_item` | the accent pill and label of a page in a sidebar |
| `gx_search_field` | rounded field, search icon, caret, accent border when focused |
| `gx_card`, `gx_card_header` | the surface panel and its caption row used by the monitor and settings |
| `gx_stat_card` | a metric: caption, 2x value, coloured bar |
| `gx_sparkline` | a filled line chart of real samples |
| `gx_toggle` | an on/off pill with a sliding knob |
| `gx_breadcrumb` | a path as dimmed segments with separators |
| `gx_status_dot` | a status light (green when the link is up) |
| `gx_notification` | the accent bar, icon, title and body of a notification card |
| `gx_dialog`, `gx_dialog_button` | a modal card with a scrim behind it and buttons |
| `gx_tooltip` | the small floating hint used by the accent swatches |
| `gx_scrim` | the dimmed rectangle behind a dialog |
| `gx_wallpaper_under` | fills a window's surface with the wallpaper pixels under it |

## Animation

There is no animation clock: the shell's loop is the clock. The launcher fades
in over `DS_ANIM_FRAMES` (8) draws, and every panel is redrawn only when
something changed. The compositor keeps a damage list, so a frame repaints the
rectangles that changed, and it only rescans the whole screen when the list is
full.

## Preferences

`/SETTINGS.CFG` holds `theme=dark|light` and `accent=RRGGBB`. `gx_prefs_load`
reads it at startup in the server, the desktop shell and every application;
`gx_prefs_save` writes it when Settings changes a control. A missing or
malformed file falls back to the dark palette and the electric-blue accent.

## Where it is drawn

| Program | Uses the system for |
| --- | --- |
| `GFXSERVER.ELF` | the wallpaper, rounded frames with shadows and traffic lights, the dock and launcher windows being undecorated |
| `DESKTOP.ELF` | the floating dock, the launcher, notification cards, the cursor's hit targets |
| `FILES.ELF` | sidebar, breadcrumb, search field, list rows, context menu, delete dialog |
| `SETTINGS.ELF` | five pages, theme toggle, accent swatches with tooltips |
| `MONITOR.ELF` | stat cards, a live sparkline and the process table |

The screenshots in `documentation/screenshots/gfx-*.png` are real QEMU
screendumps produced by `make test-gfx`; see `GRAPHICS_TESTING.md` for what
each one asserts.
