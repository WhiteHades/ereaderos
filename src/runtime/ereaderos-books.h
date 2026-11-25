/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What readers keep about a book, in KOReader's own files so the shell and the
 * reader always agree: read state, collections, highlights and notes. The shell
 * reads them here; KOReader's own code writes them. Changes return 0 when saved. */
#ifndef EREADEROS_BOOKS_H
#define EREADEROS_BOOKS_H
#include "ereaderos.h"

/* A Lua string value after `key`, unescaped; the length. */
size_t books_lua_string(const char *from, const char *end, const char *key, char *out, size_t size);
bool books_lua_number(const char *from, const char *end, const char *key, double *out);
/* The metadata file of a book. */
void books_sidecar(const char *book, char *out, size_t size);
int books_mark(const char *book, bool finished);

/* Collections, as they are in the file; load again after an app ran. */
void collections_load(void);
size_t collections_count(void);
const char *collections_key(size_t i);
const char *collections_name(size_t i);
size_t collections_size(size_t i);
bool collections_has(size_t i, const char *book);
int collections_put(const char *key, const char *book, bool in);
/* A new one, with a first book when there is one. */
int collections_add(const char *name, const char *book); /* 0, -2 when the name is taken, else -1 */
int collections_remove(size_t i);

/* A book's highlights and notes, in the book's order: counted in a metadata
 * file's text, loaded for one book, then listed or saved as Markdown. */
struct note { const char *text, *note, *chapter; int page; };
uint16_t notes_count(const char *text, size_t size);
int notes_load(const char *book);
size_t notes_list(const struct note **notes);
int notes_save(const char *book, const char *title, const char *author);
#endif
