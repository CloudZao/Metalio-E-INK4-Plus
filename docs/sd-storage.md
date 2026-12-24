# SD storage and data management

[中文](sd-storage_zn.md) | **English**

[Developer guidelines](#sd-storage-guidelines-for-developers) · [Path reference](#path-reference) · [Mounting and cleanup](#mounting-and-cleanup) · [System settings and reading summaries](#system-settings-and-reading-summaries) · [Factory reset](#factory-reset)

The firmware mounts the SD card at `/sdcard`. The product root is `/sdcard/metalio/e-ink/`. On a computer, open `metalio/e-ink/` directly on the card. Do not create a `sdcard/` folder. Paths below are relative to the product root except for the update packages listed separately.

## SD storage guidelines for developers

### Choose a directory by purpose

- Put user-managed files in existing resource directories such as `books/` and `wallpaper/`. Keep internal indexes, state and caches separate. Add a top-level product directory only for a distinct purpose that existing directories cannot serve.
- Check whether the existing configuration mirrors cover a new setting. A standalone settings file with its own read, write and reset behavior can live under `settings/`, as in `settings/bluetooth_audio_devices.json`. Group per-book, per-app and per-thread records in dedicated subdirectories. System services store their data under `settings/system/`.
- Place rebuildable caches, session files and work files under `temp/<feature>/`. Separate `cache/` and `work/` when needed. Each module cleans only its own recognized, inactive files. **Do not recursively clear `temp/`**. It can contain the only recoverable image or an unfinished installation.
- ELF apps use host interfaces for private state and app files. Installation, state and download directories have separate cleanup rules. See [App Store](app-store_en.md) and the [ELF developer guide](../tools/elf_app/README.md).

### Add or change a path

1. **Define the path.** Reuse or define shared path macros in [sd_paths.h](../main/infra/storage/sd_paths.h) under `SD_APP_ROOT` or an existing parent. Keep mount-point literals out of feature code. Use `SdUserPath()` for display. The owning module constructs dynamic filenames and relative paths in one place.
2. **Register directories.** Register fixed directories and their parents in `kSdDirectories` in [sd_layout.cc](../main/infra/storage/sd_layout.cc). `SdEnsureAppLayout()` prepares them. Call `SdEnsureDirectory()` before writing to a registered directory. For dynamic book, phone or app directories, validate the name and call `SdEnsureDir()` for each level below an existing parent. Keep files and dynamic directories out of the registry.
3. **Validate input.** Use `SdIsValidRelativePath()` on external paths and `SdIsValidFileName()` on every FAT name. Enforce the feature root. User filenames allow 246 UTF-8 bytes including the extension. AP web paths allow 511 bytes excluding the mount point. Reserve space for separators, staging suffixes and the terminator. Check the assembled path. Use `SdUtf8PrefixLength()` for display names. Reject truncated input paths.
4. **Protect writes.** Run file operations on existing background workers. Use [SdAccessTransaction](../main/boards/common/storage/sd_access.h) for the entire operation and serialize writes to the same target in the owning module. Check `SdAccessMountGeneration()` for asynchronous work tied to the original card. Preserve existing data on card removal, USB ownership, card changes and read failures. Initialize a new file only after confirming it is missing. Configuration mirrors have specific retry and recovery rules below.
5. **Choose a commit method.** Use [ReadJsonFile() and WriteJsonFile()](../main/infra/storage/json_file.h) for bounded JSON files and [WriteFileAtomic()](../main/infra/storage/file_write.h) for a complete buffer. Use [SdCommitFile()](../main/infra/storage/sd_file_commit.h) for a flushed and closed staging file. Check results and preserve recovery copies on failure. FAT provides no guarantee of atomicity across power loss or multiple files.
6. **Cover cleanup and verification.** Define behavior for creation, replacement, moves, deletion, uninstall and factory reset. Test legacy migration and failure recovery before removing old records. Verify the new record is readable. Check missing cards, low space, interrupted writes and card changes. Log operations, stages and error codes without exposing credentials, numbers, device addresses, user paths or content. Update both language versions of this reference.

For example, `SD_PATH_BT_AUDIO_DEVICES` derives from `SD_PATH_SETTINGS` and resolves to `/sdcard/metalio/e-ink/settings/bluetooth_audio_devices.json`. The parent directory is already registered.

Use `SdDataBookPath()` for book data, `SdDataBookWorkPath()` for pagination files and `SdDataWallpaperMetaPath()` for wallpaper names. These helpers in [sd_data_layout.h](../main/infra/storage/sd_data_layout.h) keep path generation and legacy lookups together. Image decoding and wallpaper saving use [SdCreateWorkFile()](../main/infra/storage/sd_work_file.h) to create exclusive work files. The caller must hold an SD transaction, close the file descriptor and remove the work file.

## Path reference

`<hash>` is the lowercase hexadecimal SHA-256 digest of the path relative to the book or wallpaper directory. `<prefix>` is its first character. `<hex8>` represents eight hexadecimal digits. `<installedName>` is the directory name chosen at installation and `<appId>` identifies the app. Replace placeholders with their values.

### User files and installations

| Path | Contents | Lifecycle and cleanup |
|:---|:---|:---|
| `books/` | Book files, optionally grouped in subdirectories. | Deleting a book leaves its reading records intact. |
| `wallpaper/` | User wallpapers, standby images and shutdown images. | The firmware supplies `bg_shutdown.a2i1` as a fallback. No matching file is required on the card. |
| `fonts/` | Reader fonts (`.ef`) and the `extended-fonts.fontpack` fallback glyph pack. | The default and alternate reader fonts are `misans_40_2.ef` and `font_misans_regular_25_2.ef`. |
| `fonts_ttf/` | Source fonts (`.ttf`, `.otf`) for the system and reader. | Converted reader fonts go in `fonts/`. Keep the source files. |
| `fonts_ime/zh-CN/` | Pinyin dictionary `pinyin-dictionary.bin` and accompanying licenses. | Downloads use a sibling `.tmp` file. The dictionary is replaced after validation. |
| `apps/<installedName>/` | Installation manifest `manifest.json`, executable `<installedName>.elf` and app-accessible subdirectories. | The store handles installation and recovery. Uninstall leaves user-added subdirectories intact. |
| `文件上传前必读说明.txt`, `Read_Before_Upload.txt` | Chinese and English upload instructions at the product root. | 397 and 397 Lite create missing files after a successful boot mount and keep existing copies. |

### Settings, personal data and diagnostics

| Path | Contents | Lifecycle and cleanup |
|:---|:---|:---|
| `settings/sys_config.json`, `settings/reader_data.json` | SD mirrors of system settings and reading summaries. | Each syncs with NVS separately. Factory reset updates selected fields and retains records for other devices. |
| `settings/wificonfig.json` | Wi-Fi networks and credentials. | Syncs separately. Pending NVS writes take precedence. Exclude this file from shared logs. |
| `settings/key_bindings.json` | Key assignments. | Factory reset clears the file and restores default bindings. |
| `settings/bluetooth_audio_devices.json` | Names and addresses of up to 16 recently connected Bluetooth headphones and speakers in transmit mode. | Read failures preserve the file. Factory reset clears the records on the card. |
| `settings/books/<filename>/<hash>/` | `reading.pos` stores progress and time, `bookmarks.bmk` stores bookmarks and `metadata.json` stores the book UUID, relative path and content fingerprint. | The folder name includes the book extension. Records survive book deletion and factory reset. |
| `settings/books/<filename>/<hash>-<bookKey>/` | If the content fingerprint changes at the same path, the reader archives the old records here. `<bookKey>` is the previous book UUID. | Keeps the old progress and bookmarks separate from the new book. |
| `settings/apps/<installedName>--<appId>/` | Private state `<key>.bin` and the host recording `recording.wav`. | Updates and factory reset preserve these files. Uninstall clears private files, backups and pending writes. |
| `settings/system/device/<MAC>/` | Owner avatar and nickname on domestic firmware, separate for each device. | Sync runs only on entry to User information. Factory reset clears the local profile on the mounted card and invalidates older copies on other cards. |
| `settings/system/telephony/` | Contacts `contacts.json` and call history `call_log.json`. | Factory reset clears both files and their staging and backup copies. |
| `settings/system/telephony/RingtoneMusic/` | User-supplied `.mp3` ringtones. | Factory reset clears the selection and retains the audio files. |
| `settings/system/sms/<number>/messages.json` | SMS conversations grouped by peer number. Directory names encode `*` as `%2A`. | Deleting a thread removes its files. Factory reset clears the SMS directory contents. |
| `settings/system/logs/` | Runtime log `metalio_logs.txt` and exported crash dump `metalio_coredump.elf`. | Dump replacement may use `.tmp` and `.previous`. Factory reset clears diagnostics. Check for sensitive data before sharing. |

### Caches, sessions and work files

| Path | Contents | Lifecycle and cleanup |
|:---|:---|:---|
| `temp/books/cache/<prefix>/` | Files use `<hash>` as the basename. Covers use `.a2l8` or `.a2i1`, TXT indexes use `.idx` and book structure indexes use `.rsi`. | Rebuildable. Cleanup also recognizes legacy `.cpg` files. |
| `temp/books/work/` | Pagination file `rpages-<id>.tmp` and offset index `rpages-<id>.tmp.idx`. | Released with the reading session. The first mount after boot cleans matching leftovers. |
| `temp/bwchat/messages/`, `temp/bwchat/images/` | Baiwen messages `mNNNNN.json` and A2UI images `<hex8>.bin`. Pending writes use `.tmp` with the same basename. | Cleared at initialization and factory reset. No writes without a card. Records last at most one boot session. |
| `temp/image/` | Progressive JPEG decoder work files `pj-<hex8>.tmp`. | First use cleans matching stale files. A cleanup failure defers creation. |
| `temp/wallpaper/work/` | Wallpaper save files `ws-<hex8>.tmp`. | Cleaned before saves or deletions. First mount also removes legacy `pj-` decoder files. |
| `temp/wallpaper/work/backup/<filename>` | Original image during replacement. | First mount restores a missing target or discards the backup if the target exists. It may be the only copy until recovery. |
| `temp/wallpaper/meta/<prefix>/<hash>.json` | Wallpaper display name. | Missing metadata falls back to the filename. Device deletion removes the metadata with the image. |
| `temp/app_store/<installedName>--<appId>/` | Package `download.part`, checkpoint `download.part.json`, pending manifest `manifest.json.part`, private writes `data-<key>.bin.part` and `recording.wav.part`. | Managed by the store and host. Removing checkpoints loses resume progress. Leave active downloads and commits untouched. |

### Staging and backup files beside the target

The writer owns these files. Similar names can represent different stages of a commit. Check active operations, the target and any backups before cleanup.

| Operation | Files and recovery purpose |
|:---|:---|
| Settings and records | `WriteFileAtomic()` uses `.tmp` and `.backup`. Wi-Fi settings use `.tmp` and `.bak`. System settings and reading summaries keep damaged content in `.invalid`. |
| Reading records | Migration of legacy `.pos` and `.bmk` files uses `.migrate` and `.migration-backup`. Recovery and cleanup also recognize legacy `.previous` and `.tmp.previous` variants where applicable. |
| Web uploads | Uploads use `.cz-<filename>.part` in the destination directory. Replacement protects the original in `.cz-<filename>.bak`. The `.cz-` prefix is reserved. |
| Resource downloads and font conversion | Cloud downloads can use `.tmp`. `SdCommitFile()` defaults to `.cloud-backup` when no backup path is supplied. Font conversion uses `.bmp.tmp`, `.tmp` and `.bak` beside the output file. |
| App installation and file writes | Checkpoints use `download.part.json.part` and `download.part.json.cloud-backup` in the download directory. `manifest.json.cloud-backup` and `<sha256>.elf` in the installation directory support rollback. App file operations use `.xz-write.part` and `.xz-download.part` in the target subdirectory. The `.xz-` prefix and `.cloud-backup` suffix are reserved. |

### Update packages at the card root

Local system updates read `Metalio-E-Ink4-Plus.bin`. Bluetooth chip updates read `BH1098-dongle-ota.bin`. Place both at the card root alongside `metalio/`. Verify compatibility with the board and chip before use. Each updater attempts to remove its package on success. Cancelling a system update leaves the package in place.

## Mounting and cleanup

**Mount and recovery.** On the first mount after boot, [SdCardManager](../main/boards/common/storage/SdCardManager.cc) calls [SdDataPrepare()](../main/infra/storage/sd_data_layout.cc) to prepare directories, clean pagination work files and recover wallpaper backups. Later mounts prepare directories without scanning or migrating the library. Existing `ui/` and `recordings/` folders remain untouched. The firmware does not create a default recordings folder or automatically move old chat caches or logs. When preparing upload instructions, the firmware tries to remove `README_UPLOAD.txt` from the card root and `上传前必读说明.txt` from the product root.

**Books and wallpapers.** Opening a book waits for its pending progress writes. On first open after an upgrade, the reader locates legacy records by path and removes migrated files only after verification. Failed migrations leave the originals available for retry. Progress snapshots include reading time by Beijing calendar day and the last valid reading update. Legacy progress and duration remain readable. Time without a reliable date basis is excluded from daily synchronization. Book caches and wallpaper metadata support legacy flat directories and sidecar files. Wallpaper names can still be read from `.meta.json` and `.meta`.

**Deletion and moves.** The bookshelf, on-device Files and web file manager share deletion traversal in `business/transfer/sd_files`. Bookshelf requests retain their books-root boundary, recursion depth limit and cancellation rules. Deleting a book removes its content, covers, indexes, and recent-reading entry. Its progress, reading time, bookmarks, and contribution to the device lifetime total are kept. Books that are opening or being read cannot be deleted. Queued progress is still saved. Legacy covers shared by a different format of the same title are kept while that book exists. Deleting an individual book cleans known paths. Legacy pagination work files with unknown session IDs are cleaned when their containing directory is removed. Recursive deletion processes books before sidecars.

Moving a book through the web file manager without changing its name moves its reading records and preserves its UUID. Choose a different destination if reading records already exist there. A move to a new path through USB or a filename change is treated as a new book. Deleting a wallpaper also removes its name metadata, save backup, and associated selections.

**USB access.** Stop device file operations before exporting the card over USB. Safely eject the drive after writing from a computer. Deleting files on a computer bypasses the device’s cleanup of related data.

## System settings and reading summaries

`settings/sys_config.json` and `settings/reader_data.json` are mirrored in local NVS. New files retain a `version: 1` marker; the marker does not gate imports. Duplicate fields and MAC records use the first match. Startup mounts the card and imports configuration before initializing network selection, time, charging, display and reader preferences. Valid JSON takes precedence over NVS. Missing files are created from NVS, with defaults for missing legacy settings. Migration reads registered NVS fields without scanning the library or moving `.pos` and `.bmk` files.

System `shared` settings cover theme, system font, volume, vibration, frontlight, reader layout and controls, narration settings, shelf, power, network, page turners, wallpapers, timezone, logging, ignored firmware and the store override. Registration and validation are in [user_config.cc](../main/sysmgmt/storage/user_config.cc). Wi-Fi credentials and key bindings retain their existing separate files.

`boards` groups settings by firmware board identifier. The 397, 397 Lite and 470 each have separate records for the domestic and global editions. Each record stores the system language (`ui/language`), setup guide status (`ui/setup_done`), chat provider (`chat_cloud/provider`) and NetEase local speech setting (`chat_cloud/yx_tts`). Local NVS also separates these preferences by edition, including when the device starts without a card. The guide defaults to `-1` (incomplete). Selecting **Get started** on the last page sets it to `0` (completed).

If any of these three fields are missing, the firmware fills them from the current edition’s NVS settings. With no valid saved preferences, the domestic edition defaults to Chinese and Baiwen AI, and the global edition defaults to English and NetEase AI. NetEase local speech defaults to on. The firmware ignores the former shared NVS values. Synchronization removes all copies of these three obsolete fields under `shared`, including those in duplicate groups, and preserves other settings.

Each board record also stores the charging current. The 397 and 397 Lite use `charge/ichg_ma`, and the 470 uses `charger/current_ma`. Entries in `devices` match `board/mac_address`; their `screen` holds edge offsets and saved default offsets, plus refresh profile, page effect and black depth on the 470. The 470 stores `battery/gauge` per device. The default `-1` requests detection and configuration, `0` identifies BQ27220 and `1` identifies CX2271. Set the local device’s `battery/gauge` to `-1` and restart to repeat detection and configuration. The BQ27220 configuration version, FCC initialization flag and UUID remain in local NVS. Missing board or device records are populated from local NVS; existing groups with invalid types are not replaced automatically. Shared `network/hardware` retains its saved value; set it to `-1` and restart to request detection.

Reading summaries contain `reader/rec0`–`rec3`, `hs_sec`, `hs_fin`, `hs_ok`, `hs_days` and `reader_boot/book`. Total seconds remain a string and daily statistics retain their existing encoding. Recent-reading paths share the AP transfer capacity, deducting the library-directory prefix without imposing a shorter limit. Per-book positions, time and bookmarks retain their auxiliary files and are not merged into JSON.

Without a card or while media access is unavailable, changes still persist in NVS. The NVS layer tracks successfully written fields and sends a lightweight notification after commit. Field notifications allocate no memory and do not change the NVS commit result. Runtime JSON synchronization reuses `TaskDomain::Storage`: commits already running there continue in sequence, while other tasks submit a coalesced job. Failed card writes retain pending fields and use the existing Wi-Fi storage retry entry point, with no additional worker or reply queue. Startup imports run before configuration caches initialize. Imports reuse NVS handles by namespace and leave unchanged-value comparisons to the SDK. File saves use `WriteFileAtomic()` and existing SD access transactions for flushing, staging and backup replacement.

After remounting, valid JSON takes precedence over unsynchronized local changes. Apart from filling missing settings and removing obsolete fields, updates replace only explicitly changed fields, retaining other boards, devices and unknown fields. Safely eject and restart after computer edits so hardware settings and cached UI preferences take full effect.

Invalid field types, ranges, enumerations or combinations use defaults mirrored to NVS while preserving the original JSON fields; warnings are summarized per file. Whole-file syntax damage attempts recovery from `.backup` or a complete `.tmp`. Without a usable recovery file, damaged content is retained as `.invalid` and that file's defaults are rebuilt and mirrored, without clearing unrelated NVS namespaces. Read errors or insufficient heap or stack headroom do not trigger a reset. The two files commit separately without cross-file atomicity.

Configuration file size, registered field count, ignored-version text, store address and daily-statistics text have no additional fixed capacity limits. Fields retain their existing business ranges and NVS and filesystem constraints. Parsing budgets internal RAM short strings separately from PSRAM nodes, text and print buffers, checks available task stack for recursion, and retains the original cJSON parser boundary. Checks run only when an import or write is pending; insufficient budget preserves NVS and the original file and defers synchronization. RTC format markers, legacy provisioning flags, account credentials, cloud connection parameters and factory-test state remain outside these files.

## Factory reset

Choose **Settings → Test → System actions → Factory reset**. Confirmation restores registered shared, current-board and local-MAC settings, including reading preferences. It resets the ringtone and call vibration and clears cached weather, aging-test resume state, saved Wi-Fi networks and passwords, BLE page-turner bonds and learned keys. It also clears WorkBuddy authorization, pending sessions and local connection settings for both chat services. Startup repeats the local reset before networking and BLE initialization to discard late writes. Factory reset sets the shared setup status to `-1`, so the next normal boot opens the guide again. The device UUID, panel VCOM calibration and server-side bindings remain.

Factory reset sets the local 470 device’s `battery/gauge` to `-1`. After restart, the background task clears the BQ27220 configuration version and FCC initialization flag, probes the gauge and applies the [board-specific battery settings](battery-soc-and-charge.md). The 397 uses a fixed BQ27220 and clears both flags during factory reset.

Only the card mounted at confirmation is cleared of separate Wi-Fi and key settings, saved Bluetooth audio devices, contacts, call history, SMS, chat messages and images, runtime logs and exported crash dumps. Key assignments return to defaults, with gestures and staying awake after rejecting calls enabled. Ringtone files, books, fonts, wallpapers, installed apps and app data remain. Recent books, startup resume, total reading time, finished count and daily totals reset. Per-book progress, time, bookmarks and metadata remain available for reading and synchronization.

Cancel leaves data unchanged. Retry if USB owns the card or the medium changes after confirmation. Without a card, the device clears local data first. System settings, reading summaries and an empty Wi-Fi list are written when storage becomes available. The pending empty list overwrites the Wi-Fi configuration even if you insert a different card. Key bindings, contacts and other personal files are never queued for deletion. The two configuration files commit independently, retaining other board and device records and unknown fields.

With a card mounted, the device clears personal files on the card first, including their temporary and backup files. If this step fails, background sync will not proceed to clear local authorizations or pairings. Once the local reset starts, the device retries interrupted local cleanup at the next boot. Deleted files cannot be restored. Check the original card and retry the reset.
