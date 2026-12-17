# Metalio E-Ink4-Plus

<p align="center">
  <img src="docs/images/product_en.png" alt="Metalio E-Ink4-Plus" width="720"/>
</p>

[中文](README_zn.md) | **English**

**Quick links**

- ESP-IDF docs: [ESP32-S31 Get Started](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32s31/get-started/index.html)
- Sibling product: [Metalio E-Ink 4](https://github.com/CloudZao/Metalio-E-INK4) (3.97" SPI)

- [Multi-board architecture, UI layout and integration](docs/hardware-adaptation.md)

Build profiles include `470`, `397`, `397-lite` and their `-global` variants. Activate ESP-IDF 6.1, then run `python tools/firmware/build_board.py <profile>`. Each profile uses a separate build directory. Hardware-specific constraints and resources are described in the integration guide.

- [App Store](docs/app-store_en.md)
- [ELF app developer guide](tools/elf_app/README.md)

ELF apps install independently on SD and support host-managed HTTP/HTTPS, WebSocket/WSS, TCP/TLS and UDP networking. See [ELF apps and development](tools/elf_app/README.md) for capabilities, compatibility and development.

---

## Contents

1. [Product overview](#1-product-overview)
2. [Core features](#2-core-features)
3. [Use cases](#3-use-cases)
4. [System architecture](#4-system-architecture)
5. [Hardware specs](#5-hardware-specs)
6. [Network architecture](#6-network-architecture)
7. [Peripherals and pins](#7-peripherals-and-pins)
8. [Schematics and docs](#8-schematics-and-docs)
9. [Software architecture](#9-software-architecture)
10. [Cloud services and APIs](#10-cloud-services-and-apis)
11. [Built-in apps](#11-built-in-apps)
12. [Protocols](#12-protocols)
13. [Development environment](#13-development-environment)
14. [Build and flash](#14-build-and-flash)
15. [Debug and FAQ](#15-debug-and-faq)

---

## 1. Product overview

**Metalio E-Ink4-Plus** is an open-source e-ink device for reading and AI-assistant scenarios. It uses a **4.7" parallel** e-paper panel (**ED047TC2**, native **1216x684** / UI portrait **684x1216**) driven by **EPDiy** and **TPS65185**, with **FT6336U** capacitive touch, cover-glass virtual keys, cool/warm frontlight, I2S mic/speaker via an external Bluetooth audio chip, microSD (**SDMMC 4-bit**), on-chip Wi-Fi, SC7A20H accelerometer, PCF8563 RTC, BQ27220 fuel gauge, vibration motor, and USB MSC virtual disk. The device supports cloud AI voice, local library reading, cloud content push, standby wallpapers, SD storage, and low-power management.

| Attribute | Description |
|:---|:---|
| **Product name** | Metalio E-Ink4-Plus |
| **Board id** | `metalio-e-ink4-plus` (`BOARD_NAME` / SoftAP prefix `MetalioEInk4Plus`) |
| **MCU** | **ESP32-S31** (RISC-V; Flash **16 MB**, Octal PSRAM @ **200 MHz**) |
| **Display** | 4.7" parallel e-paper, ED047TC2_1216; FT6336U touch; dual-channel frontlight |

Product data lives under SD `metalio/e-ink/`. The device supports cloud content push and reading progress sync. The e-paper UI uses full / partial refresh; lists and the reader do not scroll.

> Compared with [Metalio E-Ink 4](https://github.com/CloudZao/Metalio-E-INK4): Plus moves to **ESP32-S31**, a **larger parallel** panel + frontlight, and a different pin / USB architecture. Do not reuse the 397 SPI pin map.

---

## 2. Core features

### 2.1 AI voice

- **Streaming ASR / LLM / TTS**: WebSocket or MQTT+UDP
- **Baiwen AI**: Push-to-Talk + A2UI paged UI; can create Daily checklist items by voice (see [11.2](#112-baiwen-ai-assistant))

### 2.2 E-paper reading

- **Audiobook playback**: Online narration, speed and voice selection, previews and a stop timer require compatible service configuration. See [audiobook playback](docs/audiobook-playback-controls.en.md).
- **E-paper UI**: LVGL I1 / A2I1 via EPDiy; full and partial refresh; page the reader with bezel keys or volume keys (TCA9555 **P1.0** + / **P1.1** -); Settings lists move by viewport, show a scrollbar and stop between text lines
- **Logical UI size**: 680x1212 with 2px insets on all sides; standby and shutdown use the full 684x1216 panel (`DISPLAY_CONTENT_*` in `config.h`).
- **Library**: 3x3 cover grid -> detail -> body; `.ebook` / `.epub` / `.txt`
- **UI scheduling**: reader navigation and page pixels are prepared in background workers; input dispatch and result publication stay on the UI task. See [UI scheduling](docs/ui-scheduling.md).
- **Appearance**: Settings uses a grouped home page and separate detail pages. Theme, system font, frontlight and screen have separate entries; charging current is under Power. See [UI ownership and resources](docs/hardware-adaptation.md) for native fonts, shared controls and application layout boundaries.
- **Fonts**: System fonts can be selected, previewed and applied directly from `.ttf` / `.otf` files in SD `fonts_ttf/`. The built-in font uses Flash `font_data` and an SD extension for missing glyphs; see [building and installing an extension](docs/ui-font-extension.md). The supported MiSans `.ef` reader fonts also use same-size fallback; reader `.ef` fonts are stored on SD or downloaded via Transfer
- **Text layout**: Adjust paragraph, letter and line spacing, with first-line indentation from 0–3 characters. Select Top, Bottom, Left or Right to adjust each reading margin independently. Hold adjustment buttons to repeat; preferences save automatically. Backgrounds and underlines affect drawing without changing pagination. See [reader layout and cards](docs/ui-scheduling.md).
- **Text direction**: Nine setting cards open individual option pages. Horizontal or vertical writing is independent of screen rotation. Vertical columns can run left to right (default) or right to left, with underlines on the right of each column.
- **BLE page turner**: Supports `Free 2`, `Free3-R`, `Smart 1-E`, `HBTR002-X` and `HBTR003-X`. See [behavior and protocol details](docs/ui-scheduling.md) and the [BLE module directory](main/boards/common/bluetooth/). Turning the switch off or reaching the automatic connection timeout fully deinitializes BLE in the background. With the switch off, leaving manual discovery also releases the stack. Enabling or scanning again reinitializes BLE; saved devices and button bindings are retained.
- **Toolchain**: `tools/ebook/` converts PDF/EPUB/MOBI/TXT to device `.ebook` (with Web preview)

### 2.3 Local multimodal features

- **4G calls**: domestic cellular 397 and 470 devices support external-SIM dialing, contacts and outgoing call history. See [device use](docs/device-guide.md#4g-calls) for requirements and limits.
- **SMS**: domestic cellular variants support messaging, conversation search and incoming alerts. See [device use](docs/device-guide.md#sms) for requirements and limits.
- **Files**: browse the SD card, search, sort, create folders, rename, move and delete entries. See [device use](docs/device-guide.md#files) for operations and limits.
- **Daily checklist**: cloud sync + local cache (also shown on classic standby)
- **Wallpaper**: SD gallery; standby and power-off can each use a fullscreen wallpaper or a transparent wallpaper over the current screen
- **Transfer**: cloud push of books, wallpapers, fonts to SD
- **Quick controls**: swipe down in non-scrolling areas on any page for the active Wi-Fi or 4G switch on the left and vertical brightness and warm-light ratio sliders on the right. Swipe up outside the sliders or tap outside the panel to close it. Disabled during OTA upgrades and standby (11.6).
- **Sensors**: SC7A20H accel; PCF8563 RTC; BQ27220 gauge

### 2.4 Connectivity

- **Wi-Fi**: ESP32-S31 2.4 GHz; AP name like `MetalioEInk4Plus-xxxx`
- **Bluetooth audio**: external chip over UART AT, three modes (see [12.1](#121-bluetooth-audio-three-modes))
- **Virtual USB disk**: Transfer -> USB transfer exposes microSD as USB MSC (TinyUSB on S31 **HS UTMI**; path select via **ANA_SW** GPIO36)

### 2.5 Power and battery life

- **Single-cell Li-ion** + TI **BQ27220** (I2C 0x55); SOC is voltage-linear (see `docs/battery-soc-and-charge.md`)
- **Charging**: **USB -> CX25601N** (I2C 0x6B); default charge current **1000 mA**
- **Power key**: side key (TCA9555 **P1.7**); firmware pulses **P1.3** (`PWR_KEY_PULSE`) for software power-off
- **Idle policy** (Settings -> Power, `PowerPolicy`):
  - Inactivity shows a classic clock or wallpaper standby page; sliced light sleep starts after software cleanup and physical display refresh complete.
  - Power saving, Normal, and Performance CPU modes are available, with configurable network grace and accumulated standby power-off. The board configuration defines the standby delay. Manual Wi-Fi-off takes priority over automatic network recovery.
  - See the [low-power policy](main/sysmgmt/power/policy/README.en.md) for standby entry/exit software and hardware order, defaults, and limits.
- **Buttons**:
  - **POWER short press**: enter / leave standby overlay
  - **POWER long press ~3 s**: hard power-off
  - **BOOT long press ~500 ms**: Baiwen PTT / standby hold-through, etc. (`power_policy.h`)

PA enable is TCA9555 **P0.4** (`PA_EN`, NS4150 CTRL), policy-driven (phone/BT / Speaking / audio tests).

---

## 3. Use cases

The first page of the default theme includes these six apps.

| App | Typical use |
|:---|:---|
| **Daily checklist** | Cloud todos: sync, complete, delete |
| **Baiwen AI** | Push-to-talk Q&A with A2UI; can create Daily checklist items by voice |
| **Reader** | Local library browse and paged reading (volume keys P1.0 / P1.1) |
| **Wallpaper** | Wallpaper gallery; standby / shutdown art |
| **Transfer** | Cloud push of books, wallpapers, fonts |
| **Settings** | Wi-Fi, Bluetooth, pager, theme, system font, frontlight, screen, haptics, keys and gestures, chat, power, language, test, logs, about |

---

## 4. System architecture

```mermaid
flowchart TB
    ui["UI<br/>684x1216 LVGL e-paper | BOOT/POWER | bezel keys | frontlight"]
    apps["Apps<br/>Checklist / Baiwen AI / Reader / Wallpaper / Transfer / Settings / ..."]
    svc["Services<br/>AudioService | SdCardManager | PowerPolicy | BookSession | MCP"]
    proto["Protocols<br/>WebSocket | MQTT+UDP | HTTP API | BT AT"]
    board["Board<br/>WifiBoard | EPDiy Display | BTAudioCodec | Gauge"]
    drv["Drivers<br/>EPDiy/TPS65185 | FT6336U | I2S | SDMMC | I2C | UART | TCA9555"]

    subgraph hw["Hardware"]
        direction LR
        s31["ESP32-S31<br/>UI | Wi-Fi | audio orchestration"]
        bt["External BT audio"]
        epd["ED047TC2 parallel"]
    end

    cloud["Cloud<br/>ASR | LLM | TTS | checklist / push / library"]

    ui --> apps --> svc --> proto --> board --> drv --> hw
    proto <--> cloud
```

### 4.1 Voice data path (Baiwen)

```mermaid
flowchart LR
    hold["PTT hold<br/>BOOT / bezel HOME / on-screen"] --> mic["I2S mic"]
    mic --> enc["AudioService encode"]
    enc --> link["WebSocket / MQTT"]
    link --> asr["Cloud ASR"]
    asr --> llm["LLM"]
    llm --> tts["TTS (server can disable)"]
    llm --> a2ui["A2UI stream"]
    tts --> spk["I2S speaker"]
    a2ui --> page["E-paper paged render"]
```

---

## 5. Hardware specs

| Category | Spec |
|:---|:---|
| **MCU** | ESP32-S31; Flash 16 MB; Octal PSRAM @ 200 MHz |
| **Storage** | On-board Flash (`partitions/16m.csv`) + microSD (SDMMC **4-bit**) |
| **Display** | ED047TC2_1216, ~4.7", native 1216x684 / UI 684x1216; EPDiy parallel 8-bit; TPS65185 PMIC |
| **Touch** | FT6336U (I2C 0x38); INT=GPIO5; RST=TCA9555 **P1.2** (high = powered) |
| **Frontlight** | Cool GPIO6 / Warm GPIO7 (YX6016N EN/PWM) |
| **Bezel keys** | HOME / PREV / NEXT (FT coords; see [7.1](#71-esp32-s31-gpio)) |
| **Audio** | External BT audio + I2S duplex @ 16 kHz; codec / speaker / headset |
| **Network** | On-chip Wi-Fi |
| **Bluetooth** | External audio chip UART (GPIO 39/38, 115200); not ESP Classic BT stack |
| **Sensors** | SC7A20H accel (INT wired with TCA INT -> GPIO2); PCF8563 RTC (INT = TCA **P1.6**) |
| **Power** | Single-cell + BQ27220; CX25601N charger; TPS65185 for panel; rails via TCA **P0.5** / **P1.4** |
| **Haptics** | TCA9555 **P0.3** motor (active high; default ~50 ms pulse) |
| **Audio PA** | TCA9555 **P0.4** (`PA_EN`) |
| **Buttons** | BOOT (GPIO61); POWER = TCA **P1.7**; Vol+ = **P1.0**, Vol- = **P1.1** |
| **USB** | S31 HS UTMI MSC virtual disk; **ANA_SW** (GPIO36) selects path |

---

## 6. Network architecture

On first boot, the device detects and saves whether a 4G module is present. Later boots use the saved hardware type. Wi-Fi devices hide 4G and SIM controls. Detection does not require a SIM card or network registration.

Metalio E-Ink4-Plus is built around **ESP32-S31** with on-chip Wi-Fi:

```mermaid
flowchart TB
    s31["ESP32-S31<br/>LVGL | audio | Wi-Fi | SD | protocols"]
    bt["External BT audio"]
    epd["ED047TC2 + TPS65185"]

    s31 <-->|"UART1 115200<br/>TX=39 RX=38"| bt
    s31 -->|"parallel 8-bit + I2C TPS"| epd
```

| Unit | Role | Interface | Duties |
|:---|:---|:---|:---|
| **ESP32-S31** | Host | - | UI, audio orchestration, Wi-Fi, SD, protocols, MCP, reader |
| **BT audio** | Codec / speaker / headset | UART AT + I2S | Three modes (12.1) |
| **TPS65185** | Panel PMIC | I2C via TCA control pins | VCOM / power-up / PWR_GOOD |

> Use the switch in **Settings → Wi-Fi** for Wi-Fi, or open **Settings → Cellular network** for the 4G switch, SIM selection and network information. Enabling the other network first asks for confirmation. Confirming switches the connection mode and restarts the device; canceling keeps the current network. In 4G mode, its switch directly controls the cellular radio. Switching SIM cards takes effect after modem communication is restored and the device restarts.

Keys & gestures: enable or disable horizontal swipe recognition and assign short and long key presses under Settings → Keys & gestures. Swipe right for the default previous-page action and left for the default next-page action, independently of custom key assignments. Configuration is stored on SD. See [Keys & gestures](docs/key-bindings.md) for details.

Wi-Fi settings are saved to NVS and `metalio/e-ink/settings/wificonfig.json` on the SD card. Boot imports the card configuration. See [Wi-Fi configuration and SD synchronization (Chinese)](docs/wifi-config.md) for the format, recovery rules, and plaintext password handling.

---

## 7. Peripherals and pins

Pins: `main/boards/metalio-e-ink4-plus/config.h`  
Board glue: `main/boards/common/display/epdiy/panel/epd_board_adapter.c`\
(Hardware rev notes in `config.h`: e.g. XSTL / MODE for V1.3-V1.4.)

### 7.1 ESP32-S31 GPIO

| Function | GPIO | Notes |
|:---|:---:|:---|
| I2C SDA | 0 | Shared: TCA9555, FT6336U, BQ27220, RTC, charger, accel, TPS65185 |
| I2C SCL | 1 | |
| IO expander INT | 2 | TCA (+ accel INT wired) |
| EPD XSTL | 4 | V1.3/V1.4 |
| Touch INT | 5 | FT6336U |
| Frontlight cool | 6 | |
| Frontlight warm | 7 | |
| EPD D0-D7 | 8-15 | Parallel data |
| EPD XCL / XLE / XOE | 16 / 17 / 18 | |
| EPD MODE | 19 | V1.4 |
| SDMMC D0-D3 | 20-23 | 4-bit |
| SDMMC CLK / CMD | 24 / 25 | |
| EPD SPV / BORDER / CKV | 35 / 37 / 40 | |
| ANA_SW | 36 | MSC path select (low = virtual disk) |
| BT audio TX / RX | 39 / 38 | UART1, 115200 |
| I2S BCLK / WS / DOUT / DIN | 42 / 43 / 44 / 45 | Duplex |
| BOOT | 61 | |

**Bezel virtual-key coordinates** (FT native; Y~1600 is outside the panel):

| Key | X | Y | Typical use |
|:---|:---:|:---:|:---|
| HOME | 100 | 1600 | Back / Baiwen PTT long-press |
| PREV | 200 | 1600 | Back / previous page |
| NEXT | 300 | 1600 | Next page |

### 7.2 TCA9555 (I2C 16-bit, addr 0x20)

| Logic pin | HW | Dir | Function |
|:---|:---|:---:|:---|
| VCOM_CTRL | P0.0 | OUT | TPS65185 VCOM |
| PWRUP | P0.1 | OUT | TPS65185 power-up |
| WAKEUP | P0.2 | OUT | TPS65185 wake |
| MOTOR | P0.3 | OUT | Vibration (active high) |
| PA_EN | P0.4 | OUT | NS4150 PA enable |
| CAM_SCR_EN | P0.5 | OUT | Camera/screen rail |
| PWR_GOOD | P0.7 | IN | TPS65185 PG |
| VOLUME_UP | P1.0 | IN | Volume + |
| VOLUME_DOWN | P1.1 | IN | Volume - |
| TP_RST | P1.2 | OUT | FT6336 power/RST (high = on) |
| PWR_KEY_PULSE | P1.3 | OUT | Shutdown pulse to power IC |
| BT_PA_PWR | P1.4 | OUT | BT + PA rail |
| RTC_INT | P1.6 | IN | PCF8563 INT |
| POWER | P1.7 | IN | Power key |

> Schematic "P1x" means Port1 bit x -- do not confuse with decimal pin numbers.

### 7.3 I2C addresses

| Device | 7-bit addr | Notes |
|:---|:---:|:---|
| TCA9555 | 0x20 | IO expander |
| FT6336U | 0x38 | Touch |
| PCF8563 | 0x51 | RTC |
| BQ27220 | 0x55 | Fuel gauge |
| CX25601N | 0x6B | Charger |
| SC7A20H | 0x19 (alt 0x18) | Accel |
| TPS65185 | (PMIC) | Panel boost / VCOM |

### 7.4 Peripheral diagram

```mermaid
flowchart LR
    subgraph s31["ESP32-S31"]
        i2c["I2C 0/1"]
        i2s["I2S"]
        par["Parallel EPD"]
        sdmmc["SDMMC 4-bit"]
        uartbt["UART1 BT"]
        usb["USB HS UTMI"]
        fl["GPIO6/7 FL"]
    end

    i2c --> tca["TCA9555"]
    i2c --> ft["FT6336U"]
    i2c --> bq["BQ27220"]
    i2c --> rtc["PCF8563"]
    i2c --> cx["CX25601N"]
    i2c --> acc["SC7A20H"]
    i2c --> tps["TPS65185"]
    par --> epd["1216x684 EPD"]
    i2s --> audio["Mic / Spk via BT codec"]
    sdmmc <--> sd["microSD"]
    uartbt <--> bt["BT audio"]
    usb --> msc["MSC virtual disk"]
    fl --> lamp["Cool / Warm FL"]
    tca --> tps
```

---

## 8. Schematics and docs

| Doc | Path |
|:---|:---|
| Battery / charge policy | [docs/battery-soc-and-charge.md](docs/battery-soc-and-charge.md) |
| EPD Bayer dither | [docs/epd-bayer-dither-gray.md](docs/epd-bayer-dither-gray.md) |
| SPV timing investigation | [docs/epd-spv-investigation.en.md](docs/epd-spv-investigation.en.md) |
| SD font / resources | [docs/sd-font-resources-upgrade.md](docs/sd-font-resources-upgrade.md) |

Firmware pin truth is `config.h` / `epd_board_adapter.*`. If schematics are published elsewhere, follow the hardware team docs.

---

## 9. Software architecture

Firmware is based on xiaozhi-esp32, customized for `metalio-e-ink4-plus`. CMake project name `Metalio-E-Ink4-Plus`.

### 9.1 Layers

| Layer | Path / module | Role |
|:---|:---|:---|
| **Entry** | `main.cc` -> `Application` | Boot, event loop, state machine |
| **Board** | `boards/metalio-e-ink4-plus/` | HW init, EPDiy, touch, keys, frontlight |
| **Display** | `display/screen/*`, `lv_adapter_*` | Apps, e-paper refresh, status bar |
| **Reader** | `reader/`, `tools/ebook/` | Book session, `.ebook` toolchain |
| **Audio** | `audio/` + BT UART | Codec, record / play |
| **Protocols** | `protocols/` | WebSocket, MQTT+UDP |
| **MCP** | `mcp_server.cc` | On-device Model Context Protocol |
| **Power** | `boards/common/power/policy/` | Power tiers, standby, shutdown |
| **Common** | `boards/common/` | Wi-Fi, SD, gauge, USB MSC, BT codec |

The display uses a 30-phase image waveform table, preserving existing phase counts and the TPS65185 power driver. The S31 parallel path reuses its line queues to prefill the next phase during the current scan, targeting an 85 Hz phase cadence. Use `EpdTiming` for the measured rate and validate display quality on the target device.

`EpdTiming` reports the software-measured SPV phase rate after updates with at least two completed phases. This is distinct from the full-image refresh rate.

Common display scheduling coordinates rendering with physical updates while input and cancellation remain active. Shared book-cover cells load images in a bounded background worker. See the [display documentation](main/ui/README.md#rendering-and-resource-preparation) for the UI submission and lifetime rules.

### 9.2 State machine

Baiwen AI keeps networking available while in the foreground without using the idle network grace timer. Automatic standby still follows the system setting. Entering standby stops voice work and releases the page network hold; user wake restores the connection when the page remains open, without starting recording. Background waits do not reset user inactivity, and the manual Wi-Fi switch takes precedence.

After startup, `app_main` returns so the SDK can reclaim its stack. At runtime, `MainEventLoop` only receives and dispatches events. `TaskExecutor` routes bounded messages to separate serial workers for voice sessions, network control, storage, local audio, cleanup, longer network jobs, image processing and file transfers. Control workers use internal-RAM stacks; cleanup, network I/O and image workers use PSRAM stacks. Workers retire when idle; active audio sessions retain their control workers. Submission takes only the short queue lock and does not wait for business execution or queue space. A rejected submission returns `false` so the caller can recover or retain the context for retry. Voice callbacks do not drain their queue recursively; sending yields after at most eight audio packets. Stop intents and asynchronous audio releases survive queue pressure. Audio test initialization reuses the audio worker with cancellation checks, and reacquiring a client cancels its pending release. NetEase text and sentence-boundary transitions retry in receive order; at most 32 unacknowledged boundaries are retained, favoring newer boundaries during sustained congestion.

`ScreenLvAsync` and `ScreenLvAsyncUrgent` use separate normal and priority UI queues consumed by the existing LVGL tick, independently of the application dispatcher. Accepted messages transfer context ownership to the callback; rejected messages remain the sender's responsibility. Existing page generations and cancellation flags protect late results. Network waits, HTTP shutdown and hardware teardown stay outside UI callbacks; NVS operations require internal-RAM stacks.

`Application` states include starting -> configuring -> idle -> connecting -> listening <-> speaking, plus upgrading / activating / fatal_error, etc.

- **idle**: Baiwen and similar pages declare network needs via `PowerNeed` / audio session
- **listening / speaking**: streaming ASR / TTS
- **OTA**: dual slots `ota_0` / `ota_1`; fullscreen `OtaUpgradeScreen`
  Network OTA erases the inactive target slot before opening the download connection; image validation must succeed before the boot slot is switched.

SD card upgrade: copy the application firmware `Metalio-E-Ink4-Plus.bin` for this device to the SD card root (do not use the full `merged-binary.bin` image). Insert the card, restart the device, and confirm the upgrade when prompted. Wait for completion and the automatic restart. Keep the device powered and the card inserted throughout the upgrade. Wi-Fi is not required.

Touch firmware: startup checks the FT6336U version and updates versions other than `0x04` to `0x04`; matching versions are skipped. Keep power connected during the update. See [touch firmware documentation](main/boards/common/input/touch/ft6336u/firmware/README.en.md) for panel compatibility, configuration and recovery limits.

### 9.3 Board init order

Approx. `MetalioEInk4PlusBoard` constructor sequence:

```mermaid
flowchart TD
    s1["1. EpdPanel_Init<br/>I2C + TCA + TPS65185 + EPDiy"] --> s2["2. SD + JSON/NVS settings -> Network init"]
    s2 --> s3["3. Touch firmware -> Gauge/charger -> Frontlight"]
    s3 --> s4["4. RTC -> Accel -> FT6336U touch"]
    s4 --> s5["5. Display create -> Vibration"]
    s5 --> s6["6. Wi-Fi configuration sync -> Keys"]
    s6 --> s7["7. System monitor + PowerPolicy -> Bluetooth audio"]
```

### 9.4 Tree (excerpt)

```text
main/
├─ sysmgmt/                         # Lifecycle and cross-module coordination
├─ business/                       # Reading, conversation, store and workbuddy
├─ infra/                          # Audio, networking, protocols, storage and OTA
├─ ui/                             # Screens, drawing and display integration
├─ assets/                         # Fonts, images, languages and resource profiles
└─ boards/                         # Board configuration and hardware implementations

partitions/16m.csv                 # Shared partition table
patches/                          # SDK and dependency compatibility patches
tools/                            # Build, packaging and maintenance tools
docs/                             # Developer documentation
```

A shared UI dispatcher owns key actions; system lifecycle code coordinates network recovery and shutdown, while board implementations own hardware sequencing. See [multi-board architecture](docs/hardware-adaptation.md) for integration contracts.

### 9.5 Flash partitions (`sdkconfig` -> `partitions/16m.csv`)

Both boards share one table. See the [partition documentation](partitions/README.md) for configuration and compatibility requirements.

| Partition | ~Size | Use |
|:---|:---|:---|
| nvs / otadata / phy_init | 16K / 8K / 4K | NVS, OTA meta, PHY |
| model | 400K | Model partition (SPIFFS) |
| ota_0 / ota_1 | 5MB each | Dual OTA apps |
| resources | 400K | Resource SPIFFS |
| font_data | 5MB | UI fontpack (mmap) |
| coredump | 64K | Crash dump |

> Partition table offset: `CONFIG_PARTITION_TABLE_OFFSET=0x8000`.

---

## 10. Cloud services and APIs

Cloud services are configured in `main/infra/network/endpoints/cloudzao_endpoints.c` / `cloudzao_endpoints.h` and device settings. Voice services, APP push and cloud checklists require compatible service configuration and credentials. Local reading, wallpapers, AP, Wi-Fi and USB transfer do not require this configuration.

Network time is synchronized at boot; an offline start skips synchronization until the next boot. System time and new RTC writes use UTC, with a cached timezone offset for display. Timezone and daylight-saving changes take effect after the next successful boot sync. Failed timezone queries use a saved offset; without one, NTP fallback is skipped. HTTP timezone data is unauthenticated, and IP geolocation follows the network exit, including VPNs. DNS, outbound HTTP port 80 and UDP port 123 must be available.

Primary voice transport remains **WebSocket / MQTT+UDP**. Device tools can be exposed via **MCP**.

In Baiwen AI, ask the assistant to look at or identify something to request a photo. Hardware is probed on first camera use, and the photo tool is enabled only after successful detection. Restart the device after reconnecting a camera. The GC2145 captures a 640×480 color JPEG, and the photo and question are processed by the vision service configured on the server. This service requires separate configuration; configuring cloud file upload alone does not enable vision recognition. A busy camera, capture failure or missing service configuration returns an error. Capture and hardware JPEG encoding share the factory test hardware lock and release camera and display resources before upload. The factory test retains its local grayscale preview.

---

## 11. Built-in apps

See `home_screen.cc` for pagination of built-in and installed apps.

### 11.0 Home apps

| App | Description |
|:---|:---|
| **Daily checklist** | Cloud checklist + local cache; complete / delete / multi-select; VK paging |
| **Baiwen AI** | Voice assistant + A2UI paging; can create Daily checklist items by voice (11.2) |
| **Reader** | Library 3x3 -> detail -> body; volume keys (P1.0 / P1.1) paging (11.3) |
| **Wallpaper** | SD gallery; shutdown / standby (11.4) |
| **Transfer** | Unified push list for books / wallpapers / fonts (11.5) |
| **Settings** | Grouped home with connection, display, preference and system pages |

System pages (no home icon): **standby**, **OTA upgrade**, Settings-embedded **Bluetooth**.

---

### 11.1 Daily checklist (task)

- Reads `checklist_cache`; can refresh from API
- Complete / delete / multi-select; no scroll -- use virtual keys
- Classic standby shows a read-only todo summary

### 11.2 Baiwen AI (assistant)

See `main/ui/apps/assistant/README.md`.

- Enter page: start voice session; leave: stop
- **Multi-source PTT**: hold BOOT or the bottom talk button for about **500 ms** to listen; release to end. Tap the conversation area to turn pages.
- **Photo questions**: Baiwen supports one pending photo, a floating thumbnail, deletion and an overlay viewer. Send submits a default image question over WebSocket after upload; releasing a photo-associated recording uploads the image before submitting the recording end message. A new recording replaces the previous question without cancelling its upload. Ordinary recordings do not include earlier photos. The backend must enable vision. See [assistant screen](main/ui/apps/assistant/README.md) for protocol and retry behavior.
- Server sends **A2UI**; device pages by glyph metrics; `vk_prev` / `vk_next`
- **Create Daily checklist by voice**: conversation can create todos on the cloud checklist and refresh local `checklist_cache`
- Session may persist under `/sdcard/metalio/e-ink/chat_log/` (cleared on boot; RAM-only without SD)
- Image cache: `.../a2ui_cache/` (cleared on boot)
- Settings -> Conversation follows server TTS preference

### 11.3 Reader (book)

- Path: `/sdcard/metalio/e-ink/books` (user-facing `metalio/e-ink/books`)
- Formats: `.ebook` / `.epub` / `.txt`; legacy `.txt.idx` for resume compatibility; cover cache in `.a2l8` or `.a2i1` format
- EPUB chapter navigation reads EPUB 3 nav with EPUB 2 NCX fallback, retains directory hierarchy, and opens the page containing each target anchor. Native directory targets start a new page even when several chapters share one content document; duplicate targets do not add blank pages. Multiple entries may target the same content document. Missing anchors fall back to the document start. Text EPUBs without a usable native directory show no table of contents; spine file numbers are not inserted as body headings. Navigation is parsed as a stream without fixed file-size or entry-count limits; capacity depends on available memory. Nesting depth is limited to 64 and labels to 1,024 bytes. Failed navigation parsing falls back to NCX when available. Image and cover loading skip navigation parsing. Horizontal EPUB and .ebook text uses glyph widths for English word wrapping: after reserving room for a hyphen, words move to the next line when more than five letters remain; otherwise a display-only hyphen marks the split. Words wider than a full line are split across lines. If the first contents target follows the first book page, the nine-row contents view includes a Home entry. Its label follows the book language: EPUB uses the OPF language declaration; missing declarations, TXT and .ebook use a bounded heuristic over chapter titles, with Home as the fallback.
- Page numbers show the current page within the current chapter. Percentages follow source content positions; only the active chapter is paginated. Chapter transitions show “Loading chapter…” when necessary. TXT files without detected chapters use streaming page turns and display `--/--` for page totals. Resume first shows one page from a stable source anchor, then completes chapter pagination and contents structure in the background, retaining legacy compatibility. Background scans, structural caching and limitations are described in [reader scheduling](docs/ui-scheduling.md).
- Reading settings → Text layout → Illustrations is enabled by default and saved automatically. Turn it off to replace book images with “[Illustration]” and reflow the text. The Chinese interface shows “[插图]”. Turn it back on to restore images.
- Images shrink proportionally without enlarging small originals. Pagination and rendering share image slot dimensions, with images centered horizontally and vertically within each slot.
- Grayscale images use fixed level-5 darkening (gamma 2.0), covering reading illustrations, covers, wallpaper thumbnails and previews, standby and shutdown wallpapers, photos, and assistant images. Midtones are darkened only during drawing, preserving pure black and white, source images, and caches. Text antialiasing and UI backgrounds remain unchanged; content configured for black-and-white display retains that policy. All refresh profiles and full-screen wallpapers share the same darkening curve and 16-level grayscale quantization rule.
- EPUBs whose reading-order documents each contain one image and no body text, and `.ebook` files marked as page images, use full-page image reading. Images fit proportionally within the drawable area after subtracting all four reading margins and the footer. Chapter headings are not inserted. Text fonts, line spacing, paragraph gaps, underlines, text antialiasing, writing mode, and reading backgrounds do not affect these pages; all settings remain available, including font selection and management. Text preferences are saved with a notice that they do not apply to comics; they take effect when opening a text book. Margins, screen orientation, footer, and page-turn settings remain available. Complex CSS, image rotation, and synthetic spreads are not fully supported. Books exceeding the image-page inspection budget use normal text-and-image layout.
- Comic footers use page numbers, and the progress panel offers previous/next page navigation. The current image loads first, followed by alternating forward/backward prefetch. Prefetch expands one image at a time within the memory budget, without a fixed image-count limit, while retaining decoding and system memory reserves. Public memory-intensive operations pause prefetch and can reclaim unused caches. Cache hits display directly; misses show a centered loading message. Prefetch does not refresh the screen. Opening settings pauses prefetch. Orientation or drawable-area changes clear old-size entries; standby SD detachment and book closure release the cache.
- When powered off from a reading page (including standby over that page), the device saves the book and reading position. The next boot opens that book directly after SD initialization, using the normal reader controls. Missing SD cards or book files return to Home; open failures use the existing reader error screen. Forced power cuts do not guarantee the latest position or automatic restoration.
- TXT supports UTF-8 and GB18030 (including GBK/GB2312) with streaming decoding; no full-book conversion is required. Contents detection accepts Chinese chapter headings without leading indentation and English numbered headings with optional indentation, up to 60 characters. English chapter numbers and names on consecutive lines form one heading; standalone Roman numerals and names matched against an initial Contents list are supported. Recognized TXT headings and EPUB HTML headings use centered bold styling in horizontal layout. Detection filters common dates, measurements, list markers, and obvious prose references. Dense contents excerpts that lack body text and repeat later in the book are excluded; contents become available after the structural scan. Glyph display depends on the selected font's character coverage.
- Fonts: `.../fonts/*.ef`
- The font card lists EF files from `fonts` before TTF/OTF files from `fonts_ttf`, retaining enumeration order within each directory, with nine entries per page, swipe paging and a position scrollbar; only files directly in the font roots are listed. Opening the list locates the page containing the current font. The total page count appears after lightweight counting. TTF/OTF sizes range from 20–80px in 1px steps; EF uses its embedded size. Long-press to select and delete files on the current page. Restore defaults resets only the font. See [font scanning and application](docs/ap-file-transfer.md).
- The bookshelf search field matches filenames throughout books and its subfolders. It supports Chinese phrase candidates and English word completion, with typed letters shown directly in the field and a candidate bar that appears inside the keyboard only when needed. Install the SD dictionary described in [bookshelf search](docs/book-search.md). The bookshelf reads the current directory by page; wallpaper and font browsers list only files in their respective roots and load progress, covers and previews for visible entries with memory-bounded nearby-page prefetch. When SD becomes ready after startup, installed apps populate the existing home page without a second page-entry wipe. Startup does not scan the full library; recent reading and statistics retain their existing storage. Counting does not delay the first page, and tasks end on completion, navigation away or standby. Automatic reading-statistics snapshot reporting that requires a full library scan is disabled.
- Layout prefs in NVS; **no scroll** on list/body; VK / volume keys page
- Reading settings → Orientation: portrait, left landscape, right landscape, or auto; the selection is saved. Auto works in the reading page, reading settings, fonts, bookmarks, and contents. It uses the SC7A20H gravity readings and rotates after the detected orientation remains stable for 0.8 seconds. Ambiguous readings keep the current orientation; upside-down portrait is excluded from auto mode. While the new page layout is pending, a loading message replaces only the reading content, leaving menus, navigation, and standby available. The current page replaces the message when ready. Leaving the reader restores portrait.
- Reading settings → Page turn settings: slide or white wipe; the selection is saved. White wipe runs right to left for the next page and left to right for the previous page in either orientation. Required cleaning uses a full refresh.
- Reading settings → Page turn settings also offers Shake to turn (off by default). Rightward movement relative to the current screen orientation turns to the next page; leftward movement turns to the previous page. Each accepted gesture has a 0.6-second cooldown; vertical and out-of-plane movements are excluded. Sensitivity ranges from 1 to 5 (default 3), with higher levels requiring less movement. Both settings are saved. Shake detection pauses during menus, standby, touch input, and page updates.
- Reading progress syncs automatically after the first connection following startup. For manual sync, tap the icon at the top right of the shelf in Reading Theme (4.7-inch models only) or select **Sync progress** on the reading home page in other themes. See the [device guide](docs/device-guide.md#reading).
- PC conversion: `tools/ebook/README.md`

### 11.4 Wallpaper and standby

Open an image in Wallpaper, tap **Set as standby** or **Set as power-off**, then choose **Fullscreen wallpaper** or **Transparent wallpaper**. Fullscreen wallpaper replaces the screen; transparent wallpaper keeps the screen shown before standby or power-off, in any application. Reopen the selected image's display-mode dialog to switch modes or choose **Clear selection**. Tap outside or press Back to close the dialog without changing settings. Standby and power-off each save one image and its display mode. Both modes fit and center images within the full portrait panel while preserving aspect ratio, without enlarging small images. Wallpaper orientation stays portrait; transparent mode leaves the underlying screen in its original orientation. PNG retains its own transparency. JPEG, A2L8 and ordinary A2I1 images cover their rectangle, including white pixels; A2I1 palette alpha is used when present. Transparent pixels retain the current screen; partial alpha blends against it.

Failed thumbnails show **Decode failed (code)** in their cells. Preview, save, delete and selection failures use a top notification; a failed operation keeps the existing selection. Codes: 1 = damaged or incomplete data, 2 = unsupported format, encoding or dimensions, 3 = insufficient memory, 4 = file I/O failure, 5 = decoding cancelled, 6 = invalid arguments, 7 = other decoder failure. Cancellation caused by leaving the page does not show an error.

In reading settings, choose **Background → Custom** to open the Wallpaper app. Select **Set as reading background** in an image preview to save the choice; tap the selected button again to clear it. Exiting Wallpaper returns to the current book's reading settings. Leaving without selecting an image keeps the previous background. The same action is available when opening Wallpaper from Home. Reading backgrounds use a fixed full-page area: grids and dots are distributed across the UI page, while custom images are scaled down proportionally and centered within the full physical panel. Small images are not enlarged. Margins and footer visibility do not resize the background; the text viewport dimensions remain unchanged. Page turns reuse the decoded background without changing pagination. Unavailable images fall back to white. Full-page comics do not use reading backgrounds.

If a transparent wallpaper cannot be read, the current screen is retained. If the base-frame allocation fails, the fullscreen wallpaper path is used. Powering off from standby builds the shutdown image from the clean screen captured before standby, without stacking the standby image or loading notice. Wake restores the original application. Gallery previews use a white background. The existing rotate/mirror save operation writes A2L8 without transparency; select the original image when transparency is needed.

- Gallery: `/sdcard/metalio/e-ink/wallpaper`, paged 3x3 browsing / enable. Listing and batch deletion have no fixed item limit; capacity depends on SD storage and available memory. Thumbnails are cached for the current and adjacent pages only.
- Filenames: reading, wallpapers, reader fonts and transfers share a 246-byte UTF-8 limit, including the extension. Scanning and file operations use the same limit. Wallpaper Save As reserves space for its timestamp and extension without splitting UTF-8 characters.
- **Standby routing** (`standby_screen`):
  - Enabled standby wallpaper -> selected fullscreen or transparent mode
  - Else -> classic (date / lunar / weather / todos)
- Shutdown image: NVS wallpaper first, else built-in `bg_shutdown.a2i1`
- Startup first refreshes to white with a complete GC16 waveform, then reveals the home screen with a wipe. Refresh failures retain the recovery path.
- Entering or leaving standby and shutting down first perform a full GC16 refresh to white, then reveal the target frame with a wipe. These transitions take longer and produce a visible flash; ordinary page changes keep their existing refresh behavior. See the [display documentation](main/ui/README.md).

### 11.5 Transfer

- Transfer modes: APP push / AP transfer / Wi-Fi transfer / USB transfer. WIFI transfer stays within the Transfer screen and splits nearby networks into saved and unsaved lists, each sorted by signal strength. After connecting, devices on the same Wi-Fi can open the displayed local URL or scan its QR code to manage files. Leaving the page closes the service; use a trusted network without client isolation. APP push filters: All / Wallpaper / Books / Fonts; **Refresh** retrieves pending files.
- Save directories: BOOK->`books`, BADGE->`wallpaper`, FONT->`fonts`
- APP push uses the active Wi-Fi or 4G connection. AP and Wi-Fi transfer require Wi-Fi mode; in 4G mode, the page asks users to switch to Wi-Fi.

APP push, AP transfer and Wi-Fi transfer keep networking active and suspend automatic idle standby while their page is open. APP push applies the same policy when browsing, refreshing, previewing or downloading. Switching to USB transfer or leaving Transfer releases the page requirement and restores the system power policy.
- APP push supports replacing, skipping, or keeping both files when names conflict. The status bar displays the clock.

APP push writes books, fonts and wallpapers to SD in fixed-size chunks without an application-level file-size cap; available storage and filesystem limits still apply. Covers and previews share temporary SD files and decode at display size. Cache files are deleted after their last user releases them; the first cache creation removes files left by the previous run. The push list is parsed one item at a time without retaining the full response or JSON tree. Image format and decoding memory budgets still apply, and temporary previews require an available SD card.

### 11.6 Settings

| Tab | Content |
|:---|:---|
| **Wi-Fi** | Automatic discovery, saved and other networks, connection details and signal strength |
| **Bluetooth** | Audio modes, device information, sender devices and HID key tests |
| **Page turner** | Auto-connect, current device and device management |
| **Theme** | White background / Dotted gray / Black border / Slash grid / Pixel Vision / Reading Theme (4.7-inch models only) |
| **System font** | Opens at the current font; preview and apply TTF/OTF files from `fonts_ttf`. Uses built-in text while restoring the font after standby; a failed startup or standby restore shows a dialog with the default font in use |
| **Frontlight** | Frontlight mode and brightness |
| **Screen** | Refresh modes and VCOM calibration; black-depth options appear without valid calibration; the [VCOM factory tool](tools/vcom/README.md) supports programming, verified readback and cloud sync |
| **Haptic** | Haptic switch and feedback intensity |
| **Keys & gestures** | Gesture recognition switch, function help, short- and long-press assignments and restore defaults |
| **Conversation** | Current cloud service and speech playback switch |
| **Power** | CPU modes, network grace, standby auto-off, charging current and light-sleep information |
| **Language** | Simplified Chinese / English, applied immediately; refresh the file transfer web page to follow the device language |
| **Test** | Automatic, touch, battery, aging, display and UI adjustment; system actions provide power off and restart |
| **Log** | Log collection, local file count, last update, upload and clear |
| **About** | Device information and firmware update entry |

Settings → Screen provides Clear mode on the 3.97-inch model, and Clear, Balanced and Fast on the 4.7-inch model. Clear is the default; previously saved Ultra fast selections use Fast.

VCOM factory programming supports scanner input, persistent ble_chip storage and readback verification, with cloud sync handled by the HTML tool. Bluetooth module firmware **1.08 or later** is required; see the [VCOM factory guide](tools/vcom/README.md).

Swiping down in an area without an actual vertical scroll range opens the quick panel, including scroll-enabled containers whose content fits within the viewport. Lists with vertical overflow retain their own gestures, including at the top and bottom. The panel includes the top status bar. Swipe up outside the sliders, tap outside the panel, or press Back or Home to close it while keeping the current page. OTA upgrades and standby dismiss and block the panel. Opening and closing it requests a GC16 full refresh, which produces a visible flash.

In Wi-Fi mode, turning Wi-Fi off stops scanning, connections and wireless file transfer, and blocks automatic reconnection and standby restoration. Tap again to enable it. The switch state is saved across reboots without removing saved credentials. In 4G mode, the panel provides a 4G switch. Turning it off stops cellular networking and disables the radio while retaining the shared Bluetooth and amplifier power supply. Turning it on reconnects. The saved off state is honored after wake and reboot; Wi-Fi mode retains its separate saved switch state. Internet services over 4G do not depend on the saved Wi-Fi switch state, and missing weather data can also be fetched over 4G. Wi-Fi scans, connections and local transfers distinguish 4G mode and a disabled Wi-Fi switch from a driver initialization failure. When Wi-Fi is manually disabled, a toast also asks users to enable it before retrying.

### 11.7 SD layout

Product root: `/sdcard/metalio/e-ink/` (`sd_paths.h`)

| Path | Use |
|:---|:---|
| `.../books` | Book content, with optional category subdirectories; legacy sidecars remain supported |
| `.../wallpaper` | Wallpapers and shutdown art |
| `.../fonts`, `.../fonts_ttf` | Reader `.ef` fonts, extension `.fontpack` files and `.ttf` / `.otf` fonts |
| `.../fonts_ime/zh-CN` | Chinese input dictionary and licenses |
| `.../settings` | Wi-Fi configuration; `books/` stores reading positions, time and bookmarks; `sysmgmt/logs/` stores runtime logs and crash dumps |
| `.../temp/books` | `cache/` stores rebuildable covers, page counts and TXT indexes; `work/` stores pagination work files |
| `.../temp/bwchat` | `images/` stores chat images; `messages/` stores session JSON for the current boot, cleared on startup |
| `.../temp/wallpaper` | `work/` stores image processing and preview work files; `meta/` stores wallpaper names |
| `.../temp/transfer/work` | Download and preview work files owned by the transfer app |

See [SD storage and data management](docs/sd-storage.md) for recovery, sidecar compatibility and cleanup rules. Back up reading positions, bookmarks and other important data before clearing temporary files or organizing books and wallpaper on a computer.

Deleting books or wallpaper on the device also cleans their associated data. Direct deletion through a computer USB drive bypasses this cleanup. See [SD data management](docs/sd-storage.md) for the detailed effects.

---

## 12. Protocols

| Protocol | Use |
|:---|:---|
| **WebSocket** | Streaming voice (ASR/LLM/TTS) |
| **MQTT + UDP** | Alternate uplink |
| **MCP** | Expose device tools to LLMs |
| **HTTP** | Checklist, weather, push, library, TTS prefs, ASR |
| **BT AT** | External BT audio module |

### 12.1 Bluetooth audio three modes

See the [ble_chip Bluetooth audio protocol](docs/ble_chip-audio-protocol.md) for operating modes, control commands, responses and timing.

ESP32-S31 sends AT commands over **UART1** (115200, GPIO 39/38). Settings -> Bluetooth embeds `BluetoothScreen`. This is **not** the ESP Classic Bluetooth stack.

Bluetooth settings lists the Bluetooth name, firmware version, reset action, and current mode. The Bluetooth name is read-only; renaming is not exposed in the interface. Opening the page queries both name and firmware version. Tap to refresh queries `AT+GVER=1` from the firmware row; the row stays disabled until a valid version arrives or the five-second wait ends. Tap to reset Bluetooth chip runs directly from its row. Mode buttons are arranged in two columns and switch directly when tapped. A fixed-height area below shows only the selected mode description. The Bluetooth settings pane does not scroll. In Bluetooth transmit mode, Bluetooth device manager opens a full-screen view for scanning, connecting, and selecting music or call audio. The top status bar remains visible; there is no upper-left back button. Short or long Home returns to Bluetooth settings first.

| Mode | AT sequence (each ends with `\r\n`) | Meaning | How to enter |
|:---:|:---|:---|:---|
| **1** | `AT+RX=2` -> (~700 ms) -> `AT+MODE=1` | Local audio: built-in microphone and speaker (boot default) | Auto at boot; Settings |
| **2** | `AT+TX=1` -> -> `AT+MODE=2` | Bluetooth transmit: play audio through a Bluetooth speaker or headset | Settings -> Bluetooth -> mode 2 |
| **3** | `AT+RX=1` -> -> `AT+MODE=3` | Bluetooth receive: receive audio from phones or other devices | Settings |
| **5** | `AT+MODE=5` | Bluetooth keyboard & voice: send keystrokes and voice (requires module firmware support for mode 5) | Settings -> Bluetooth -> mode 5; pair on PC and select the Bluetooth microphone |

> Mode 2 conversation requires a headset **with mic**. Startup initializes the Bluetooth chip UART and confirms mode 1 in the background.

Mode 5 provides an HID shortcut test entry at the bottom of Bluetooth settings. It opens a full-screen page with a centered title and no upper-left back button; short or long Home returns to Bluetooth settings first, releasing held keys before leaving. The page provides character keys, Enter, Space, Tab, Esc, Backspace, Delete, arrow keys, Ctrl+A/C/V, Alt+Tab, Win+D, Hold Alt, and Release all. Pair and connect the module as an HID device on the PC, open a blank text field, then use Settings -> Bluetooth -> mode 5 -> HID shortcut test. Return brings you back to Bluetooth settings. Buttons send `AT+SHORTCUT=<key>\r`; each click includes key release. `OK` means the module accepted the request, not that the PC executed it. `DISCONNECTED` means HID is not enabled or no HID host is connected. Hold Alt sends `AT+SHORTCUT=ALT,DOWN\r` while pressed and `AT+SHORTCUT=ALT,UP\r` on release or touch cancellation. Leaving the page or switching modes also releases Alt. Release all sends `AT+SHORTCUT=RELEASE\r`. Custom key editing is not provided.

---

## 13. Development environment

### 13.1 Requirements

| Item | Requirement |
|:---|:---|
| **ESP-IDF** | **v6.1** (must match repo `sdkconfig` / S31 support) |
| **Target** | `esp32s31` (preconfigured; usually no `set-target`) |
| **Board** | Metalio E-Ink4-Plus (`main/boards/metalio-e-ink4-plus/`) |
| **OS** | Linux / macOS / Windows (WSL2 recommended) |
| **Python** | 3.8+ (IDF venv) |

### 13.2 Install ESP-IDF

> [ESP32-S31 Get Started - ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32s31/get-started/index.html)

```bash
# Prefer ESP-IDF Installation Manager (EIM), or:
git clone -b v6.1 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32s31
. ./export.sh
idf.py --version
```

### 13.3 Get the source

```bash
git clone <your-repo-url>
cd xingzhi-ai-470
```

> Repo ships a board-tuned `sdkconfig`; typically `idf.py build` is enough.

### 13.4 Key config summary

| Item | Value | Notes |
|:---|:---|:---|
| ESP-IDF | v6.1 | Must match |
| Target | esp32s31 | Preconfigured |
| Flash | 16MB | `partitions/16m.csv` |
| PSRAM | Octal 200 MHz | |

---

## 14. Build and flash

### 14.1 Build

```bash
. ~/esp/v6.1/export.sh   # adjust path

idf.py build
```

International variants use the `470-global`, `397-global` or `397-lite-global` build profile and share the corresponding hardware. They use Wi-Fi only and hide WorkBuddy on home. English is the default without a saved language preference; saved preferences take priority. Cloud AI still requires compatible service configuration and device binding; binding does not imply a purchased plan. See [multi-board configuration](docs/hardware-adaptation.md) and [International usage](docs/device-guide.md#international-variants).

### 14.2 About sdkconfig

The aging counter and pixel clock fonts use native lossless LVGL compression. The build also re-encodes Montserrat 14 with the same decoder. Keep `CONFIG_LV_USE_FONT_COMPRESSED=y` enabled. `tools/assets/compress_lvgl_font.py` re-encodes existing fmt_txt glyph data without changing pixels or metrics.

With CP936 selected, the build generates compact read-only mappings from the current SDK FatFS tables using `tools/firmware/generate_fatfs_cp936.py`. Unicode/OEM conversion uses these mappings; uppercase conversion remains in the SDK. Generation does not modify SDK files or filesystem data. These optimizations affect the application image only, with no changes to the partition layout, resource images or SD fonts.

**Do not edit `sdkconfig` casually.** It is tuned for e-paper, PSRAM, and partitions. Bad edits can break refresh, Wi-Fi, or SD mount.

### 14.3 Merge full firmware (release)

```bash
./tools/firmware/merge_firmware.sh
# or: IDF_PATH=~/esp/v6.1 ./tools/firmware/merge_firmware.sh
```

Builds and merges per `build/flash_args` (including `main/assets/fonts/font.fontpack` into `font_data`):

- `firmware/metalio-e-ink4-plus-{PROJECT_VER}.bin`
- Root `metalio-e-ink4-plus.bin`
- `daily-builds/...` (local archive)

### 14.4 Flash and monitor

```bash
# Change port for your machine
idf.py -p /dev/ttyACM0 flash monitor
```

On ESP32-S31, USB Serial/JTAG and HS MSC use separate PHYs; still eject the virtual disk safely before heavy flash if MSC is enabled.

### 14.5 SD card and virtual USB disk

1. Format FAT32 and insert.
2. Put assets under `metalio/e-ink/...` per 11.7 (do not nest an extra folder named `sdcard` on the PC).
3. Transfer -> USB transfer -> enable virtual USB disk; copy files; eject safely; then disable.

USB strings example: `Metalio` / `Metalio Ink SD` (TinyUSB). Enabling MSC drives **ANA_SW** (GPIO36) low.

SD unmount, USB ownership changes, and standby recovery block new accesses and wait for active operations, transactions, and file/directory handles to finish. A timeout cancels the change without forcing unmount; close files and retry. Remounting preserves standby access restrictions.

Disabling the virtual USB disk disconnects USB and waits for accepted reads and writes to finish before removing the USB driver and restoring the local SD mount. Clicking again during a transition updates the requested state, which is applied after the current operation finishes. This does not replace safely ejecting the disk on the PC.

### 14.6 E-book conversion (PC)

See `tools/ebook/README.md`. Copy outputs into SD `metalio/e-ink/books/` for the Reader app.

---

## 15. Debug and FAQ

### 15.1 Common log tags

| Tag | Module |
|:---|:---|
| MetalioEInk4Plus | Board init |
| epd_eink4p | EPDiy / TCA / TPS65185 |
| PowerPolicy / power_hw | Low power / shutdown |
| AssistantScreen | Baiwen AI |
| BookScreen | Reader |
| CloudScreen | Transfer |
| BluetoothScreen | BT AT |
| Frontlight | Cool/warm light |
| UsbVirtualDisk | MSC |

### 15.2 Factory test entry

Settings -> Test: factory / aging entry. End users can ignore.
The aging test holds the audio service until the test page is closed; boot cleanup and background idle transitions preserve the test audio state.

### 15.3 FAQ

**Q: ESP-IDF version mismatch**

Use **v6.1** with target **esp32s31**, then `export.sh`.

**Q: Display does not refresh / garbled**

1. Confirm `sdkconfig` and board panel params were not broken
2. Check TPS65185 power-up via TCA (VCOM / PWRUP / WAKEUP / PWR_GOOD)
3. Verify parallel bus pins in `config.h` (rev-dependent XSTL / MODE)

**Q: Touch dead**

Check FT6336 RST (TCA P1.2 high), INT (GPIO5), and shared I2C 0/1.

**Q: Wi-Fi provisioning**

Open Settings -> Network, scan for Wi-Fi networks, select a network, and enter its password.

**Q: SD mount failed**

FAT32; check SDMMC 4-bit pins (GPIO20-25). If card identification fails, initialization is retried once at 100 kHz; a filesystem mount failure is not retried. On S31, ensure the CNNT SDIO pad mux is released to GPIO if needed.

**Q: Virtual USB disk**

Enable under Transfer -> USB transfer; **ANA_SW** goes low. Eject safely before disabling.

**Q: Device enters standby or powers off after idle**

Expected -- see 2.5. Adjust in Settings -> Power.

**Q: Battery % jumps / charge icon odd**

See `docs/battery-soc-and-charge.md`. UI SOC is voltage-estimated; default ICHG is 1000 mA.

**Q: Push / library API fails**

Confirm network; fill `cloudzao_endpoints.c` if using a private backend; use Transfer **Refresh**.

**Q: Confusing this board with Metalio E-Ink 4**

Plus is **S31 + parallel 4.7" + FT6336 + frontlight**. The 397 board is **S3 + SPI 3.97" + CST816S**. Pin maps are not interchangeable.

---

### WorkBuddy

The default theme shows up to six apps per page. The bottom dots indicate the current page. The page keys wrap around. Hold a key to keep turning pages. Page changes wipe the screen to white before drawing the next page. Leaving an app returns to its page. Press Home to return to the first page. Pixel Vision labels WorkBuddy as buddy.

On 4.7-inch models, select **Settings → Theme → Reading Theme** to apply the layout immediately. Home shows the current book, reading time and other recent books. The bottom bar appears on Home, the shelf, the app grid and Settings. It hides while a device test is running. See the [device guide](docs/device-guide.md#reading-theme).

Pixel Vision loads the latest book's saved progress asynchronously on demand, without scanning or warming the library. Recent-reading filenames stay on one line, with middle ellipsis for long names and the extension retained. Today counts tasks scheduled for the current date; Done and Pending count all cached tasks, including undated tasks, matching the task app. Without cached data, counts show `--`. Before the device clock is set, only Today shows `--`.

WorkBuddy supports QR binding to the desktop local assistant, rebinding, hold-to-talk commands, automatic reply polling and message synchronization. User and assistant messages use separate plain-text bubbles, with screen pagination and ten-page repeats when a page key is held. History evicts older messages according to actual PSRAM allocation. Standby stops recording and polling; wake restores the connection without resending accepted commands.

The service requires WorkBuddy local-assistant mode, realtime ASR and WebSocket forwarding. The desktop assistant must remain online under the authorized account. Configure the dedicated service in `main/infra/network/endpoints/cloudzao_endpoints.c`. See the [WorkBuddy module guide](main/business/workbuddy/README.en.md) for operation, interfaces, history scope and memory budgets.
