/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Rebuilds what the e-ink showed from a panel recording (ereaderosctl record on, scripts/record.sh), as a
 * video at 30 frames a second and one picture at each moment the panel changed, so a fault that lasts a
 * tenth of a second can be looked at. The panel is modelled by its three ways to refresh:
 *   fast (DU)      the changed pixels go straight to black or white after 120 ms;
 *   settle, clean  the changed pixels reach their gray after 450 ms (GC16), half way at 225 ms;
 *   flash          the whole area goes black, then white, then to its picture (GC16 with a flash).
 *   frames RECORDING OUT_DIR */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 1072, H = 1448, FPS = 30 };
struct head { char magic[4]; uint32_t ms; int16_t x, y, w, h; uint8_t wave, pad[3]; };
struct op { uint32_t at; int kind; const struct head *h; const uint8_t *px; }; /* kind: 0 dither, 1 half, 2 gray, 3 black, 4 white */

static uint8_t panel[W * H];
static int by_time(const void *a, const void *b)
{
    const struct op *x = a, *y = b;
    return x->at < y->at ? -1 : x->at > y->at ? 1 : x->kind - y->kind;
}

static void apply(const struct op *o)
{
    const struct head *h = o->h;
    for (int y = 0; y < h->h; ++y)
        for (int x = 0; x < h->w; ++x) {
            int X = h->x + x, Y = h->y + y;
            if (X < 0 || Y < 0 || X >= W || Y >= H) continue;
            uint8_t *p = &panel[Y * W + X], t = o->px[y * h->w + x];
            if (o->kind == 3) *p = 0;
            else if (o->kind == 4) *p = 255;
            else if (o->kind == 0) { if (*p != t) *p = t >= 128 ? 255 : 0; }
            else if (o->kind == 1) { if (*p != t) *p = (uint8_t)((*p + t) / 2); }
            else *p = t;
        }
}

int main(int argc, char **argv)
{
    if (argc != 3) { fputs("usage: frames RECORDING OUT_DIR\n", stderr); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    uint8_t *data = malloc((size_t)size);
    if (!data || fread(data, 1, (size_t)size, f) != (size_t)size) return 1;
    fclose(f);
    size_t n = 0, cap = 64;
    struct op *ops = malloc(cap * sizeof *ops);
    for (long at = 0; at + (long)sizeof(struct head) <= size;) {
        const struct head *h = (const struct head *)(data + at);
        long bytes = (long)h->w * h->h;
        if (memcmp(h->magic, "EREC", 4) || at + (long)sizeof *h + bytes > size) { fprintf(stderr, "frames: damaged at %ld\n", at); break; }
        const uint8_t *px = data + at + sizeof *h;
        if (n + 3 >= cap) ops = realloc(ops, (cap *= 2) * sizeof *ops);
        if (h->wave == 0) ops[n++] = (struct op){ h->ms + 120, 0, h, px };
        else if (h->wave == 3) ops[n++] = (struct op){ h->ms, 3, h, px }, ops[n++] = (struct op){ h->ms + 200, 4, h, px }, ops[n++] = (struct op){ h->ms + 450, 2, h, px };
        else ops[n++] = (struct op){ h->ms + 225, 1, h, px }, ops[n++] = (struct op){ h->ms + 450, 2, h, px };
        printf("%8.3f s  %-6s %4d,%-4d %4d x %-4d\n", (h->ms - ((const struct head *)data)->ms) / 1000.0,
               (const char *[]){ "fast", "settle", "clean", "flash" }[h->wave & 3], h->x, h->y, h->w, h->h);
        at += (long)sizeof *h + bytes;
    }
    if (!n) return 1;
    qsort(ops, n, sizeof *ops, by_time);
    memset(panel, 255, sizeof panel);
    char cmd[1200], path[1100];
    snprintf(cmd, sizeof cmd, "ffmpeg -loglevel error -y -f rawvideo -pix_fmt gray -s %dx%d -r %d -i - -vf scale=536:724 -pix_fmt yuv420p '%s/panel.mp4'", W, H, FPS, argv[2]);
    FILE *video = popen(cmd, "w");
    uint32_t start = ops[0].at < 200 ? 0 : ops[0].at - 200, end = ops[n - 1].at + 800;
    size_t next = 0, shots = 0;
    for (uint32_t t = start; t <= end; t += 1000 / FPS) {
        bool changed = false;
        while (next < n && ops[next].at <= t) apply(&ops[next++]), changed = true;
        if (video) fwrite(panel, 1, sizeof panel, video);
        if (changed) { /* each moment the panel changed, as a picture */
            snprintf(path, sizeof path, "%s/%05u.pgm", argv[2], t - start);
            FILE *p = fopen(path, "wb");
            if (p) fprintf(p, "P5\n%d %d\n255\n", W, H), fwrite(panel, 1, sizeof panel, p), fclose(p), ++shots;
        }
    }
    if (video) pclose(video);
    fprintf(stderr, "frames: %zu refreshes, %zu moments, %.1f s of video in %s\n", n, shots, (end - start) / 1000.0, argv[2]);
    return 0;
}
