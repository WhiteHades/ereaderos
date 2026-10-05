/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_SESSION_H
#define EREADEROS_SESSION_H
#include "ereaderos-c23.h"

/* Private manager protocol. Confirmation covers process-tree teardown, not
 * persistent hardware state. A consumer requires this byte followed by EOF
 * after reaping its manager before attempting fresh device acquisition. */
#define EREADEROS_CLEANUP_OPTION "--cleanup-fd"
#define EREADEROS_CLEANUP_FILE_OPTION "--cleanup-file"
#define EREADEROS_POWER_OPTION "--power-fd"
#define EREADEROS_CONTROL_OPTION "--control-socket"
#define EREADEROS_STOP_OPTION "--stop-socket"
#define EREADEROS_CONTROL_STOP 'T'
#define EREADEROS_CLEANUP_CONFIRMED 'C'

/* Optional exclusive app-side power endpoint, after cleanup/control options
 * and before --. It must be a connected nonblocking local SOCK_SEQPACKET
 * descriptor 3..1023. The manager validates and marks it CLOEXEC, then only
 * the final app child receives EREADEROS_POWER_FD and inherits the endpoint
 * across exec. The manager closes its copy immediately after fork. The
 * controller owns the peer and must mark that peer CLOEXEC before launch.
 * The app bridge restores CLOEXEC before spawning a terminal PTY child.
 * Without this option the final app's stale channel environment is cleared.
 * Channel EOF is not process-tree cleanup confirmation. */

/* Shell callers may request an exclusively created 0600 regular file in a
 * fresh private directory outside the app's chroot. Validate exactly one C
 * only after waiting for this manager. Never reuse a persisted confirmation
 * to authorize another session or a rollback after restart. */

/* Optional private datagram endpoint for shell cancellation without PID
 * signalling. Its immediate parent must be a nonsymlink directory owned by
 * the caller with mode 0700. Caller also owns the trusted ancestor chain and
 * outside-chroot boundary. Paths are retained, never reused or unlinked.
 * Stop-client success means queued only; cleanup still requires waiting for
 * this manager and validating its independent confirmation. */

#endif
