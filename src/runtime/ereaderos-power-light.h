/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_POWER_LIGHT_H
#define EREADEROS_POWER_LIGHT_H
#include "ereaderos-frontlight.h"
#include <stdint.h>
#include <sys/types.h>

enum ereaderos_power_light_error {
    EREAD_LIGHT_OK, EREAD_LIGHT_ARGUMENT, EREAD_LIGHT_BUSY,
    EREAD_LIGHT_STALE, EREAD_LIGHT_ROOT, EREAD_LIGHT_HARDWARE,
    EREAD_LIGHT_CONFLICT
};
struct ereaderos_power_light {
    uint64_t transaction;
    dev_t root_device;
    ino_t root_inode;
    int level;
    int raw;
    bool darken_attempted;
};

void ereaderos_power_light_init(struct ereaderos_power_light *light);

/* Suspend preparation participant, not a complete power daemon. The caller
 * qualifies the PW4 me9 day profile and holds exclusive frontlight ownership
 * through restoration. The initialized struct is caller-owned and must not
 * be reinitialized while a transaction is pending. No allocation or retained
 * FDs. NULL root means /sys; fixture roots use the same native hardware code.
 * Capture before preparation, darken after panel drain, restore after wake
 * or cancellation/error. Tokens must be nonzero and not reused by the caller.
 * Restore confirms the exact captured raw AND actual brightness, then releases
 * the transaction. Failure retains the snapshot for verified recovery/retry.
 * A different root or distinguishable external brightness is rejected before
 * overwrite. Zero after darkening is indistinguishable from another writer's
 * zero, so exclusive ownership is mandatory. Keep the trusted root tree stable
 * during calls; the identity check is not atomic against path replacement.
 * hw reports the last native read/write when reached; early rejection leaves
 * it unchanged. Native sysfs I/O is synchronous; run outside the UI path.
 * Kernel suspend, wake sources, network and display have separate owners.
 */
[[nodiscard]] enum ereaderos_power_light_error ereaderos_power_light_capture(
    const char *root, uint64_t transaction, struct ereaderos_power_light *light,
    struct ereaderos_frontlight_result *hw);
[[nodiscard]] enum ereaderos_power_light_error ereaderos_power_light_darken(
    const char *root, uint64_t transaction, struct ereaderos_power_light *light,
    struct ereaderos_frontlight_result *hw);
[[nodiscard]] enum ereaderos_power_light_error ereaderos_power_light_restore(
    const char *root, uint64_t transaction, struct ereaderos_power_light *light,
    struct ereaderos_frontlight_result *hw);
#endif
