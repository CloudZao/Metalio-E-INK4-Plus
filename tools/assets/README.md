# Firmware resource generators

[中文](README_zn.md) | **English**

This directory owns built-in firmware resource generation/compression, not app-private assets or delivery packages. Original assets stay in their resource directories; app `build_content.py` scripts stay with apps.

## Automatic build steps

- `generate_home_icon_pixels.py`: lossless tiled home icons, invoked by `main/assets/assets.cmake`.
- `generate_quick_control_icons.py`: quick-control icon data, invoked by the same CMake file.
- `compress_binary.py`: length-prefixed zlib data used for built-in shutdown images. Source and output are positional arguments.
- `compress_lvgl_font.py`: native LVGL `fmt_txt` bitmap compression, used by firmware font builds and imported by the pixel-font generator.
- `gen_lang.py`: exports compile-time text from `main/assets/lang_home.cc` for firmware and the reading emulator. Firmware runtime language tables compile that source directly.
- `pack_ap_fileman.py`: reads both web translations from the same catalog, replaces HTML resource identifiers with language-table references and compresses the results. HTML, catalog and output paths are supplied by the build.
- `attach_upgrade_resources.py`: post-build resource attachment invoked by root CMake. It changes the selected output image, not original pictures.

Consult script `--help` and CMake callers for exact arguments. Image/font generation needs Pillow; other dependencies follow script imports. Outputs overwrite their selected paths; never point them at original assets.

Maintain interface text in `main/assets/lang_home.cc`: `LANG_STRING_LIST` owns text that follows the device language, `LANG_WEB_STRING_LIST` owns web translations, and `LANG_EXTERNAL_LITERAL_LIST` owns compile-time constants for bilingual files and protocol messages. Weather names and recognition mappings also live there. Generated headers and compressed pages are build outputs; do not edit or track them separately.

## Manual regeneration

`generate_pixel_theme_font.py` builds pixel-theme numeric subsets from bundled Latin Modern Math and imports the adjacent `compress_lvgl_font.py`. Font sources/licenses remain in `tools/ttf-fonts/LatinModernMath/`; resource lookup is relative to `tools/`. Inspect `--help`, generated content and attribution when changing the generator.

See [UI documentation](../../main/ui/README.md) for callers and memory constraints and [partitions](../../partitions/README.md) for Flash resources. Reading font conversion, font packaging and A2I1 conversion have their own [tool entries](../README.md).
