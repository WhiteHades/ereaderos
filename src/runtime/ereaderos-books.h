/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What readers keep about a book, in KOReader's own files so the shell and the
 * reader always agree: read state, collections, highlights and notes. */
#ifndef EREADEROS_BOOKS_H
#define EREADEROS_BOOKS_H
#include "ereaderos.h"

/* A Lua string value after `key`, unescaped; the length. */
size_t books_lua_string(const char *from, const char *end, const char *key, char *out, size_t size);
/* The metadata file beside a book, in its .sdr folder. */
void books_sidecar(const char *book, char *out, size_t size);
int books_mark(const char *book, bool finished);

/* Collections, as they are in the file; load again after a change or an app. */
void collections_load(void);
size_t collections_count(void);
const char *collections_name(size_t i);
size_t collections_size(size_t i);
bool collections_has(size_t i, const char *book);
int collections_toggle(size_t i, const char *book);
int collections_add(const char *name);
int collections_remove(size_t i);

/* A book's highlights and notes, in the book's order. */
struct note { const char *text, *note, *chapter; int page; };
size_t notes_load(const char *book, const struct note **notes);
/* All of them as Markdown in /mnt/us/ereaderos/notes; 0 when saved. */
int notes_save(const char *title, const char *author);
#endif
