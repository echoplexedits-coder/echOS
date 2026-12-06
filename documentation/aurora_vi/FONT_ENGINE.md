# FONT_ENGINE — PROJECT AURORA VI

## Status: Not yet implemented

The current text renderer uses a single bitmap font stretched to all sizes.
Phase 6 (typography revolution) is planned but not started in this session.

## Planned approach

- Integrate a freestanding TrueType rasterizer (e.g. stb_truetype) into the
  freestanding kernel/user environment.
- Glyph cache keyed by (font, size, codepoint).
- Anti-aliased alpha-blended glyph rendering into surfaces.
- Font hierarchy: Display, Title, Heading, Body, Secondary, Small, Mono.
- Kerning, baseline, line-spacing metrics.
- Clipping and text measurement APIs.

## Blockers

- Freestanding port of a TrueType rasterizer and its memory requirements.
- Shared design tokens (Phase 7) depend on font metrics.
