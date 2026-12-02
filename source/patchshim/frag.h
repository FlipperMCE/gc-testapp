/* Shim for Swiss's base/frag.h */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef void (*frag_callback)(void *buffer, uint32_t length);

bool do_read_write_async(void *buffer, uint32_t length, uint32_t offset, uint64_t sector, bool write,
                         frag_callback callback);
void reset_device(void);
