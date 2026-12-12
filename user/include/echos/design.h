/*
 * EchOS desktop geometry and colours shared by the compositor, shell
 * and applications. The surface rasteriser uses 0x00RRGGBB.
 */
#ifndef ECHOS_DESIGN_H
#define ECHOS_DESIGN_H

/* ---- colour: the dark identity ------------------------------------------ */

/* Backgrounds, from the furthest surface to the closest. */
#define DS_BG_PRIMARY     0x17171Bu
#define DS_BG_SECONDARY   0x202026u
#define DS_SURFACE        0x292931u
#define DS_WINDOW         0x1E1E24u
#define DS_FLOATING       0x35353Eu
#define DS_HEADER         0x313138u

/* Glass tints. A panel is filled with its tint at a high alpha over the
 * wallpaper; these are the colours that tint is built from. */
#define DS_GLASS          0x434351u
#define DS_GLASS_EDGE     0x747486u   /* the top highlight of a glass pane */
#define DS_GLASS_DEEP     0x0D1520u

/* Accents: one azure family plus two supporting hues for charts. */
#define DS_ACCENT         0x1682F9u
#define DS_ACCENT_BRIGHT  0x75B7FFu
#define DS_ACCENT_DEEP    0x2F6BD6u
#define DS_CYAN           0x54D2E0u
#define DS_VIOLET         0x9E93FFu
#define DS_MINT           0x5EE0B2u

/* Text. */
#define DS_TEXT           0xF3F6FBu
#define DS_TEXT_SECONDARY 0xB8B8C3
#define DS_TEXT_MUTED     0x74849Au

/* Status. */
#define DS_SUCCESS        0x4FDBA6u
#define DS_WARNING        0xF2C063u
#define DS_ERROR          0xFF6B7Du

/* Borders and overlays. */
#define DS_BORDER         0x414149u
#define DS_BORDER_SOFT    0x383842u
#define DS_HAIRLINE       0x484856u
#define DS_OVERLAY        0x000000u

/* The menu bar and the Control Centre. */
#define DS_MENU_BG        0x0B111Bu
#define DS_MENU_TEXT      0xE9EEF7u
#define DS_MENU_HOVER     0x26364Eu
#define DS_MENUBAR_H       30
#define DS_MENU_ITEM_H     26
#define DS_MENU_W         244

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
#define DS_DOCK_HEIGHT    80
#define DS_DOCK_ITEM      54
#define DS_DOCK_HOVER     66
#define DS_DOCK_GAP       12
#define DS_DOCK_PAD       12
#define DS_DOCK_MARGIN    10
#define DS_DOCK_RADIUS    23
#define DS_DOCK_SEPARATOR  1
#define DS_DOCK_TIP_H     30

/* Centred app search panel. */
#define DS_LAUNCHER_W    510
#define DS_LAUNCHER_HEAD  98
#define DS_LAUNCHER_ROW   54
#define DS_LAUNCHER_FOOT  38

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
#define DS_ICON_TILE      DS_DOCK_ITEM

/* Spacing steps: every gap in the session is one of these. */
#define DS_SPACE_1         4
#define DS_SPACE_2         8
#define DS_SPACE_3        12
#define DS_SPACE_4        16
#define DS_SPACE_5        24
#define DS_SPACE_6        32

/* ---- typography ---------------------------------------------------------- */

/* Atlas sizes. Use gx_bold for bold body labels. */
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
#define DS_ANIM_FRAMES      2
#define DS_ANIM_DOCK_MS   140
#define DS_ANIM_PANEL_MS  180

#endif /* ECHOS_DESIGN_H */
