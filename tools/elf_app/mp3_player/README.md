# MP3 Player

[中文](README_zn.md) | **English**

A foreground ELF MP3 player with directory selection, previous/next, play/pause/resume, stop, URL downloads, URL streaming and file deletion. The UI follows the system language. It targets the 470 portrait content area and requires at least 480×600; 397 is unverified.

Upgrade to firmware supporting MP3, `XZ_APP_CAP_FILES` and managed networking first. Older firmware rejects entry when required capabilities are missing. Pause, standby and exit follow the [audio lifecycle](../README.md#audio-playback-xz_app_cap_audio); file work follows the [shared file interface](../README.md#app-files-and-url-downloads-xz_app_cap_files).

## Music folder and playback

Music stays under `metalio/e-ink/apps/mp3_player/music/` relative to the SD card root. The app prepares this folder on first use and discovers files dynamically. Adding, replacing or removing tracks does not require an ELF rebuild.

- The main screen shows four MP3s per page. Tap a filename to play it, use page controls to browse, or Refresh to rescan.
- Only regular files with a case-insensitive `.mp3` extension in this directory are listed. Subdirectories are not scanned. Listing and previous/next use filesystem directory order, without name sorting.
- Previous/next search the whole music directory and wrap at either end using background pagination. Stop also cancels a pending track search. Playback stops at track end; Play restarts it. Use system volume controls.
- Filenames and elapsed time are shown without tags, artwork, lyrics or seeking. Long filenames are shortened in the list; deletion confirmation shows the complete name.

File requests use `music/<filename>`; the host resolves it to the product-root relative `apps/mp3_player/music/<filename>` for playback. Do not modify the same file through USB or another tool during playback or file operations. Uninstall does not automatically remove manually added or downloaded music.

## URL downloads

Open Online, use Edit URL and Edit filename to open the system keyboard, then confirm the keyboard and press Download.

URLs are limited to 256 input characters, and filenames to 48 characters. Names must end in `.mp3`; path separators, drive letters and hidden names are rejected. All downloads go to `music/`. Existing files are not overwritten; choose another name or delete the old file first.

The app shows received KiB and supports cancellation with a five-minute total deadline. Completion is reported only after the host commits the file. Returning to the main screen refreshes the list. Other tracks can play while downloading, but deletion is disabled during download. Automatic idle standby is inhibited only during a download; manual power-key standby remains available. Standby, leaving or exit cancels downloads; retry after returning.

Only direct HTTP/HTTPS GET URLs requiring no additional headers are supported. Redirects, resume and login authentication are not automatic. An ordinary webpage is not an audio URL. The app does not display or log full URLs, tokens or upstream bodies from request errors.

## URL streaming

The **MP3 demo**, **Opus demo** and **WAV demo** buttons fill in a direct URL, select its format and start playback without typing. They use a W3School horse sound, an Espressif public Opus sample and an Alibaba Cloud public speech sample respectively. Addresses are maintained in `stream_presets` in `mp3_player.c`. External providers may change the files or service; custom URLs remain available.

Open **Online → Play from URL**, enter a direct audio URL, select MP3, Opus or WAV, then press the play button displaying that format. The format is selected explicitly rather than inferred from the URL suffix. Pause/resume and Stop control the current audio. Returning to the main view keeps playback active; selecting a local file replaces URL playback. The main view displays **URL audio**, which cannot be deleted through the file controls.

Streaming does not write to SD or change files in `music/`. Supported formats are MP3, Ogg-wrapped mono Opus and 16kHz mono 16-bit PCM WAV. See the [shared audio interface](../README.md#audio-playback-xz_app_cap_audio) for encoding restrictions, timeouts and lifecycle. Only direct HTTP/HTTPS audio responses are supported; web pages, redirects, live-stream protocols and authentication requiring custom headers are unsupported. Unknown duration displays `--:--`.

Firmware must advertise `XZ_APP_AUDIO_URL` in `audio_get_caps`. Older firmware disables the URL playback entry while keeping local playback and downloads available. Leaving the application foreground or entering standby stops network audio; start playback again on return.

## Delete a file

Press Delete, review the full filename and confirm, or cancel. Confirmation stops playback before submitting deletion. Brief file-handle conflicts receive a limited retry; persistent conflicts are reported without forcing deletion. Deletion cannot be undone. The list refreshes afterward; the app ELF, manifest and other directories are untouched.

## Test audio

The note sequences and synthesis code in `generate_audio.py` are the source material. Both original melodies may be used and distributed freely with this project; no third-party songs are included. Each lasts about 14.4 seconds and uses short envelopes at each note:

- `test-01.mp3`: Morning, 44.1kHz stereo, 128kbps CBR.
- `test-02.mp3`: Stroll, 22.05kHz mono, VBR.

Requires Python 3 and FFmpeg with `libmp3lame`. Run from the repository root:

```powershell
python tools/elf_app/mp3_player/generate_audio.py --ffmpeg '<FFmpeg executable>'
```

Outputs go to this app's `build/test-audio/`; intermediate WAV files are removed automatically. Generated audio and build artifacts are not tracked in Git.

## Build and installation

Prepare the 470 RISC-V toolchain using the [shared development guide](../README.md), then run from the repository root:

```powershell
./tools/elf_app/build_app.ps1 -Compiler '<470 RISC-V gcc>' -AppDirectory ./tools/elf_app/mp3_player -Target esp32s31
python tools/elf_app/mp3_player/package_test.py
```

Generate both audio files before packaging. The ELF and matching `manifest.json` are in `build/470/`. The package script checks the RISC-V ELF type and regenerates version, target, byte size and SHA256 for the current file. `tools/elf_app/mp3_player_470_test.zip` contains only the 470 app, local installation manifest and both audio files.

Extract the ZIP to the SD card root, preserving the directory tree. The app installs under `metalio/e-ink/apps/mp3_player/`, with audio in its `music/` subfolder. This is a local test package, without firmware, upload or Store publication.
