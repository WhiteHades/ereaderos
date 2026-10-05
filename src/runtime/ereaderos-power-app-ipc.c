/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-power-app-ipc.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stddef.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "PW4 app power protocol requires little endian"
#endif
static_assert(sizeof(struct ereaderos_app_power_request) == 16);
static_assert(offsetof(struct ereaderos_app_power_request, type) == 8);
static_assert(offsetof(struct ereaderos_app_power_request, id) == 12);
static_assert(sizeof(struct ereaderos_app_power_reply) == 16);
static const uint16_t event_type = 32766;
static const uint32_t reply_magic = 0x31504145; /* EAP1 */

static bool operation_valid(uint16_t op)
{
    return op >= EREAD_APP_SAVE && op <= EREAD_APP_RESTORE;
}

static bool request_valid(const struct ereaderos_app_power_request *r)
{
    return r && r->seconds == 0 && r->microseconds == 0 &&
        r->type == event_type && operation_valid(r->operation) && r->id > 0;
}

static enum ereaderos_app_power_error fd_valid(int fd)
{
    if (fd < 3 || fd >= 1024) return EREAD_APP_ARGUMENT;
    int type = 0;
    socklen_t size = sizeof(type);
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &size) != 0 ||
        size != sizeof(type) || type != SOCK_SEQPACKET) return EREAD_APP_ARGUMENT;
    struct sockaddr_storage address = {0};
    size = sizeof(address);
    if (getpeername(fd, (struct sockaddr *)&address, &size) != 0 ||
        address.ss_family != AF_UNIX) return EREAD_APP_ARGUMENT;
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0) return EREAD_APP_IO;
    return (flags & O_NONBLOCK) ? EREAD_APP_OK : EREAD_APP_ARGUMENT;
}

enum ereaderos_app_power_error ereaderos_app_power_configure(int fd)
{
    enum ereaderos_app_power_error err = fd_valid(fd);
    if (err != EREAD_APP_OK) return err;
    int flags = fcntl(fd, F_GETFD);
    if (flags < 0 || fcntl(fd, F_SETFD, flags | FD_CLOEXEC) != 0) return EREAD_APP_IO;
    return EREAD_APP_OK;
}

static enum ereaderos_app_power_error send_packet(int fd, const void *p, size_t n)
{
    enum ereaderos_app_power_error err = fd_valid(fd);
    if (err != EREAD_APP_OK) return err;
    return send(fd, p, n, MSG_DONTWAIT | MSG_NOSIGNAL) == (ssize_t)n ?
        EREAD_APP_OK : EREAD_APP_IO;
}

static bool monotonic_ms(int64_t *out)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return false;
    const int64_t seconds = (int64_t)now.tv_sec;
    if (seconds < 0 || seconds > (INT64_MAX - 30001) / 1000 ||
        now.tv_nsec < 0 || now.tv_nsec >= 1000000000) return false;
    *out = seconds * 1000 + now.tv_nsec / 1000000;
    return true;
}

static enum ereaderos_app_power_error receive_packet(int fd, void *p, size_t n,
    unsigned timeout_ms)
{
    if (timeout_ms > 30000) return EREAD_APP_ARGUMENT;
    enum ereaderos_app_power_error err = fd_valid(fd);
    if (err != EREAD_APP_OK) return err;
    int64_t now;
    if (!monotonic_ms(&now)) return EREAD_APP_IO;
    const int64_t deadline = now + timeout_ms;
    bool first = true;
    for (;;) {
        if (!monotonic_ms(&now)) return EREAD_APP_IO;
        if (!first && now >= deadline) return EREAD_APP_TIMEOUT;
        first = false;
        int remaining = now < deadline ? (int)(deadline - now) : 0;
        struct pollfd watched = {.fd = fd, .events = POLLIN};
        int ready = poll(&watched, 1, remaining);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0 || (watched.revents & POLLNVAL)) return EREAD_APP_IO;
        if (ready == 0) return EREAD_APP_TIMEOUT;
        if (!(watched.revents & (POLLIN | POLLHUP))) return EREAD_APP_IO;
        ssize_t count = recv(fd, p, n, MSG_DONTWAIT | MSG_TRUNC);
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (count < 0) return EREAD_APP_IO;
        if (count == 0) return EREAD_APP_EOF;
        return count == (ssize_t)n ? EREAD_APP_OK : EREAD_APP_PROTOCOL;
    }
}

enum ereaderos_app_power_error ereaderos_app_power_send_request(
    int fd, uint16_t operation, uint32_t id)
{
    if (!operation_valid(operation) || id == 0 || id > INT32_MAX) return EREAD_APP_ARGUMENT;
    const struct ereaderos_app_power_request r = {
        .type = event_type, .operation = operation, .id = (int32_t)id
    };
    return send_packet(fd, &r, sizeof(r));
}

enum ereaderos_app_power_error ereaderos_app_power_receive_request(
    int fd, struct ereaderos_app_power_request *out, unsigned timeout_ms)
{
    if (!out) return EREAD_APP_ARGUMENT;
    struct ereaderos_app_power_request r;
    enum ereaderos_app_power_error err = receive_packet(fd, &r, sizeof(r), timeout_ms);
    if (err != EREAD_APP_OK) return err;
    if (!request_valid(&r)) return EREAD_APP_PROTOCOL;
    *out = r;
    return EREAD_APP_OK;
}

enum ereaderos_app_power_error ereaderos_app_power_send_reply(
    int fd, const struct ereaderos_app_power_request *request, uint16_t status)
{
    if (!request_valid(request) || status > EREAD_APP_FAILED) return EREAD_APP_ARGUMENT;
    const struct ereaderos_app_power_reply r = {
        .magic = reply_magic, .id = (uint32_t)request->id,
        .operation = request->operation, .status = status
    };
    return send_packet(fd, &r, sizeof(r));
}

enum ereaderos_app_power_error ereaderos_app_power_receive_reply(
    int fd, uint16_t operation, uint32_t id, uint16_t *status, unsigned timeout_ms)
{
    if (!status || !operation_valid(operation) || id == 0 || id > INT32_MAX)
        return EREAD_APP_ARGUMENT;
    struct ereaderos_app_power_reply r;
    enum ereaderos_app_power_error err = receive_packet(fd, &r, sizeof(r), timeout_ms);
    if (err != EREAD_APP_OK) return err;
    if (r.magic != reply_magic || r.id != id || r.operation != operation ||
        r.status > EREAD_APP_FAILED || r.reserved != 0) return EREAD_APP_PROTOCOL;
    *status = r.status;
    return EREAD_APP_OK;
}
