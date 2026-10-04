/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_SESSION_H
#define EREADEROS_SESSION_H

/* Private manager protocol. Confirmation covers process-tree teardown, not
 * persistent hardware state. A consumer requires this byte followed by EOF
 * after reaping its manager before attempting fresh device acquisition. */
#define EREADEROS_CLEANUP_OPTION "--cleanup-fd"
#define EREADEROS_CLEANUP_CONFIRMED 'C'

#endif
