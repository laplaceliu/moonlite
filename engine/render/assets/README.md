# Embedded multilingual UI font

`ui_font.ttf` is the browser/WASM fallback font baked into the MoonLite renderer virtual file
system at `/moonlite/ui_font.ttf` (see `engine/render/CMakeLists.txt`). Browsers expose no OS font
files, so the engine ships its own subset to render both Latin/ASCII and Simplified Chinese UI text.

- Source: **Noto Sans CJK SC Medium** (`NotoSansCJK-Medium.ttc`, face index 2).
- Copyright: Google LLC / Adobe. Licensed under the **SIL Open Font License 1.1**.
- Subset coverage: ASCII `0x20-0x7E`, common punctuation/symbols, full GB2312 Level 1 + Level 2
  Hanzi (~7.5k codepoints), plus any non-ASCII glyphs used by the bundled starter-kits.
- Regeneration: extract face 2 of the TTC into a standalone TTF, then subset it with HarfBuzz
  (`subset-font` npm package, `notdef` outline enabled, hinting/layout closure disabled) using the
  charset above, and copy the result over `ui_font.ttf`.

Runtime loading lives in `ForwardPlusRenderer::load_ui_font_system()`; missing glyphs are rasterized
on demand by `FontAtlas::ensure_glyph()` into a 1024×1024 atlas.
