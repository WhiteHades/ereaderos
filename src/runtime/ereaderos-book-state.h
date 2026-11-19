/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EREADEROS_BOOK_STATE_H
#define EREADEROS_BOOK_STATE_H
#include "ereaderos-c23.h"
#include <stddef.h>
#include <stdint.h>

#define EREADEROS_BOOK_STATE_COUNT 4U
#define EREADEROS_BOOK_PATH_BYTES 4096U
#define EREADEROS_BOOK_TEXT_BYTES 256U
#define EREADEROS_COVER_WIDTH 96U
#define EREADEROS_COVER_HEIGHT 128U
#define EREADEROS_COVER_BYTES (EREADEROS_COVER_WIDTH * EREADEROS_COVER_HEIGHT)
#define EREADEROS_BOOK_STATE_BYTES 73728U

struct ereaderos_book {
    char path[EREADEROS_BOOK_PATH_BYTES];
    char title[EREADEROS_BOOK_TEXT_BYTES];
    char author[EREADEROS_BOOK_TEXT_BYTES];
    /* -1 means unknown; otherwise inclusive 0..10000 basis points. */
    int progress;
    bool has_cover;
    uint8_t cover[EREADEROS_COVER_BYTES];
};

struct ereaderos_book_state {
    size_t count;
    struct ereaderos_book books[EREADEROS_BOOK_STATE_COUNT];
};

/* Reader-owned atomic projection, never an executable sidecar or document.
 * Wire format: EBS1\nCOUNT\n, then COUNT records consisting of the canonical
 * decimal line "PATH_BYTES TITLE_BYTES AUTHOR_BYTES PROGRESS COVER_BYTES\n",
 * exactly those raw fields in that order, and one final newline. Cover bytes
 * are absent or fixed 96x128 row-major grayscale. Titles/authors are bounded
 * printable UTF-8. Load validates regular book identities within library.
 * Failure clears the whole state and returns a negative errno. */
int ereaderos_book_state_load(const char *home, const char *library,
                             struct ereaderos_book_state *state);
#endif
