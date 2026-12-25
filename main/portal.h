#pragma once
#include <stdatomic.h>
enum { OFFLINE, INIT, UPLOAD, READY, BUSY, FAULT, STALLED };
extern atomic_int printer;
void start_wifi(void);
extern char hostname[32];
extern atomic_bool cancelled;
bool printer_command(const char *cmd);
void audit_event(int code);
