// SPDX-License-Identifier: MIT
// The CRC memo of 0001-crengine-crc-memo.patch on the build host: a hit for the same
// file, a miss once it changes, is replaced or is rewritten in place, one line per path, a bounded memo, and torn lines skipped.
//   crc-memo-test NEW-DIRECTORY
#include "crcmemo.h"
#include <assert.h>

static const char * dir;
static struct crc_memo identity(const char * path)
{
    struct crc_memo m;
    int fd = open(path, O_RDONLY);
    assert(fd >= 0 && crc_memo_identity(fd, path, &m));
    close(fd);
    return m;
}
static void put(const char * path, const char * text)
{
    FILE * f = fopen(path, "w");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}

int main(int argc, char ** argv)
{
    char book[512], other[512], memo[512];
    assert(argc == 2 && !mkdir(dir = argv[1], 0755));
    snprintf(book, sizeof book, "%s/book.epub", dir);
    snprintf(memo, sizeof memo, "%s/" CRC_MEMO_NAME, dir);
    put(book, "one");
    struct crc_memo m = identity(book);
    assert(!crc_memo_find(dir, &m));
    m.crc = 0xcafe;
    crc_memo_store(dir, &m);
    m.crc = 0;
    assert(crc_memo_find(dir, &m) && m.crc == 0xcafe);

    put(book, "two!"); // a changed file is read again
    m = identity(book);
    assert(!crc_memo_find(dir, &m));
    m.crc = 0xbeef;
    crc_memo_store(dir, &m); // replaces its line

    snprintf(other, sizeof other, "%s/new", dir); // replaced by a file of the same size and time: read again
    put(other, "2wo!");
    struct stat st;
    assert(!stat(book, &st) && !utimensat(AT_FDCWD, other, (struct timespec[]){ st.st_atim, st.st_mtim }, 0) && !rename(other, book));
    struct crc_memo r = identity(book);
    assert(r.size == m.size && r.sec == m.sec && r.nsec == m.nsec && !crc_memo_find(dir, &r));
    m = identity(book);
    m.crc = 0xbeef;
    crc_memo_store(dir, &m);

    int fd = open(book, O_WRONLY); /* rewritten in place, same size, its time put back: read again */
    assert(fd >= 0 && pwrite(fd, "TWO!", 4, 0) == 4 && !futimens(fd, (struct timespec[]){ st.st_atim, st.st_mtim }) && !close(fd));
    r = identity(book);
    assert(r.size == m.size && r.sec == m.sec && r.nsec == m.nsec && r.id == m.id && !crc_memo_find(dir, &r));
    m = r, m.crc = 0xbeef;
    crc_memo_store(dir, &m);

    for (int i = 0; i < CRC_MEMO_LINES + 6; i++) { // the newest lines stay
        snprintf(other, sizeof other, "%s/%d", dir, i);
        put(other, "x");
        struct crc_memo o = identity(other);
        o.crc = (unsigned)i;
        crc_memo_store(dir, &o);
    }
    char buf[CRC_MEMO_BYTES + 1], * at = buf, * line;
    size_t length, lines = 0;
    crc_memo_read(dir, buf);
    struct crc_memo seen;
    while (crc_memo_next(&at, &seen, &line, &length)) lines++;
    assert(lines == CRC_MEMO_LINES);
    m = identity(book);
    assert(!crc_memo_find(dir, &m)); // the oldest line went

    struct crc_memo last = identity(other); // a torn write: half a line, then garbage
    assert(crc_memo_find(dir, &last) && last.crc == CRC_MEMO_LINES + 5);
    FILE * f = fopen(memo, "a");
    assert(f && fputs("0000beef 1 2 3 4 5 /x\n\x01\x02 9", f) >= 0 && !fclose(f));
    m.crc = 0x1234;
    crc_memo_store(dir, &m);
    m.crc = 0;
    assert(crc_memo_find(dir, &m) && m.crc == 0x1234 && crc_memo_find(dir, &last));

    return 0;
}
