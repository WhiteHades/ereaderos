/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _FILE_OFFSET_BITS 64
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-c23.h"
#include "ereaderos-storage.h"

#include <fcntl.h>
#include <inttypes.h>
#include <linux/fs.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    bool device = argc == 3 && !strcmp(argv[1], "--device");
    bool image = argc == 3 && !strcmp(argv[1], "--image");
    if (!device && !image) {
        fprintf(stderr, "Usage: ereaderos-storage --device PATH | --image PATH\n");
        return 2;
    }
    int fd = open(argv[2], O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) { perror("ereaderos-storage: open"); return 125; }
    struct stat st;
    uint64_t bytes = 0;
    bool ready = fstat(fd, &st) == 0;
    if (ready && device) {
        ready = S_ISBLK(st.st_mode) && ioctl(fd, BLKGETSIZE64, &bytes) == 0;
    } else if (ready) {
        ready = S_ISREG(st.st_mode) && st.st_size > 0;
        if (ready) bytes = (uint64_t)st.st_size;
    }
    if (!ready) {
        fprintf(stderr, "ereaderos-storage: input type or size unavailable\n");
        close(fd);
        return 125;
    }
    struct ereaderos_store_geometry g;
    enum ereaderos_store_result result = ereaderos_store_probe(fd, 8192, bytes, &g);
    int close_result = close(fd);
    if (result != EREADEROS_STORE_OK || close_result) {
        fprintf(stderr, "ereaderos-storage: %s\n", close_result ?
                "descriptor close failed" : ereaderos_store_result_text(result));
        return 125;
    }
    printf("offset_bytes=%" PRIu64 " volume_bytes=%" PRIu64
           " backing_bytes=%" PRIu64 " sector_bytes=%u cluster_sectors=%u"
           " cluster_count=%" PRIu32 " fsinfo_checked=%u backup_checked=%u\n",
           g.offset_bytes, g.volume_bytes, g.backing_bytes,
           (unsigned)g.sector_bytes, (unsigned)g.cluster_sectors,
           g.cluster_count, (unsigned)g.fsinfo_checked, (unsigned)g.backup_checked);
    return 0;
}
