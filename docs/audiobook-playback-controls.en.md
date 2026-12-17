# Audiobook playback

[中文](audiobook-playback-controls.md) | **English**

## Usage and configuration

Open Listen in the reading card to enable narration, adjust speed, choose a voice and set a stop time. Presets are Off, 30 min and 1 hour. Custom accepts 1 minute through 23 hours 59 minutes.

Narration requires network access and a compatible synthesis service. Book text is sent to that service. Service configuration is centralized in `main/infra/network/endpoints/cloudzao_endpoints.c`; business code uses `api_endpoints.h`, and HTTP requests reuse common headers.

The switch, speed, voice and timer options use the shared `Settings` interface and are registered in `user_config.cc` for SD mirroring. Without a card, settings remain in NVS. See [SD configuration management](sd-storage.md#system-settings-and-reading-summaries) for synchronization, recovery and storage failures.

## Playback and changes

- Synthesis reads the current page sentence by sentence. After playback finishes, navigation advances to the next page. Blank pages are skipped. Images have no text recognition or narration.
- Narration and interval page turning share the existing reader polling loop, with no separate timer. Narration pauses interval page turning; disabling narration restarts its interval. Narration advances according to completed audio output.
- Speed changes coalesce for 400 ms, cancel the old session and restart the current sentence after resources are released.
- Opening the voice list pauses narration. Selecting a voice saves it; Preview downloads and plays an example. Preview changes coalesce for 300 ms and use one background task and the existing MP3 decoder.
- Leaving the voice list resumes narration only if it was running before entry. Manual navigation restarts narration on the new page. Disabling narration, standby and departure cancel playback. Entering the reader again follows the saved switch.
- The stop deadline starts when narration is enabled and continues during previews and settings changes. Expiry disables narration. Timer options persist; remaining time and sentence position do not.

## Implementation and limits

Business logic lives in `main/business/audiobook/`; reader control lives in `main/ui/apps/book/settings/book_audiobook_ctrl.cc`. The UI publishes a page-text snapshot and submits navigation. Background work performs synthesis and audio processing without accessing LVGL objects or the reader session.

Playback reuses the audio service, resource manager and MP3 decoder. Cancellation propagates from Opus packets to PCM and discards late results. I2S writes bounded chunks and retries the unwritten portion after a short write, stopping on cancellation or sustained lack of progress. Page completion follows output packet counts and includes a DMA tail allowance.

Synthesis buffering and preview responses have size limits. Connection, send and synthesis waits have timeouts; an in-progress network operation must still return or time out. Startup and switching latency are not fixed. Resuming repeats the current sentence without word-level alignment. Each sentence is synthesized separately; service usage follows server records.

Logs retain operations, states, error categories and necessary counts, without book text, full addresses, device identifiers, request bodies or response bodies.
