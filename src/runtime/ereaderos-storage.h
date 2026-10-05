/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_STORAGE_H
#define EREADEROS_STORAGE_H

#include <stdint.h>

struct ereaderos_store_geometry {
    uint64_t offset_bytes;
    uint64_t volume_bytes;
    uint64_t backing_bytes;
    uint32_t total_sectors;
    uint32_t cluster_count;
    uint32_t fat_sectors;
    uint16_t sector_bytes;
    uint16_t reserved_sectors;
    uint8_t cluster_sectors;
    uint8_t fat_count;
    bool fsinfo_checked;
    bool backup_checked;
};

enum ereaderos_store_result {
    EREADEROS_STORE_OK,
    EREADEROS_STORE_ARGUMENT,
    EREADEROS_STORE_IO,
    EREADEROS_STORE_GEOMETRY,
    EREADEROS_STORE_BOUNDS,
    EREADEROS_STORE_FSINFO,
    EREADEROS_STORE_BACKUP
};

/* Borrows fd. No writes, allocation or descriptor closure. Output changes only
 * on success. Checks geometry, not FAT chains, file contents or filesystem health.
 * The caller supplies the independently established backing size and offset. */
enum ereaderos_store_result ereaderos_store_probe(
    int fd, uint64_t offset, uint64_t backing_bytes,
    struct ereaderos_store_geometry *output);
const char *ereaderos_store_result_text(enum ereaderos_store_result result);

#endif
