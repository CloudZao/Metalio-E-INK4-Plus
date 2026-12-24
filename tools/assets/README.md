# Firmware resource generators

[中文](README_zn.md) | **English**

This directory owns built-in firmware resource generation/compression, not app-private assets or delivery packages. Original assets stay in their resource directories; app `build_content.py` scripts stay with apps.

## Automatic build steps

- `generate_home_icon_pixels.py`: whole-image zlib-compressed A1 masks for Home, pixel theme, calendar and factory pass/fail icons, embedded in the application by `main/assets/assets.cmake`. Original assets and `resources` packaging remain separate.
- `generate_quick_control_icons.py`: quick-control icon data, invoked by the same CMake file.
- `generate_reading_icons.py` reads transparent PNGs grouped by use in `main/assets/embedded/reading/` and generates board-sized A1 masks for icons. Originals in `apps/` must share the same canvas and frame. The generator checks that the frames match, emits one `kReadingAppFrame` mask and stores each inner symbol separately. The landscape mask combines luminance and opacity, trims transparent margins and preserves the aspect ratio. The 470 uses A8 masks for the 16-level landscape and the translucent bamboo. The 397 uses dithered A1 masks for both illustrations. The build compresses them with zlib and links them into the application partition only.
- `compress_binary.py`: length-prefixed zlib data used for built-in shutdown images. Source and output are positional arguments.
- `compress_lvgl_font.py`: native LVGL `fmt_txt` bitmap compression, used by firmware font builds and imported by the pixel-font generator.
- `compress_freetype_names.py`: invoked by `main/CMakeLists.txt` to encode FreeType Adobe name mappings as prefix-sharing blocks, retaining every mapping and upstream license notice. `--source-dir` selects the upstream psnames directory; `--output-dir` selects a generated directory under the build tree. It uses only the Python standard library and does not modify third-party sources. Runtime lookups read Flash directly without a shared decompression cache.
- `gen_lang.py`: exports compile-time text from `main/assets/lang_home.cc` for firmware. Firmware runtime language tables compile that source directly.
- `pack_ap_fileman.py`: reads both web translations from the same catalog, replaces HTML resource identifiers with language-table references and compresses the results. HTML, catalog and output paths are supplied by the build.
- `attach_upgrade_resources.py`: post-build resource attachment invoked by root CMake. It changes the selected output image, not original pictures.

Consult script `--help` and CMake callers for exact arguments. Image/font generation needs Pillow; other dependencies follow script imports. Outputs overwrite their selected paths; never point them at original assets.

Maintain interface text in `main/assets/lang_home.cc`: `LANG_STRING_LIST` owns text that follows the device language, `LANG_WEB_STRING_LIST` owns web translations, and `LANG_EXTERNAL_LITERAL_LIST` owns compile-time constants for bilingual files and protocol messages. Weather names and recognition mappings also live there. Generated headers and compressed pages are build outputs; do not edit or track them separately.

## Manual regeneration

`generate_pixel_theme_font.py` builds pixel-theme numeric subsets from bundled Latin Modern Math and imports the adjacent `compress_lvgl_font.py`. Font sources/licenses remain in `tools/ttf-fonts/LatinModernMath/`; resource lookup is relative to `tools/`. Inspect `--help`, generated content and attribution when changing the generator.

See [UI documentation](../../main/ui/README.md) for callers and memory constraints and [partitions](../../partitions/README.md) for Flash resources. Reading font conversion, font packaging and A2I1 conversion have their own [tool entries](../README.md).
