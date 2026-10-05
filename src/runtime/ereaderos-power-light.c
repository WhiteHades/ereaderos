/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-power-light.h"
#include <stddef.h>
#include <sys/stat.h>

void ereaderos_power_light_init(struct ereaderos_power_light *light)
{
    if (light != NULL) *light = (struct ereaderos_power_light){0};
}

static bool root_identity(const char *root, struct stat *identity)
{
    return stat(root == NULL ? "/sys" : root, identity) == 0 &&
        S_ISDIR(identity->st_mode);
}

static enum ereaderos_power_light_error validate(const char *root,
    uint64_t transaction, const struct ereaderos_power_light *light,
    const struct ereaderos_frontlight_result *hw)
{
    struct stat identity;
    if (light == NULL || hw == NULL || transaction == 0)
        return EREAD_LIGHT_ARGUMENT;
    if (light->transaction != transaction) return EREAD_LIGHT_STALE;
    if (!root_identity(root, &identity) ||
        identity.st_dev != light->root_device || identity.st_ino != light->root_inode)
        return EREAD_LIGHT_ROOT;
    return EREAD_LIGHT_OK;
}

enum ereaderos_power_light_error ereaderos_power_light_capture(
    const char *root, uint64_t transaction, struct ereaderos_power_light *light,
    struct ereaderos_frontlight_result *hw)
{
    struct stat identity;
    if (light == NULL || hw == NULL || transaction == 0)
        return EREAD_LIGHT_ARGUMENT;
    if (light->transaction != 0) return EREAD_LIGHT_BUSY;
    if (!root_identity(root, &identity)) return EREAD_LIGHT_ROOT;
    if (ereaderos_frontlight_pw4_day_get(root, hw) != 0)
        return EREAD_LIGHT_HARDWARE;
    *light = (struct ereaderos_power_light){
        .transaction = transaction, .root_device = identity.st_dev,
        .root_inode = identity.st_ino, .level = hw->level, .raw = hw->observed_raw
    };
    return EREAD_LIGHT_OK;
}

enum ereaderos_power_light_error ereaderos_power_light_darken(
    const char *root, uint64_t transaction, struct ereaderos_power_light *light,
    struct ereaderos_frontlight_result *hw)
{
    enum ereaderos_power_light_error error = validate(root, transaction, light, hw);
    if (error != EREAD_LIGHT_OK) return error;
    if (light->darken_attempted) return EREAD_LIGHT_BUSY;
    if (ereaderos_frontlight_pw4_day_get(root, hw) != 0)
        return EREAD_LIGHT_HARDWARE;
    if (hw->observed_raw != light->raw) return EREAD_LIGHT_CONFLICT;
    /* Even a failed setter may have changed hardware before reporting error. */
    light->darken_attempted = true;
    return ereaderos_frontlight_pw4_day_set(root, 0, hw) == 0
        ? EREAD_LIGHT_OK : EREAD_LIGHT_HARDWARE;
}

enum ereaderos_power_light_error ereaderos_power_light_restore(
    const char *root, uint64_t transaction, struct ereaderos_power_light *light,
    struct ereaderos_frontlight_result *hw)
{
    enum ereaderos_power_light_error error = validate(root, transaction, light, hw);
    if (error != EREAD_LIGHT_OK) return error;
    if (ereaderos_frontlight_pw4_day_get(root, hw) != 0)
        return EREAD_LIGHT_HARDWARE;
    if (hw->observed_raw != light->raw) {
        if (!light->darken_attempted || hw->observed_raw != 0)
            return EREAD_LIGHT_CONFLICT;
        if (ereaderos_frontlight_pw4_day_set(root, light->level, hw) != 0)
            return EREAD_LIGHT_HARDWARE;
    }
    if (hw->observed_raw != light->raw || hw->observed_actual != light->raw)
        return EREAD_LIGHT_HARDWARE;
    ereaderos_power_light_init(light);
    return EREAD_LIGHT_OK;
}
