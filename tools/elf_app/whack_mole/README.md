# Whack-a-Mole

[中文](README_zn.md) | **English**

The 397 and 470 share `whack_mole.c`, the icon, and the resource generator. Tap moles in the nine-cell grid to score; select difficulty, start, pause, or return. Text follows the host language. The content area must be at least 480×720; layout uses the available dimensions and does not support landscape relayout.

`build_content.py` uses the original `icon.pbm` to generate image resources and an original audio loop in `assets.bin` and `mole_assets.h`. Source capability checks provide fallbacks when image or audio services are unavailable. The host manages periodic updates and removes callbacks on exit.

Run from the repository root with Python and the matching ESP toolchain. `readelf` and `objcopy` must be beside the compiler:

```powershell
./tools/elf_app/build_app.ps1 -Compiler '<full path to RISC-V compiler>' -AppDirectory ./tools/elf_app/whack_mole -Target esp32s31
./tools/elf_app/build_app.ps1 -Compiler '<full path to ESP32-S3 compiler>' -AppDirectory ./tools/elf_app/whack_mole -Target esp32s3
```

Outputs are `build/470/whack_mole.elf` and `build/397/whack_mole.elf`. Keep architectures separate. Building does not generate an installation manifest or publish the app. Create the matching manifest from the current ELF following the [shared instructions](../README.md#local-installation-manifest-example). Display, touch, and audio behavior require device verification.
