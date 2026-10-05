/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_WIFI_H
#define EREADEROS_WIFI_H
#include "ereaderos-c23.h"
#include <sys/types.h>

#define EREAD_WIFI_STATE_MAX 32
#define EREAD_WIFI_SSID_MAX 256
#define EREAD_WIFI_BSSID_MAX 32
#define EREAD_WIFI_IP_MAX 64

enum ereaderos_wifi_state {
    EREAD_WIFI_UNINITIALIZED = 0,
    EREAD_WIFI_DISABLED,
    EREAD_WIFI_DISCONNECTED,
    EREAD_WIFI_INACTIVE,
    EREAD_WIFI_SCANNING,
    EREAD_WIFI_AUTHENTICATING,
    EREAD_WIFI_ASSOCIATING,
    EREAD_WIFI_ASSOCIATED,
    EREAD_WIFI_FOUR_WAY_HANDSHAKE,
    EREAD_WIFI_GROUP_HANDSHAKE,
    EREAD_WIFI_COMPLETED,
    EREAD_WIFI_COUNTRY_UPDATE
};

struct ereaderos_wifi_status {
    int code;
    int system_errno;
    enum ereaderos_wifi_state state;
    bool has_ssid;
    bool has_bssid;
    bool has_ip_address;
    char state_text[EREAD_WIFI_STATE_MAX];
    char ssid[EREAD_WIFI_SSID_MAX]; /* wpa_cli escaping is preserved verbatim. */
    char bssid[EREAD_WIFI_BSSID_MAX];
    char ip_address[EREAD_WIFI_IP_MAX];
};

enum ereaderos_wifi_error {
    EREAD_WIFI_OK = 0,
    EREAD_WIFI_ARGUMENT = 1,
    EREAD_WIFI_PATH = 2,
    EREAD_WIFI_IO = 3,
    EREAD_WIFI_TIMEOUT = 4,
    EREAD_WIFI_PROTOCOL = 5,
    EREAD_WIFI_PEER = 6,
    EREAD_WIFI_CLEANUP = 7
};

/* Sends only the fixed STATUS request to a pre-existing wpa_supplicant UNIX
 * datagram control socket. runtime_parent must be an existing, caller-owned
 * 0700 directory. expected_peer_uid is normally geteuid(); tests can provide
 * a different value to exercise kernel credential rejection. timeout_ms is
 * bounded to 1..5000. No association or configuration operation is performed.
 * Returns 0 on success and -1 on failure; out always receives the result. */
[[nodiscard]] int ereaderos_wifi_status_query(const char *control_socket_path,
    const char *runtime_parent, uid_t expected_peer_uid, unsigned timeout_ms,
    struct ereaderos_wifi_status *out);
#endif
