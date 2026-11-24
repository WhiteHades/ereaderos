#pragma once
struct statvfs { unsigned long f_bsize, f_frsize; unsigned long long f_blocks, f_bfree, f_bavail; };
static inline int statvfs(const char *path, struct statvfs *s) { (void)path; *s = (struct statvfs){ 4096, 4096, 1586000, 1510000, 1510000 }; return 0; }
