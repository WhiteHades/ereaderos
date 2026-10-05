/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "ereaderos-wifi.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define WIFI_REPLY_MAX 4096
#define WIFI_TIMEOUT_MAX_MS 5000U

static int fail(struct ereaderos_wifi_status *out, int code, int error)
{
    out->code = code;
    out->system_errno = error;
    errno = error;
    return -1;
}

static bool path_components_safe(const char *path, bool final_socket)
{
    char copy[sizeof(((struct sockaddr_un *)0)->sun_path)];
    struct stat st;
    size_t length;
    char *p;

    if (path == NULL || path[0] != '/') return false;
    length = strlen(path);
    if (length == 0 || length >= sizeof(copy)) return false;
    memcpy(copy, path, length + 1);
    for (p = copy + 1; ; p++) {
        if (*p != '/' && *p != '\0') continue;
        char saved = *p;
        *p = '\0';
        char *component = strrchr(copy, '/');
        component = component == NULL ? copy : component + 1;
        if (component[0] == '\0' || strcmp(component, ".") == 0 ||
            strcmp(component, "..") == 0 ||
            lstat(copy, &st) < 0 || S_ISLNK(st.st_mode)) return false;
        if (saved == '\0') {
            if (final_socket) {
                if (!S_ISSOCK(st.st_mode)) return false;
            } else if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
                       (st.st_mode & 0777) != 0700) {
                return false;
            }
        } else if (!S_ISDIR(st.st_mode)) {
            return false;
        }
        *p = saved;
        if (saved == '\0') break;
    }
    return true;
}

static int monotonic_ms(int64_t *value)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return -1;
    *value = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    return 0;
}

static bool state_parse(const char *text, enum ereaderos_wifi_state *state)
{
    static const struct { const char *name; enum ereaderos_wifi_state value; } states[] = {
        {"UNINITIALIZED", EREAD_WIFI_UNINITIALIZED},
        {"INTERFACE_DISABLED", EREAD_WIFI_DISABLED},
        {"DISCONNECTED", EREAD_WIFI_DISCONNECTED},
        {"INACTIVE", EREAD_WIFI_INACTIVE},
        {"SCANNING", EREAD_WIFI_SCANNING},
        {"AUTHENTICATING", EREAD_WIFI_AUTHENTICATING},
        {"ASSOCIATING", EREAD_WIFI_ASSOCIATING},
        {"ASSOCIATED", EREAD_WIFI_ASSOCIATED},
        {"4WAY_HANDSHAKE", EREAD_WIFI_FOUR_WAY_HANDSHAKE},
        {"GROUP_HANDSHAKE", EREAD_WIFI_GROUP_HANDSHAKE},
        {"COMPLETED", EREAD_WIFI_COMPLETED},
        {"COUNTRY_UPDATE", EREAD_WIFI_COUNTRY_UPDATE}
    };
    for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); i++) {
        if (strcmp(text, states[i].name) == 0) {
            *state = states[i].value;
            return true;
        }
    }
    return false;
}

static bool copy_value(char *dst, size_t capacity, const char *value)
{
    size_t n = strlen(value);
    if (n == 0 || n >= capacity) return false;
    memcpy(dst, value, n + 1);
    return true;
}

static bool ipv4_valid(const char *s)
{
    unsigned part = 0, digits = 0, parts = 0;
    for (const char *p = s; ; p++) {
        if (*p >= '0' && *p <= '9') {
            part = part * 10U + (unsigned)(*p - '0');
            digits++;
            if (part > 255 || digits > 3) return false;
        } else if (*p == '.' || *p == '\0') {
            if (digits == 0 || ++parts > 4) return false;
            if (*p == '\0') return parts == 4;
            part = 0;
            digits = 0;
        } else return false;
    }
}

static bool bssid_valid(const char *s)
{
    if (strlen(s) != 17) return false;
    for (size_t i = 0; i < 17; i++) {
        if (i % 3 == 2) {
            if (s[i] != ':') return false;
        } else if (!((s[i] >= '0' && s[i] <= '9') ||
                     (s[i] >= 'a' && s[i] <= 'f') ||
                     (s[i] >= 'A' && s[i] <= 'F'))) return false;
    }
    return true;
}

static bool parse_status(char *text, struct ereaderos_wifi_status *out)
{
    bool have_state = false, have_ssid = false, have_bssid = false, have_ip = false;
    char seen_keys[64][64];
    size_t key_count = 0;
    char *cursor = text;
    while (*cursor != '\0') {
        char *newline = strchr(cursor, '\n');
        char *next = newline == NULL ? NULL : newline + 1;
        char *end = newline == NULL ? cursor + strlen(cursor) : newline;
        if (end > cursor && end[-1] == '\r') end--;
        if (end == cursor) return false;
        char *equals = memchr(cursor, '=', (size_t)(end - cursor));
        if (equals == NULL || equals == cursor || equals + 1 == end) return false;
        size_t key_length = (size_t)(equals - cursor);
        if (key_length >= sizeof(seen_keys[0]) ||
            key_count >= sizeof(seen_keys) / sizeof(seen_keys[0])) return false;
        for (size_t i = 0; i < key_count; i++) {
            if (strlen(seen_keys[i]) == key_length &&
                memcmp(seen_keys[i], cursor, key_length) == 0) return false;
        }
        memcpy(seen_keys[key_count], cursor, key_length);
        seen_keys[key_count][key_length] = '\0';
        key_count++;
        *equals = '\0';
        *end = '\0';
        const char *value = equals + 1;
        if (strcmp(cursor, "wpa_state") == 0) {
            if (have_state || !state_parse(value, &out->state) ||
                !copy_value(out->state_text, sizeof(out->state_text), value)) return false;
            have_state = true;
        } else if (strcmp(cursor, "ssid") == 0) {
            if (have_ssid || !copy_value(out->ssid, sizeof(out->ssid), value)) return false;
            have_ssid = true;
        } else if (strcmp(cursor, "bssid") == 0) {
            if (have_bssid || !bssid_valid(value) ||
                !copy_value(out->bssid, sizeof(out->bssid), value)) return false;
            have_bssid = true;
        } else if (strcmp(cursor, "ip_address") == 0) {
            if (have_ip || !ipv4_valid(value) ||
                !copy_value(out->ip_address, sizeof(out->ip_address), value)) return false;
            have_ip = true;
        }
        if (next == NULL) break;
        cursor = next;
    }
    out->has_ssid = have_ssid;
    out->has_bssid = have_bssid;
    out->has_ip_address = have_ip;
    return have_state;
}

static bool source_matches(const struct sockaddr_un *source, socklen_t length,
                           const char *client_path)
{
    size_t expected = strlen(client_path);
    size_t base = offsetof(struct sockaddr_un, sun_path);
    if (length < base + expected + 1 || source->sun_family != AF_UNIX ||
        source->sun_path[0] == '\0') return false;
    return strnlen(source->sun_path, sizeof(source->sun_path)) == expected &&
           memcmp(source->sun_path, client_path, expected) == 0;
}

int ereaderos_wifi_status_query(const char *control_socket_path,
    const char *runtime_parent, uid_t expected_peer_uid, unsigned timeout_ms,
    struct ereaderos_wifi_status *out)
{
    char directory[sizeof(((struct sockaddr_un *)0)->sun_path)] = {0};
    char client_path[sizeof(((struct sockaddr_un *)0)->sun_path)] = {0};
    struct stat parent_st, dir_st, sock_st, now_st;
    struct sockaddr_un control = {0}, local = {0}, source = {0};
    struct ereaderos_wifi_status result = {0};
    int fd = -1, saved = 0, cleanup_error = 0;
    bool made_dir = false, have_dir_identity = false;
    bool made_socket = false, have_socket_identity = false;
    int64_t deadline;
    int ret = -1;

    if (out == NULL) return -1;
    memset(out, 0, sizeof(*out));
    if (control_socket_path == NULL || runtime_parent == NULL || timeout_ms == 0 ||
        timeout_ms > WIFI_TIMEOUT_MAX_MS)
        return fail(out, EREAD_WIFI_ARGUMENT, EINVAL);
    if (!path_components_safe(control_socket_path, true) ||
        !path_components_safe(runtime_parent, false))
        return fail(out, EREAD_WIFI_PATH, EINVAL);
    size_t parent_length = strlen(runtime_parent);
    size_t separator_length = runtime_parent[parent_length - 1] == '/' ? 0U : 1U;
    size_t directory_length = parent_length + separator_length + strlen("wifi-status-XXXXXX");
    size_t client_length = directory_length + strlen("/client");
    if (directory_length >= sizeof(directory) || client_length >= sizeof(local.sun_path) ||
        strlen(control_socket_path) >= sizeof(control.sun_path))
        return fail(out, EREAD_WIFI_ARGUMENT, ENAMETOOLONG);
    if (lstat(runtime_parent, &parent_st) < 0)
        return fail(out, EREAD_WIFI_PATH, errno);
    if (!S_ISDIR(parent_st.st_mode) || parent_st.st_uid != geteuid() ||
        (parent_st.st_mode & 0777) != 0700)
        return fail(out, EREAD_WIFI_PATH, EPERM);

    memcpy(directory, runtime_parent, strlen(runtime_parent) + 1);
    if (directory[strlen(directory) - 1] != '/') strcat(directory, "/");
    strcat(directory, "wifi-status-XXXXXX");
    if (mkdtemp(directory) == NULL) return fail(out, EREAD_WIFI_PATH, errno);
    made_dir = true;
    if (lstat(directory, &dir_st) < 0) { saved = errno; goto finish; }
    have_dir_identity = true;
    if (!S_ISDIR(dir_st.st_mode) || dir_st.st_uid != geteuid() ||
        (dir_st.st_mode & 0777) != 0700) {
        saved = EPERM;
        goto finish;
    }
    int client_path_length = snprintf(client_path, sizeof(client_path), "%s/client", directory);
    if (client_path_length < 0 || (size_t)client_path_length >= sizeof(client_path) ||
        (size_t)client_path_length >= sizeof(local.sun_path)) {
        saved = ENAMETOOLONG; goto finish;
    }
    fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) { saved = errno; goto finish; }
    int passcred = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &passcred, sizeof(passcred)) < 0) {
        saved = errno; goto finish;
    }
    local.sun_family = AF_UNIX;
    memcpy(local.sun_path, client_path, strlen(client_path) + 1);
    if (bind(fd, (struct sockaddr *)&local,
             (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(client_path) + 1)) < 0) {
        saved = errno; goto finish;
    }
    made_socket = true;
    if (chmod(client_path, 0600) < 0) { saved = errno; goto finish; }
    if (lstat(client_path, &sock_st) < 0) { saved = errno; goto finish; }
    have_socket_identity = true;
    if (!S_ISSOCK(sock_st.st_mode) || sock_st.st_uid != geteuid() ||
        (sock_st.st_mode & 0777) != 0600) { saved = EPERM; goto finish; }
    control.sun_family = AF_UNIX;
    memcpy(control.sun_path, control_socket_path, strlen(control_socket_path) + 1);
    if (sendto(fd, "STATUS", 6, MSG_NOSIGNAL,
        (struct sockaddr *)&control,
        (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(control_socket_path) + 1)) != 6) {
        saved = errno == 0 ? EIO : errno; goto finish;
    }
    if (monotonic_ms(&deadline) < 0) { saved = errno; goto finish; }
    deadline += timeout_ms;
    for (;;) {
        int64_t now;
        if (monotonic_ms(&now) < 0) { saved = errno; goto finish; }
        int64_t remaining = deadline - now;
        if (remaining <= 0) { saved = ETIMEDOUT; result.code = EREAD_WIFI_TIMEOUT; goto finish; }
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        int polled = poll(&pfd, 1, remaining > INT_MAX ? INT_MAX : (int)remaining);
        if (polled < 0 && errno == EINTR) continue;
        if (polled < 0) { saved = errno; goto finish; }
        if (polled == 0) { saved = ETIMEDOUT; result.code = EREAD_WIFI_TIMEOUT; goto finish; }
        if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) { saved = EIO; goto finish; }
        char payload[WIFI_REPLY_MAX];
        union {
            struct cmsghdr alignment;
            char bytes[CMSG_SPACE(sizeof(struct ucred)) * 2];
        } ancillary = {0};
        struct iovec iov = {.iov_base = payload, .iov_len = sizeof(payload) - 1};
        struct msghdr message = {0};
        socklen_t source_length = sizeof(source);
        message.msg_name = &source;
        message.msg_namelen = source_length;
        message.msg_iov = &iov;
        message.msg_iovlen = 1;
        message.msg_control = ancillary.bytes;
        message.msg_controllen = sizeof(ancillary.bytes);
        ssize_t received = recvmsg(fd, &message, MSG_DONTWAIT);
        if (received < 0 && errno == EINTR) continue;
        if (received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (received < 0) { saved = errno; goto finish; }
        if ((message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0 || received <= 0) {
            saved = EMSGSIZE; result.code = EREAD_WIFI_PROTOCOL; goto finish;
        }
        if (!source_matches(&source, message.msg_namelen, control_socket_path)) {
            saved = EACCES; result.code = EREAD_WIFI_PEER; goto finish;
        }
        unsigned cred_count = 0;
        struct ucred *credentials = NULL;
        for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&message); cmsg != NULL;
             cmsg = CMSG_NXTHDR(&message, cmsg)) {
            if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_CREDENTIALS) {
                if (cmsg->cmsg_len != CMSG_LEN(sizeof(struct ucred))) {
                    saved = EPROTO; result.code = EREAD_WIFI_PEER; goto finish;
                }
                cred_count++;
                credentials = (struct ucred *)CMSG_DATA(cmsg);
            }
        }
        if (cred_count != 1 || credentials == NULL || credentials->uid != expected_peer_uid) {
            saved = EACCES; result.code = EREAD_WIFI_PEER; goto finish;
        }
        payload[received] = '\0';
        if (memchr(payload, '\0', (size_t)received) != NULL ||
            !parse_status(payload, &result)) {
            saved = EPROTO; result.code = EREAD_WIFI_PROTOCOL; goto finish;
        }
        result.code = EREAD_WIFI_OK;
        result.system_errno = 0;
        ret = 0;
        goto finish;
    }

finish:
    if (saved == 0 && ret < 0) saved = EIO;
    if (fd >= 0) close(fd);
    if (made_socket) {
        if (!have_socket_identity) cleanup_error = ESTALE;
        else if (lstat(client_path, &now_st) < 0 || now_st.st_dev != sock_st.st_dev ||
            now_st.st_ino != sock_st.st_ino || !S_ISSOCK(now_st.st_mode) ||
            now_st.st_uid != geteuid()) cleanup_error = errno == 0 ? ESTALE : errno;
        else if (unlink(client_path) < 0) cleanup_error = errno;
    }
    if (made_dir) {
        if (!have_dir_identity) cleanup_error = cleanup_error == 0 ? ESTALE : cleanup_error;
        else if (lstat(directory, &now_st) < 0 || now_st.st_dev != dir_st.st_dev ||
            now_st.st_ino != dir_st.st_ino || !S_ISDIR(now_st.st_mode) ||
            now_st.st_uid != geteuid() || (now_st.st_mode & 0777) != 0700)
            cleanup_error = cleanup_error == 0 ? (errno == 0 ? ESTALE : errno) : cleanup_error;
        else if (rmdir(directory) < 0 && cleanup_error == 0) cleanup_error = errno;
    }
    if (cleanup_error != 0) {
        result.code = EREAD_WIFI_CLEANUP;
        result.system_errno = cleanup_error;
        ret = -1;
        saved = cleanup_error;
    } else if (ret < 0) {
        result.system_errno = saved;
    }
    *out = result;
    errno = saved;
    return ret;
}
