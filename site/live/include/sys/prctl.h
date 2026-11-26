/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The page's Kindle starts no processes: a parent's death has no child to end. */
#pragma once
#define PR_SET_PDEATHSIG 1
static inline int prctl(int option, ...) { (void)option; return 0; }
