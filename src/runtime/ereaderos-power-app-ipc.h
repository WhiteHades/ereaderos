/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_POWER_APP_IPC_H
#define EREADEROS_POWER_APP_IPC_H
#include "ereaderos-c23.h"
#include <stdint.h>

enum ereaderos_app_power_operation {
    EREAD_APP_SAVE = 1, EREAD_APP_DRAIN = 2, EREAD_APP_RESTORE = 3
};
enum ereaderos_app_power_status {
    EREAD_APP_ACK = 0, EREAD_APP_FAILED = 1
};
enum ereaderos_app_power_error {
    EREAD_APP_OK, EREAD_APP_ARGUMENT, EREAD_APP_IO,
    EREAD_APP_EOF, EREAD_APP_TIMEOUT, EREAD_APP_PROTOCOL
};
/* Version one is the PW4 little-endian, 32-bit Linux input_event ABI.
 * Replies travel in the opposite direction and never reach Input's decoder.
 * IDs are positive signed-32-bit values, strictly increasing per descriptor.
 * Exhaustion requires a new app channel; never wrap or reuse an ID.
 */
struct ereaderos_app_power_request {
    int32_t seconds, microseconds;
    uint16_t type, operation;
    int32_t id;
};
struct ereaderos_app_power_reply {
    uint32_t magic, id;
    uint16_t operation, status;
    uint32_t reserved;
};

/* Borrow an exclusively owned local connected SOCK_SEQPACKET descriptor.
 * No allocation or retained descriptor. Reject stdio, FD_SETSIZE overflow,
 * other socket families/types and blocking mode. configure adds CLOEXEC;
 * the launcher clears it only across the one intended app exec. Input takes
 * app-end ownership after fdopen; the app unregisters it before teardown.
 */
[[nodiscard]] enum ereaderos_app_power_error ereaderos_app_power_configure(int fd);
[[nodiscard]] enum ereaderos_app_power_error ereaderos_app_power_send_request(
    int fd, uint16_t operation, uint32_t id);
[[nodiscard]] enum ereaderos_app_power_error ereaderos_app_power_receive_request(
    int fd, struct ereaderos_app_power_request *out, unsigned timeout_ms);
[[nodiscard]] enum ereaderos_app_power_error ereaderos_app_power_send_reply(
    int fd, const struct ereaderos_app_power_request *request, uint16_t status);
[[nodiscard]] enum ereaderos_app_power_error ereaderos_app_power_receive_reply(
    int fd, uint16_t operation, uint32_t id, uint16_t *status, unsigned timeout_ms);
/* Calls do not close the borrowed descriptor. Failed receives leave outputs
 * unchanged. Sends are one atomic message with MSG_NOSIGNAL and no retries.
 * Waits use one absolute monotonic deadline, including EINTR/EAGAIN retries;
 * timeout zero checks readiness once. Maximum timeout is 30 seconds.
 * A stale, malformed or truncated message fails the transaction. The owner
 * cancels/restores hardware before retiring a failed channel. ACK means only
 * the app's checked operation finished; it does not prove hardware sleep.
 */
#endif
