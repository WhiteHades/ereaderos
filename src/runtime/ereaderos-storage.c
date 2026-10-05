/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _FILE_OFFSET_BITS 64
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-c23.h"
#include "ereaderos-storage.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

static_assert(sizeof(off_t) >= 8, "storage requires 64 bit file offsets");

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool read_sector(int fd, uint64_t offset, uint8_t *buffer)
{
    if (offset > (uint64_t)INT64_MAX - 512) return false;
    size_t done = 0;
    while (done < 512) {
        ssize_t n = pread(fd, buffer + done, 512 - done,
                          (off_t)(offset + done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        done += (size_t)n;
    }
    return true;
}

enum ereaderos_store_result ereaderos_store_probe(
    int fd, uint64_t offset, uint64_t backing_bytes,
    struct ereaderos_store_geometry *output)
{
    if (fd < 0 || !output) return EREADEROS_STORE_ARGUMENT;
    if (offset % 512 || offset > backing_bytes ||
        backing_bytes - offset < 512 || backing_bytes > INT64_MAX)
        return EREADEROS_STORE_BOUNDS;
    uint8_t boot[512], auxiliary[512];
    if (!read_sector(fd, offset, boot)) return EREADEROS_STORE_IO;
    struct ereaderos_store_geometry g = {
        .offset_bytes = offset, .backing_bytes = backing_bytes,
        .sector_bytes = le16(boot + 11), .cluster_sectors = boot[13],
        .reserved_sectors = le16(boot + 14), .fat_count = boot[16],
        .total_sectors = le32(boot + 32), .fat_sectors = le32(boot + 36)
    };
    uint16_t flags = le16(boot + 40);
    if (boot[510] != 0x55 || boot[511] != 0xaa || g.sector_bytes != 512 ||
        !g.cluster_sectors || g.cluster_sectors > 128 ||
        (g.cluster_sectors & (g.cluster_sectors - 1)) ||
        !g.reserved_sectors || !g.fat_count || g.fat_count > 2 ||
        !g.total_sectors || !g.fat_sectors || le16(boot + 17) ||
        le16(boot + 19) || le16(boot + 22) || le16(boot + 42) ||
        (flags & 0xff70) ||
        ((flags & 0x80) && (flags & 0xf) >= g.fat_count))
        return EREADEROS_STORE_GEOMETRY;
    g.volume_bytes = (uint64_t)g.total_sectors * g.sector_bytes;
    if (g.volume_bytes > backing_bytes - offset)
        return EREADEROS_STORE_BOUNDS;
    uint64_t overhead = g.reserved_sectors +
                        (uint64_t)g.fat_count * g.fat_sectors;
    if (overhead >= g.total_sectors) return EREADEROS_STORE_GEOMETRY;
    uint64_t clusters = (g.total_sectors - overhead) / g.cluster_sectors;
    uint32_t root = le32(boot + 44);
    if (clusters < 65525 || clusters > 0x0fffffee || root < 2 ||
        root >= clusters + 2 ||
        (clusters + 2) * 4 > (uint64_t)g.fat_sectors * g.sector_bytes)
        return EREADEROS_STORE_GEOMETRY;
    g.cluster_count = (uint32_t)clusters;
    uint16_t info = le16(boot + 48), backup = le16(boot + 50);
    if (info != 0xffff) {
        if (!info || info >= g.reserved_sectors)
            return EREADEROS_STORE_FSINFO;
        if (!read_sector(fd, offset + (uint64_t)info * 512, auxiliary))
            return EREADEROS_STORE_IO;
        if (le32(auxiliary) != 0x41615252 ||
            le32(auxiliary + 484) != 0x61417272 ||
            le32(auxiliary + 508) != 0xaa550000)
            return EREADEROS_STORE_FSINFO;
        /* Free count and next cluster are advisory and may be stale. */
        g.fsinfo_checked = true;
    }
    if (backup && backup != 0xffff) {
        if (backup >= g.reserved_sectors || backup == info)
            return EREADEROS_STORE_BACKUP;
        if (!read_sector(fd, offset + (uint64_t)backup * 512, auxiliary))
            return EREADEROS_STORE_IO;
        /* BPB geometry ends at byte63. Status byte65 may differ legitimately. */
        if (auxiliary[510] != 0x55 || auxiliary[511] != 0xaa ||
            memcmp(boot + 11, auxiliary + 11, 53))
            return EREADEROS_STORE_BACKUP;
        g.backup_checked = true;
    }
    *output = g;
    return EREADEROS_STORE_OK;
}

const char *ereaderos_store_result_text(enum ereaderos_store_result result)
{
    switch (result) {
    case EREADEROS_STORE_OK: return "valid FAT32 geometry";
    case EREADEROS_STORE_ARGUMENT: return "invalid inspector argument";
    case EREADEROS_STORE_IO: return "cannot read complete storage header";
    case EREADEROS_STORE_GEOMETRY: return "unsupported or invalid FAT32 geometry";
    case EREADEROS_STORE_BOUNDS: return "storage geometry exceeds backing bounds";
    case EREADEROS_STORE_FSINFO: return "invalid FAT32 information sector";
    case EREADEROS_STORE_BACKUP: return "invalid FAT32 backup geometry";
    }
    return "unknown storage inspection result";
}
