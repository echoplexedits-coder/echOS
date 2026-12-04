/*
 * EchOS — the design system: "Modern Futuristic Dark".
 *
 * Every surface in the graphics session takes its geometry and colour from
 * this header, so the compositor, the desktop shell and the applications
 * cannot drift apart. A value here is a design token, not a magic number
 * repeated in each program.
 *
 * Colour values are 0x00RRGGBB, the one pixel format the surface
 * rasteriser understands.
 */
#ifndef ECHOS_DESIGN_H
#define ECHOS_DESIGN_H

/* ---- colour -------------------------------------------------------------- */

/* Backgrounds, from the furthest surface to the closest. */
#define DS_BG_PRIMARY     0x080D18u
#define DS_BG_SECONDARY   0x0D1524u
#define DS_SURFACE        0x131E30u
#define DS_WINDOW         0x17243Au
#define DS_FLOATING       0x1D2B42u
#define DS_HEADER         0x1B2A40u

/* Accents. */
#define DS_ACCENT         0x438EFFu
#define DS_ACCENT_BRIGHT  0x65B4FFu
#define DS_CYAN           0x48D7E8u
#define DS_VIOLET         0x8B83FFu

/* Text. */
#define DS_TEXT           0xF1F5FCu
#define DS_TEXT_SECONDARY 0xA6B4C8u
#define DS_TEXT_MUTED     0x718198u

/* Status. */
#define DS_SUCCESS        0x43D6A0u
#define DS_WARNING        0xF5BD5Au
#define DS_ERROR          0xFF647Cu

/* Borders and overlays. */
#define DS_BORDER         0x24344Cu
#define DS_BORDER_SOFT    0x1B2A3Cu
#define DS_OVERLAY        0x000000u

/* ---- geometry ------------------------------------------------------------ */

/* Windows. */
#define DS_RADIUS_WINDOW  10
#define DS_RADIUS_PANEL   16
#define DS_RADIUS_CARD    10
#define DS_RADIUS_BUTTON   7
#define DS_TITLE_HEIGHT   26
#define DS_BORDER_WIDTH    1
#define DS_SHADOW_SPREAD   9
#define DS_SHADOW_OFFSET   5

/* The floating dock. */
#define DS_DOCK_HEIGHT    58
#define DS_DOCK_ITEM      44
#define DS_DOCK_GAP        8
#define DS_DOCK_PAD       10
#define DS_DOCK_MARGIN    12
#define DS_DOCK_SEPARATOR  1

/* The launcher panel, which opens above the dock. */
#define DS_LAUNCHER_W    388
#define DS_LAUNCHER_HEAD  56
#define DS_LAUNCHER_ROW   52
#define DS_LAUNCHER_GAP   16

/* Notifications and spacing. */
#define DS_TOAST_W       300
#define DS_TOAST_H        60
#define DS_TOAST_MARGIN   18
#define DS_TOAST_MS     5000

/* Icon sizes on the 16-unit design grid. */
#define DS_ICON_SMALL     12
#define DS_ICON_MEDIUM    18
#define DS_ICON_LARGE     28

/* Spacing steps. */
#define DS_SPACE_1         4
#define DS_SPACE_2         8
#define DS_SPACE_3        12
#define DS_SPACE_4        16
#define DS_SPACE_5        24

/* Restrained animation: one step of a transition, in milliseconds. */
#define DS_ANIM_STEP_MS    16
#define DS_ANIM_FRAMES      8

#endif /* ECHOS_DESIGN_H */
