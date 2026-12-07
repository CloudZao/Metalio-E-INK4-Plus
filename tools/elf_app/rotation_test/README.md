# Screen rotation test

[中文](README_zn.md) | **English**

A small application for checking the ELF screen orientation API. The 397 and 470 share adaptive source code and require separate architecture builds. Firmware must provide `XZ_APP_CAP_ORIENTATION` and `XZ_APP_CAP_STATUS_BAR`; the content area must be at least 480 pixels wide and 380 pixels high. The app rejects older firmware without this API.

## Controls

- Select Portrait, Landscape left, Landscape right, or Upside down. An accepted request shows a waiting message; the completed layout reports the direction, content dimensions, and layout count.
- Tap the four targets labeled Top L, Top R, Bottom L, and Bottom R. Check that the reported target matches the tapped position. Targets occupy both sides of the lower control area to check coordinate mapping.
- Use Hide bar / Show bar at the bottom center. Check the changed content height, then rotate again. Global quick controls remain available by swiping down.
- Selecting the current direction or requesting the current status bar visibility should not increase the layout count. The count includes the initial registration notification.
- Enter standby and wake in different directions, then check the direction and targets. Exit and check that system pages return to their previous direction. Rotation waits while quick controls are visible.

Text follows the system language. Tap counts exist only in memory. The app does not use networking, subscribe to sensors, prevent standby, or rotate automatically.

## Build and install

Run from the repository root. Requirements: PowerShell, a working `python` command, and the matching compiler with `readelf` and `objcopy` in the same directory.

```powershell
./tools/elf_app/rotation_test/build.ps1 -Compiler '<full path to RISC-V compiler>' -Target esp32s31
./tools/elf_app/rotation_test/build.ps1 -Compiler '<full path to ESP32-S3 Xtensa compiler>' -Target esp32s3
```

The 470 outputs to `build/470/` and the 397 to `build/397/`. Each contains `rotation_test.elf` and a `manifest.json` generated from its current size and SHA256, using version `0.2.0`. These are build outputs, not a shared delivery directory. Keep architectures separate. Copy the matching pair to `metalio/e-ink/apps/rotation_test/` on the device SD card, following the [local installation format](../README.md#local-installation-manifest-example).

## Source and limitations

`rotation_test.c` manages direction controls, layout notifications, status text, and touch feedback. `icon.pbm` is the original icon. `build.ps1` uses the shared builder and generates the installation manifest. The host performs rotation; the app rebuilds its children from the layout callback without deleting the host root. See the [shared development guide](../README.md#screen-orientation-xz_app_cap_orientation) for API and lifecycle details.

This is a manual verification tool. Builds and simulations do not establish device touch accuracy, panel refresh behavior, or standby restoration.
