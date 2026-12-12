/* iOS has no Linux sync_file fences: stub for Mesa virgl. */
#pragma once
#include <unistd.h>
static inline int sync_wait(int fd, int timeout) { (void)fd; (void)timeout; return 0; }
static inline int sync_merge(const char *n, int a, int b) { (void)n; (void)a; (void)b; return -1; }
static inline int sync_accumulate(const char *n, int *a, int b) { (void)n; (void)a; (void)b; return 0; }
