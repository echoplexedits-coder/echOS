/*
 * EchOS — the design system: "Aurora Glass".
 *
 * Every surface in the graphics session takes its geometry and colour from
 * this header, so the compositor, the desktop shell and the applications
 * cannot drift apart. A value here is a design token, not a magic number
 * repeated in each program.
 *
 * The identity is built from four ideas, in this order:
 *
 *   depth      a nearly black navy field, then quieter layers above it,
 *              each one a little lighter than the one behind;
 *   glass      floating surfaces are a translucent tint over what is behind
 *              them plus a one pixel highlight on the top edge, so a panel
 *              reads as a pane of glass instead of a filled rectangle;
 *   restraint  one accent family (azure), used for selection, focus and
 *              emphasis, never as decoration;
 *   air        generous padding and a small number of type styles, so a
 *              screen is composed rather than filled.
 *
 * Colour values are 0x00RRGGBB, the one pixel format the surface
 * rasteriser understands.
 */
#ifndef ECHOS_DESIGN_H
#define ECHOS_DESIGN_H

/* ---- colour: the dark identity ------------------------------------------ */

/* Backgrounds, from the furthest surface to the closest. */
#define DS_BG_PRIMARY     0x060A12u
#define DS_BG_SECONDARY   0x0A111Cu
#define DS_SURFACE        0x101927u
#define DS_WINDOW         0x121C2Bu
#define DS_FLOATING       0x1A2434u
#define DS_HEADER         0x172335u

/* Glass tints. A panel is filled with its tint at a high alpha over the
 * wallpaper; these are the colours that tint is built from. */
#define DS_GLASS          0x223047u
#define DS_GLASS_EDGE     0x3B4D6Bu   /* the top highlight of a glass pane */
#define DS_GLASS_DEEP     0x0D1520u

/* Accents: one azure family plus two supporting hues for charts. */
#define DS_ACCENT         0x5A9BFFu
#define DS_ACCENT_BRIGHT  0x8FBEFFu
#define DS_ACCENT_DEEP    0x2F6BD6u
#define DS_CYAN           0x54D2E0u
#define DS_VIOLET         0x9E93FFu
#define DS_MINT           0x5EE0B2u

/* Text. */
#define DS_TEXT           0xF3F6FBu
#define DS_TEXT_SECONDARY 0xB0BCCC
#define DS_TEXT_MUTED     0x74849Au

/* Status. */
#define DS_SUCCESS        0x4FDBA6u
#define DS_WARNING        0xF2C063u
#define DS_ERROR          0xFF6B7Du

/* Borders and overlays. */
#define DS_BORDER         0x233146u
#define DS_BORDER_SOFT    0x17222Fu
#define DS_HAIRLINE       0x2C3D57u
#define DS_OVERLAY        0x000000u

/* The menu bar and the Control Centre. */
#define DS_MENU_BG        0x0B111Bu
#define DS_MENU_TEXT      0xE9EEF7u
#define DS_MENU_HOVER     0x26364Eu
#define DS_MENUBAR_H       30
#define DS_MENU_ITEM_H     26
#define DS_MENU_W         216

/* ---- colour: the light identity ----------------------------------------- */

#define DS_LIGHT_BG       0xE9EDF3u
#define DS_LIGHT_SURFACE  0xF6F8FBu
#define DS_LIGHT_WINDOW   0xFFFFFFu
#define DS_LIGHT_TEXT     0x18202Bu
#define DS_LIGHT_DIM      0x5D6A7Au
#define DS_LIGHT_BORDER   0xD2DAE5u

/* ---- geometry ------------------------------------------------------------ */

/* Windows. */
#define DS_RADIUS_WINDOW  12
#define DS_RADIUS_PANEL   20
#define DS_RADIUS_CARD    12
#define DS_RADIUS_BUTTON   8
#define DS_RADIUS_ICON    11
#define DS_TITLE_HEIGHT   32
#define DS_BORDER_WIDTH    1
#define DS_SHADOW_SPREAD  16
#define DS_SHADOW_OFFSET   8

/* Window controls: three 12 px dots, 20 px apart, on the left. */
#define DS_CONTROL_SIZE   12
#define DS_CONTROL_GAP    20
#define DS_CONTROL_INSET  18

/* The floating dock. */
#define DS_DOCK_HEIGHT    72
#define DS_DOCK_ITEM      48
#define DS_DOCK_HOVER     58
#define DS_DOCK_GAP       10
#define DS_DOCK_PAD       12
#define DS_DOCK_MARGIN    10
#define DS_DOCK_RADIUS    22
#define DS_DOCK_SEPARATOR  1
#define DS_DOCK_TIP_H     26

/* The launcher panel, which opens above the dock. */
#define DS_LAUNCHER_W    420
#define DS_LAUNCHER_HEAD  64
#define DS_LAUNCHER_ROW   54
#define DS_LAUNCHER_GAP   18
#define DS_LAUNCHER_FOOT  38
#define DS_SEARCH_H       34

/* Control Centre. */
#define DS_CC_W          360
#define DS_CC_H          470
#define DS_CC_MARGIN       8
#define DS_CC_TILE_H      62
#define DS_CC_RADIUS      18

/* Notifications and spacing. */
#define DS_TOAST_W       320
#define DS_TOAST_H        68
#define DS_TOAST_MARGIN   14
#define DS_TOAST_MS     5000

/* Icon sizes on the 16-unit design grid. */
#define DS_ICON_SMALL     12
#define DS_ICON_MEDIUM    18
#define DS_ICON_LARGE     28
#define DS_ICON_TILE      48

/* Spacing steps: every gap in the session is one of these. */
#define DS_SPACE_1         4
#define DS_SPACE_2         8
#define DS_SPACE_3        12
#define DS_SPACE_4        16
#define DS_SPACE_5        24
#define DS_SPACE_6        32

/* ---- typography ---------------------------------------------------------- */

/*
 * The session has one bitmap face at two scales and a tracked variant, so
 * type is a small, closed set: a display line (scale 2), a heading (scale 1
 * tracked, used for section labels in the small-caps style), body text
 * (scale 1) and a caption (scale 1, dimmed). These names exist so a screen
 * says `DS_TYPE_BODY` instead of a bare 1, and so a future face can change
 * the scale in one place.
 */
#define DS_TYPE_DISPLAY   2
#define DS_TYPE_TITLE     2
#define DS_TYPE_HEADING   1
#define DS_TYPE_BODY      1
#define DS_TYPE_CAPTION   1
#define DS_TRACK_HEADING  2
#define DS_TRACK_CAPTION  1

/* ---- animation ----------------------------------------------------------- */

/*
 * Animation is a short, frame-stepped reveal driven by the shell's event
 * loop, never a blocking wait: one step per loop iteration, a handful of
 * steps per transition. `DS_ANIM_FRAMES` is the length of a panel reveal,
 * `DS_ANIM_STEP_MS` the pause between steps.
 */
#define DS_ANIM_STEP_MS    16
#define DS_ANIM_FRAMES     10
#define DS_ANIM_DOCK_MS   140
#define DS_ANIM_PANEL_MS  180

#endif /* ECHOS_DESIGN_H */
