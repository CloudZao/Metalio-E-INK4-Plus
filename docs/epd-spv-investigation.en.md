# SPV timing diagnostics

[中文](epd-spv-investigation.md)

## Scope

SPV diagnostics separate panel scanning, pixel preparation and scheduling delays. A target cadence is not a measured refresh rate; optical behavior and hardware timing require separate checks.

LCD feeders follow the demo's dynamic row claiming. On an 8-bit bus, claiming scan row index 63 signals startup without waiting for that row to finish rendering. Short frames trigger on their last row; blank scan rows outside the crop also count toward the threshold. Each line queue defaults to 32 slots, with 31 usable; each 470 LCD bounce buffer holds 8 rows. For a 1216-pixel-wide panel, queue data buffers total 19 KiB and the two bounce buffers total 4.75 KiB, excluding overhead. Both scanning and feeders must finish before the next phase is prepared, preventing premature overwrite of dynamic row ownership. Underflow behavior under concurrent load requires device validation.

## Observation

- Refresh entry and waveform selection are in [epd_refresh.cc](../main/ui/common/drawing/adapter/epdiy/epd_refresh.cc); LCD scanning and feeders are in [render_lcd.c](../main/boards/common/display/epdiy/output_lcd/render_lcd.c).
- Distinguish ordinary difference, complete waveforms, black/white reveal and gray reveal. Do not directly compare different modes or phase counts.
- Separate scanning from wakeup, feeder completion, LUT preparation, reset, prefill, startup locking and cadence waits. Per-row samples, summed dual-core work and wall-clock duration are different measurements.
- Hold image, entry point, profile, orientation, temperature, CPU frequency and workload constant. Separate startup from steady operation.
- Measure XCL, CKV, XLE and SPV together and compare data windows, gate timing and tail clocks against the matching panel specification.

## Power readiness

The 470 power-up path is in [epd_board_adapter.c](../main/boards/common/display/epdiy/panel/epd_board_adapter.c). After asserting TPS65185 WAKEUP, it waits according to `EPD_TPS_WAKEUP_DELAY_US` in the board [config.h](../main/boards/metalio-e-ink4-plus/config.h) before accessing I²C. The existing rail order and inter-rail delays remain in effect. PWR_GOOD determines readiness with a 200ms deadline; read failures or timeouts enter the existing complete power-cycle retry path. The power-status register is still checked before enabling panel output.

This path does not switch off the panel logic supply, change the driving waveform or shorten the OE protection interval during power-down. Measure power-up, driving and power-down separately. Consecutive refreshes may encounter an unfinished discharge sequence, so their power-up latency must be distinguished from wakeup after sufficient sleep time.

## Concurrency and timeouts

On S31, difference interlacing processes aligned input in 32-bit batches and uses the scalar path for unaligned input and row tails, preserving pixel order and dirty flags. Ordinary DU refreshes reuse the worker's mode decision when its change analysis has not been followed by a physical refresh. Intermediate animation refreshes advance the baseline and still require a new analysis.

Queue waits use elapsed time rather than polling counts. Both buffer-acquisition paths share timeout handling, starting only when the queue is full. On error or cancellation, stop scanning and wait for feeder acknowledgements before reusing live queues, LUTs or other resources.

The current phase and gate clock stop if consecutive EOF callbacks report the same descriptor, the EOF service gap reaches two bounce periods, or a refill takes at least one bounce period. A detected EOF mismatch prevents further refills based on callback count. The scan is marked failed even if all software rows have been submitted, allowing the existing clear and full-refresh path to rebuild the physical image baseline. This protection does not remove the interrupt delay source or guarantee that recovery succeeds under the same load.

Publish both feeder notifications within a short local scheduler-suspension interval, with interrupts enabled and no scan wait inside it. This does not guarantee elimination of all cross-core wake delays.

Overlapping preparation with scanning requires explicit storage and ownership for LUTs, queues and counters. Do not overwrite active data, change established waveform phase counts or treat longer timeouts as a performance improvement.

## Limits

On ESP32-S31, periodic PHY PLL tracking enters a long critical section on core 0 and blocks DMA interrupts on that core. LCD and DMA interrupts are allocated together on core 1, preserving radio tracking and the existing scan completion flow. I²C transaction startup also configures bus timing inside a critical section. Its startup and timing functions are placed in IRAM on S31 to reduce instruction-fetch delays while interrupts are disabled. Other critical sections, cross-core lock contention and cache/Flash coordination can still affect feeding; core allocation does not replace full concurrency validation.

Software equivalence and timing measurements do not replace optical, power or long-term concurrency validation.
