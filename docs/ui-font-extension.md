# UI and reader extension fontpack

[简体中文](ui-font-extension_zn.md)

## Selecting the system font

Selecting a font opens the preview page immediately with a loading message. The background preview loads one size using a file read cache sized according to the PSRAM budget without a complete font snapshot, while the active system font remains in use. Applying releases the preview before preparing the full font sizes. Failure retains the previous font; messages distinguish memory headroom, SD access, file access and format errors. Applying still requires enough memory to hold the active and replacement fonts together.

Place `.ttf` or `.otf` files in `metalio/e-ink/fonts_ttf/` on the SD card. In **Settings → System font**, select a font to preview it, then select **Apply**. Fonts appear as rows in a shared outlined group, with **Current** beside the current font; **Default font** restores the built-in font. Directory reads use viewport-sized batches; the interface does not create controls for the whole directory. Preview retains the list and its scroll position for an immediate return. Exact-sized filename data is cached in PSRAM according to available memory. Memory pressure evicts cached batches, which are reread only when needed. Leaving system font settings releases the filename cache. Applying a font updates the retained list without rebuilding Settings.

Opening the list locates the current font's batch by filename in the background, then scrolls to its row after loading. The default font or a missing file opens the first batch. Locating a file does not read font contents or create controls for other batches. Manual paging and returning from preview preserve the user's position.

System fonts use the existing FreeType renderer directly, without conversion. The 470 uses its native 30-pixel body and 25-pixel caption sizes. Preview and Apply use the same rendering path; preview resources are released before preparing the application resources. Separate icon and pixel fonts, independent reader body fonts, and startup drawing that reads Flash glyphs directly retain their own resources.

The selection is saved in NVS and restored after startup and SD mounting. System and reader TTF/OTF fonts share `TtfRuntime` and `TtfOpenFace`, always reading through file streams without complete-file snapshots. Preview and applied system fonts use the same file cache policy. The cache is capped at 2 MiB per source and sized by file size and the PSRAM budget. Sizes of the same source share the cache. Allocation failures fall back to a smaller cache or direct reads. A UI glyph metrics or bitmap request opens the file on its first SD read, reuses the handle within the request, and closes it before completion so standby and USB ownership changes can drain SD access. Paused media or a mount-generation change selects built-in fonts while retaining the user's selection. Background loading restores the selected font when media becomes available, before updating the stable font views. Old streams cannot read newly mounted media. File size and modification time use path-based `stat`; ESP-IDF FAT `fstat` does not provide modification times.

Foreground operations such as image decoding reclaim font-file windows and glyph bitmap caches through the existing shared mechanism. Busy windows are released after reading; subsequent misses read directly from the source file. System-font bitmap caches use at most 128 KiB per size. Missing optional caches still allow direct glyph rendering and do not prevent opening the font. Reader TTF/OTF fonts retain their existing reclaimable read windows and bitmap caches, plus an optional pagination-advance cache. Both uses share the FreeType PSRAM allocation entry without falling back to internal RAM.

Reader `.ef` fonts retain the character-interval index in PSRAM. Each font instance uses at most 512 KiB for glyph metadata, including cache indexes. Tables within that limit load completely; larger tables use a four-way cache that reads metadata on a miss and shares cached entries across layout, prewarming and rendering. Bitmaps load per glyph or per page using the existing 96 KiB page-bitmap cache. These allocations still check the shared memory budget and do not load all bitmap data.

## Installation

The built-in UI font uses the main fontpack in the Flash `font_data` partition first. It queries the SD extension only when a glyph is missing. Copy the extension to:

```text
metalio/e-ink/fonts/extended-fonts.fontpack
```

Upload `extended-fonts.fontpack` directly through the device Transfer page. With automatic classification enabled, `.fontpack` files are saved to `fonts/`, alongside `.ef` fonts. Keep the filename unchanged and choose Replace if it already exists. Reopen the book after saving completes. With classification disabled, open `fonts/` before uploading.

The filename is fixed. `SD_PATH_FONT_EXT` in `sd_paths.h` defines the full device path. The file uses EFNT v1 format. It does not write Flash or replace existing glyphs. TTF, OTF and reader `.ef` files cannot serve directly as UI extensions.

UI fallback applies to LVGL fonts created by `fontpack_lv_font_get()`, including the default UI font. The Flash main fontpack and the requested UI specification must remain available.

Reader fonts named `misans_20_2.ef`, `misans_25_2.ef`, `misans_30_2.ef`, `misans_35_2.ef`, `misans_40_2.ef`, `misans_45_2.ef` and `misans_50_2.ef` also support SD fallback at the same pixel size and 2 bpp, for chapter headings and body text. Existing `.ef` glyphs, line height and baseline retain priority. Reader fallback does not require the same size in Flash. Integration recognizes these filenames; other `.ef` names, directly loaded TTF/OTF fonts, separate icon fonts, pixel fonts and startup drawing that calls the Flash glyph API directly are outside this mechanism.

The Simplified and Traditional Chinese fontpack is maintained as a separate SD resource and is not embedded in firmware. See [Extended Fonts](../tools/fontpack/fonts/Extended-Fonts/README.md) for the fontpack, installation, checksums and original licensing notices.

## Building the file

Run the following from the repository root. The Python environment needs `freetype-py`. The source font must contain the extra characters; `extra-chars.txt` is a UTF-8 character list.

```sh
python tools/fontpack/build_fontpack.py --ttf YourFont.ttf --variants 20:2,25:2,30:2,35:2,40:2,45:2,50:2,30:4 --chars-file extra-chars.txt -o extended-fonts.fontpack --verify
```

`30:2` means 30 pixels at 2 bpp; `30:4` means 30 pixels at 4 bpp. Build the specifications used by the target UI. Lookup matches Unicode, size and bpp exactly, without substituting another specification or scaling on the device. Match the main font's appearance, baseline and height to avoid clipping and inconsistent layout.

The packed bitmap limit per glyph is 1024 bytes, defined by `FONT_GLYPH_BMP_MAX`. Evaluate cache and task stack budgets before increasing it. Include only the required characters to reduce file size and SD lookup work.

## Runtime behavior and limitations

- Flash glyphs retain zero-copy mmap access. SD lookup opens the file, performs a binary search, reads one glyph and closes the file before returning, allowing unmount and USB storage transitions.
- Glyphs and missing-glyph results share a 16-entry cache. About 17 KB of PSRAM is allocated after the first access to a valid extension file; the whole pack is never loaded. Entries expire after 5 seconds and are invalidated when the mount generation changes.
- SD cache pointers are never exposed as persistent LVGL bitmaps. Drawing copies the glyph and expands it into the buffer supplied by LVGL.
- An absent card, suspended SD access, missing file, unmatched specification or damaged pack makes the extension unavailable. Existing missing-glyph behavior applies; built-in glyphs remain available. Read errors and corruption are logged, with at least 5 seconds between retries after failure.
- Stop device filesystem access or safely unmount before replacing the file. Remount after copying is complete. Without remounting, old cache entries may remain for up to 5 seconds. File changes do not trigger a UI redraw.
- Cold reads require SD I/O. Many consecutive missing glyphs add layout and drawing latency; keep frequently used core UI glyphs in Flash.
