# The EchOS design system

The user-space desktop pairs the Pacific wallpaper with light or dark
windows. The [design header](../user/include/echos/design.h) defines shared
dimensions and colours. The [toolkit](../user/lib/gui.c) supplies the widgets,
and [the compositor](../user/bin/gfxserver.c) paints the frames.

## Desktop layout

- **Menu bar** — The 30 px bar names the active application and offers
  File, Go, View and Window menus. The magnifier opens app search.
- **Dock** — The floating 80 px panel has a 23 px corner radius. Icons grow
  from 54 to 66 px under the pointer. Neighbouring icons grow to 58 px.
  The [icon renderer](../user/lib/icons.c) draws each design on a 108 px
  square and samples it at the requested size.
- **App search** — Ctrl+Space opens a centred panel with a search field and
  a keyboard-selectable list of installed applications.
- **Windows** — The compositor centres the title on a 32 px bar. Three 12 px
  buttons on the left close, minimise and zoom the window. Each client sends
  its light or dark frame preference with `ECHOS_GFX_PRESENT`.
- **Focus** — The menu bar, Dock, tooltips and notifications stay above
  applications without taking keyboard focus. Menus, app search and Control
  Centre open above that layer. Hiding the front window returns focus to
  the window beneath it and updates the active app in the menu bar.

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
window. Control Centre draws into a private canvas before copying it to the
shared surface to reduce the time a partial frame is visible.

## Colour and geometry

The shared [design header](../user/include/echos/design.h) defines the
palette and geometry. The shell and apps call `gx_theme_for` to apply the
saved accent to the light or dark palette. Light mode uses a deeper version
of the accent to preserve contrast on white. Active controls choose dark
or light text according to the brightness of the fill.

The compositor, outline and fill functions all use `gfx_corner_inset`.
Each row in the upper cap has a matching row in the lower cap. The body
occupies the rows between those caps so translucent fills blend each pixel
exactly once. The compositor clips the lower rows of a rectangular client
buffer to the rounded frame. When the frame is resized, it scales pointer
coordinates back into the same client buffer for hit testing.

The server clips every draw to its damage rectangle, including scaled
client pixels and shadows. Shell panels report their corner radius in the
PRESENT flags so that the compositor leaves the application below visible in
the corners.

## Typography

The [text renderer](../user/lib/type.c) blends four-bit glyph coverage with
the destination colour. Body labels use 14 px regular or bold text and
headings use 20 px bold text. `gx_text_fit` reserves space for an ellipsis.
Terminal and Text Editor use 13 px monospace text with an eight-pixel
advance to keep the caret aligned with the text.

The checked-in atlas covers printable ASCII. A normal build includes it
through `user/lib/ui-font.S` and requires no font libraries. To regenerate
it with Pillow and the Liberation Sans and Mono font files installed, run
`python3 scripts/make-ui-font.py /path/to/font-directory` from the root.
See the [font licence](../user/assets/OFL.txt).

## Pacific wallpaper

`wallpaper_pixel(x, y, width, height)` maps the display onto a 1024 by
800 design grid. Each of seven overlapping waves has a cubic profile,
a horizontal gradient and vertical shading. The renderer caches column
profiles, interpolates adjacent samples and blends the top of each wave.
`wallpaper_sample` and `wallpaper_fill` share the same screen coordinates
to keep translucent panels aligned with the background during a repaint.

Run `make test-surface` for checks on text clipping, ellipsis placement,
rounded rectangles and partial wallpaper repaints.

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
in over `DS_ANIM_FRAMES` (10) draws, and every panel is redrawn only when
something changed. The compositor keeps a damage list, so a frame repaints the
rectangles that changed, and it only rescans the whole screen when the list is
full.

## Preferences

`/SETTINGS.CFG` holds `theme=dark|light` and `accent=RRGGBB`. `gx_prefs_load`
reads it at startup in the desktop shell and each application.
`gx_prefs_save` writes it when Settings changes a control. A missing or
invalid preference falls back to its default. The defaults are Light and Azure.

## Where it is drawn

| Program | Uses the system for |
| --- | --- |
| `GFXSERVER.ELF` | the wallpaper, rounded frames with shadows and traffic lights, the dock and launcher windows being undecorated |
| `DESKTOP.ELF` | the floating dock, the launcher, notification cards, the cursor's hit targets |
| `FILES.ELF` | locations, path, search, list and grid views, preview pane, dialogs |
| `SETTINGS.ELF` | six pages, theme toggle and accent swatches |
| `MONITOR.ELF` | stat cards, a live sparkline and the process table |

The screenshots in `documentation/screenshots/gfx-*.png` are real QEMU
screendumps produced by `make test-gfx`; see `GRAPHICS_TESTING.md` for what
each one asserts.
