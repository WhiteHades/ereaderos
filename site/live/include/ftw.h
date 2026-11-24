/* nftw as glibc has it, over the page's disk: live.c. */
#pragma once
#include <sys/stat.h>
struct FTW { int base, level; };
enum { FTW_F, FTW_D, FTW_DP = 6, FTW_PHYS = 1, FTW_DEPTH = 8, FTW_ACTIONRETVAL = 16, FTW_CONTINUE = 0, FTW_STOP = 1, FTW_SKIP_SUBTREE = 2 };
int nftw(const char *path, int (*visit)(const char *, const struct stat *, int, struct FTW *), int fds, int flags);
