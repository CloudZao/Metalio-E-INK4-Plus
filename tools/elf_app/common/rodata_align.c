/* ESP32-S3 ELF loader rounds .text up to 4 bytes. Keep .rodata outside that padding. */
__attribute__((section(".rodata"), aligned(4), used, externally_visible, visibility("default")))
const unsigned xz_rodata_align = 0;
