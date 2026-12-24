#pragma once
#include <stdbool.h>
#include <stddef.h>
void ipp_start(void);
bool usb_begin(void);
bool usb_write_job(const void *p,size_t n);
void usb_finish(void);
