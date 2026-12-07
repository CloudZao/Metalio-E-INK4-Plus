#include <stdlib.h>
#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#define MINIMP3_MALLOC(size) heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define MINIMP3_REALLOC(ptr, size) heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define MINIMP3_FREE(ptr) heap_caps_free(ptr)
#endif
#define MINIMP3_SCAN_LIMIT (256 * 1024)
#define MINIMP3_IMPLEMENTATION
#include "minimp3_ex.h"
