#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
// Reader returns one byte, -1 for end of document or -2 on failure.
typedef int (*reader_t)(void *);
typedef bool (*writer_t)(const void *,size_t);
bool raster_init(void);
bool raster_print(reader_t read_byte,void *input,writer_t write_bytes,int copies,int *pages);
