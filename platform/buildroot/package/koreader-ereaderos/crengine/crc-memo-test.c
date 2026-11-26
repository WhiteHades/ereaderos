// SPDX-License-Identifier: MIT
// The CRC memo (src/runtime/ereaderos-crcmemo.h) on the build host: its CRC32 is zlib's; a hit for
// the same file in the same boot; a miss once the file changes, is replaced or is rewritten in place
// with its times put back; a line of another boot is trusted only once verification read it whole,
// and dropped if its bytes changed; one line per path, a bounded memo, and torn lines skipped.
//   crc-memo-test NEW-DIRECTORY
#include "crcmemo.h"
#include <assert.h>
#include <zlib.h>

static const char * dir;
static struct crc_memo identity(const char * path)
{
    struct crc_memo m;
    int fd = open(path, O_RDONLY);
    assert(fd >= 0 && crc_memo_identity(fd, path, &m));
    close(fd);
    return m;
}
static uint32_t whole(const char * path)
{
    uint32_t crc;
    int fd = open(path, O_RDONLY);
    assert(fd >= 0 && crc_memo_whole(fd, &crc) && !close(fd));
    return crc;
}
static void put(const char * path, const char * text)
{
    FILE * f = fopen(path, "w");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}
static int lines(void)
{
    char buf[CRC_MEMO_BYTES + 1], * at = buf, * line;
    size_t length;
    struct crc_memo seen;
    int n = 0;
    crc_memo_read(dir, buf);
    while (crc_memo_next(&at, &seen, &line, &length)) ++n;
    return n;
}

int main(int argc, char ** argv)
{
    char book[512], other[512], memo[512];
    assert(argc == 2 && !mkdir(dir = argv[1], 0755));
    snprintf(book, sizeof book, "%s/book.epub", dir);
    snprintf(memo, sizeof memo, "%s/" CRC_MEMO_NAME, dir);

    static unsigned char bytes[200000]; // zlib's CRC32, whole and in parts
    for (size_t i = 0; i < sizeof bytes; ++i) bytes[i] = (unsigned char)(i * 7919 + (i >> 9));
    assert(crc_memo_crc32(crc_memo_crc32(0, bytes, 77777), bytes + 77777, sizeof bytes - 77777) == crc32(0, bytes, sizeof bytes));

    put(book, "one");
    struct crc_memo m = identity(book);
    assert(m.boot && !crc_memo_find(dir, &m));
    m.crc = whole(book);
    crc_memo_store(dir, &m);
    struct crc_memo r = identity(book);
    assert(crc_memo_find(dir, &r) && r.crc == m.crc);

    put(book, "two!"); // a changed file is read again
    r = identity(book);
    assert(!crc_memo_find(dir, &r));
    m = r, m.crc = whole(book);
    crc_memo_store(dir, &m); // replaces its line
    assert(lines() == 1);

    snprintf(other, sizeof other, "%s/new", dir); // replaced by a file of the same size and time: read again
    put(other, "2wo!");
    struct stat st;
    assert(!stat(book, &st) && !utimensat(AT_FDCWD, other, (struct timespec[]){ st.st_atim, st.st_mtim }, 0) && !rename(other, book));
    r = identity(book);
    assert(r.size == m.size && r.sec == m.sec && r.nsec == m.nsec && !crc_memo_find(dir, &r));
    m = r, m.crc = whole(book);
    crc_memo_store(dir, &m);

    int fd = open(book, O_WRONLY); // rewritten in place, same size, its time put back: read again
    assert(fd >= 0 && pwrite(fd, "TWO!", 4, 0) == 4 && !futimens(fd, (struct timespec[]){ st.st_atim, st.st_mtim }) && !close(fd));
    r = identity(book);
    assert(r.size == m.size && r.sec == m.sec && r.nsec == m.nsec && r.id == m.id && !crc_memo_find(dir, &r));

    // A line from another boot is not used until verification reads the file whole; then it is.
    m = r, m.crc = whole(book), m.boot ^= 1;
    crc_memo_store(dir, &m);
    r = identity(book);
    assert(!crc_memo_find(dir, &r));
    crc_memo_verify(dir);
    r = identity(book);
    assert(crc_memo_find(dir, &r) && r.crc == m.crc);
    // One whose bytes are not what its CRC says is dropped by verification (m still carries the other boot).
    m.crc ^= 1;
    crc_memo_store(dir, &m);
    crc_memo_verify(dir);
    r = identity(book);
    assert(!crc_memo_find(dir, &r) && lines() == 0);
    m = r, m.crc = whole(book);
    crc_memo_store(dir, &m);

    for (int i = 0; i < CRC_MEMO_LINES + 6; i++) { // the newest lines stay
        snprintf(other, sizeof other, "%s/%d", dir, i);
        put(other, "x");
        struct crc_memo o = identity(other);
        o.crc = (unsigned)i;
        crc_memo_store(dir, &o);
    }
    assert(lines() == CRC_MEMO_LINES);
    r = identity(book);
    assert(!crc_memo_find(dir, &r)); // the oldest line went

    struct crc_memo last = identity(other); // a torn write: half a line, then garbage
    assert(crc_memo_find(dir, &last) && last.crc == CRC_MEMO_LINES + 5);
    FILE * f = fopen(memo, "a");
    assert(f && fputs("0000beef 1 2 3 4 5 6 7 8 9 /x\n\x01\x02 9", f) >= 0 && !fclose(f));
    m = identity(book), m.crc = 0x1234;
    crc_memo_store(dir, &m);
    m.crc = 0;
    assert(crc_memo_find(dir, &m) && m.crc == 0x1234 && crc_memo_find(dir, &last));

    // A file written in this boot is forgotten by name, and only it.
    crc_memo_forget(dir, book);
    m = identity(book);
    assert(!crc_memo_find(dir, &m) && crc_memo_find(dir, &last));

    return 0;
}
