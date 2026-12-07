# minimp3

Upstream: https://github.com/lieff/minimp3

Revision: `48e3a085f0e1a99446b34614e1e7f17f09dc2e82`.

`minimp3.h`, `minimp3_ex.h` and `LICENSE` are unmodified upstream files under CC0-1.0. `minimp3.c` builds the Layer III decoder and callback reader without SIMD or stdio. On ESP targets its dynamic buffers use PSRAM; initial frame discovery is limited to 256 KiB. Playback opens without a whole-file duration scan or seek index.
