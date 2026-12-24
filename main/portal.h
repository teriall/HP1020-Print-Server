#pragma once
#include <stdatomic.h>
enum { OFFLINE, INIT, UPLOAD, READY, BUSY, FAULT, STALLED };
extern atomic_int printer;
void start_wifi(void);
