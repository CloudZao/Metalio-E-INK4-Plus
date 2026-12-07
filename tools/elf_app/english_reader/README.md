# English Reader

[中文](README_zn.md) | **English**

## Features and usage

Bundles offline chapters, 206 vocabulary cards and multiple-choice practice. Reading position and quiz results last for the current run only.

## Example

Open a chapter from the contents and page through it, then switch to vocabulary or practice. Reopening resets the session. The app does not read user library files.

## Source and call flow

`build_content.py` converts `book.txt` and `words.tsv` into `content.h`. `Show` formats the current mode; `Click` updates chapters, pages and quiz state. Text and vocabulary load with the ELF. The shared builder sets `XZ_APP_TARGET`: 397 uses 28 columns and eight lines per page; 470 uses 42 columns and 12 lines. Running the generator directly defaults to 470 pagination.

## Compatibility and limits

Requires at least 480×720 of content space. Lewis Carroll's Alice’s Adventures in Wonderland comes from [Project Gutenberg ebook 11](https://www.gutenberg.org/ebooks/11). Keep the complete license in `book.txt` and the reading appendix; check copyright conditions in the distribution jurisdiction.

[english_reader.c](english_reader.c) · [Shared interfaces and lifecycle](../README.md#5-capability-interfaces)

## Build and installation

From the repository root, activate the matching ESP toolchain and set `$compiler` to the full RISC-V compiler path:

```powershell
./tools/elf_app/build_app.ps1 -Compiler $compiler -AppDirectory ./tools/elf_app/english_reader -Target esp32s31 -OutputDirectory ./tools/elf_app/english_reader/build/470
./tools/elf_app/build_app.ps1 -Compiler '<ESP32-S3 compiler>' -AppDirectory ./tools/elf_app/english_reader -Target esp32s3 -OutputDirectory ./tools/elf_app/english_reader/build/397
```

Output is `build/470/english_reader.elf` relative to this app. See [shared instructions](../README.md#8-publishing-and-device-operations) for the environment, installation manifest and publication requirements.
