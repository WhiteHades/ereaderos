/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#include "ereaderos.h"
#include "ereaderos-home.h"
#include "ereaderos-book-state.h"
#include "ereaderos-runtime.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct options {
    const char *reader, *terminal, *files, *settings, *book, *library;
    const char *input;
    int replay;
    char resolved_book[PATH_MAX];
    struct ereaderos_book_state books;
};
static volatile sig_atomic_t stop_signal;

static void on_signal(int signo)
{
    if (signo != SIGCHLD) stop_signal = signo;
}
static int parse_options(int argc, char **argv, struct options *o)
{
    memset(o, 0, sizeof(*o));
    o->reader = "/usr/bin/ereaderos-reader";
    o->terminal = "/usr/bin/ereaderos-terminal";
    o->files = "/usr/bin/ereaderos-files";
    o->settings = "/usr/bin/ereaderos-settings";
    o->library = "/mnt/us/documents";
    for (int i = 1; i < argc; i += 2) {
        const char *key = argv[i];
        if (i + 1 >= argc) return -1;
        const char *value = argv[i + 1];
        if (!strcmp(key, "--book")) o->book = value;
        else if (!strcmp(key, "--library")) o->library = value;
        else if (!strcmp(key, "--input")) o->input = value;
#ifdef EREADEROS_REPLAY
        else if (!strcmp(key, "--replay")) { o->input = value; o->replay = 1; }
#endif
        else return -1;
    }
    return 0;
}
static int same_file(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
        a->st_size == b->st_size && a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
        a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
        a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
        a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

static int read_last_book(char path[PATH_MAX])
{
    const char *home = getenv("KO_HOME");
    char state[PATH_MAX], extra;
    struct stat before, after, current;
    size_t filled = 0;
    int fd, valid = 0, length;
    if (!home || !*home) home = "/mnt/us/koreader";
    if (home[0] != '/') return -1;
    length = snprintf(state, sizeof(state), "%s/ereaderos-last-book", home);
    if (length < 0 || (size_t)length >= sizeof(state)) return -1;
    fd = open(state, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    if (fstat(fd, &before) < 0 || !S_ISREG(before.st_mode) ||
        before.st_size <= 0 || before.st_size > 4095 ||
        before.st_size >= PATH_MAX) goto done;
    while (filled < (size_t)before.st_size) {
        ssize_t count = read(fd, path + filled, (size_t)before.st_size - filled);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) goto done;
        filled += (size_t)count;
    }
    for (;;) {
        ssize_t count = read(fd, &extra, 1);
        if (count < 0 && errno == EINTR) continue;
        if (count != 0) goto done;
        break;
    }
    if (fstat(fd, &after) < 0 || !same_file(&before, &after) ||
        lstat(state, &current) < 0 || !S_ISREG(current.st_mode) ||
        !same_file(&before, &current) || memchr(path, '\0', filled)) goto done;
    path[filled] = '\0';
    valid = 1;
done:
    if (close(fd) < 0) valid = 0;
    return valid ? 0 : -1;
}

static int resolve_book_path(const struct options *o, const char *candidate,
                             char resolved[PATH_MAX])
{
    char library[PATH_MAX];
    struct stat file, after, directory;
    size_t length;
    resolved[0] = '\0';
    if (!candidate || candidate[0] != '/' || lstat(candidate, &file) < 0 ||
        !S_ISREG(file.st_mode) || !realpath(o->library, library) ||
        stat(library, &directory) < 0 || !S_ISDIR(directory.st_mode) ||
        !realpath(candidate, resolved)) goto invalid;
    length = strlen(library);
    if (strncmp(resolved, library, length) != 0 || length == 1 ||
        resolved[length] != '/' || lstat(candidate, &after) < 0 ||
        !S_ISREG(after.st_mode) || !same_file(&file, &after) ||
        stat(resolved, &after) < 0 || !S_ISREG(after.st_mode) ||
        !same_file(&file, &after)) goto invalid;
    return 0;
invalid:
    resolved[0] = '\0';
    return -1;
}

static unsigned int enabled_actions(struct options *o)
{
    unsigned int mask=1U<<EREADEROS_EXIT;
    char candidate[PATH_MAX];
    size_t length;
    o->resolved_book[0] = '\0';
    memset(&o->books, 0, sizeof(o->books));
    if(o->reader) mask|=(1U<<EREADEROS_BOOKS)|(1U<<EREADEROS_CONTINUE);
    if(o->terminal) mask|=1U<<EREADEROS_TERMINAL;
    if(o->files) mask|=1U<<EREADEROS_FILES;
    if(o->settings) mask|=1U<<EREADEROS_SETTINGS;
    if (!o->reader) return mask;
    if (o->book) {
        length = strnlen(o->book, sizeof(candidate));
        if (length == 0 || length >= sizeof(candidate)) return mask;
        memcpy(candidate, o->book, length + 1);
    } else if (read_last_book(candidate) < 0) return mask;
    if (resolve_book_path(o, candidate, o->resolved_book) < 0) return mask;
    const char *home = getenv("KO_HOME");
    if (!home || !*home) home = "/mnt/us/koreader";
    if (ereaderos_book_state_load(home, o->library, &o->books) == 0 &&
        o->books.count > 0 && strcmp(o->books.books[0].path, o->resolved_book) == 0) {
        for (size_t i = 1; i < o->books.count; ++i)
            mask |= 1U << (EREADEROS_RECENT1 + (unsigned int)i - 1U);
    } else memset(&o->books, 0, sizeof(o->books));
    return mask | (1U<<EREADEROS_CONTINUE);
}

static const char *resume_title(const struct options *options)
{
    if (options->resolved_book[0] == '\0') return NULL;
    const char *slash = strrchr(options->resolved_book, '/');
    const char *title = slash == NULL ? options->resolved_book : slash + 1;
    return title[0] == '\0' ? NULL : title;
}

static int draw_home(const struct options *options, const char *status,
                     unsigned int enabled)
{
    return ereaderos_display_draw_home_books(&options->books,
        resume_title(options), status, enabled);
}

static int open_home(struct options *o, struct ereaderos_geometry *geometry,
                     struct ereaderos_input *input, struct ereaderos_touch *touch,
                     const char *status, unsigned int *enabled)
{
    *enabled = enabled_actions(o);
    if (ereaderos_display_open_home(geometry) < 0) return -1;
    if (geometry->width <= 1 || geometry->height <= 1 ||
        ereaderos_input_open(o->input, o->replay, input, touch) < 0 ||
        draw_home(o, status, *enabled) < 0) {
        (void)ereaderos_input_close(input);
        (void)ereaderos_display_close();
        return -1;
    }
    return 0;
}

static void close_home(struct ereaderos_input *input)
{
    (void)ereaderos_input_close(input);
    (void)ereaderos_display_close();
}

int ereaderos_home_main(int argc, char **argv)
{
    struct options o;
    struct ereaderos_geometry geometry;
    struct ereaderos_input input = {.fd = -1};
    struct ereaderos_touch touch;
    struct input_event event;
    char status[96] = "Ready to read.";
    size_t filled = 0;
    unsigned int enabled;
    if (parse_options(argc, argv, &o) < 0) {
        fprintf(stderr, "usage: ereaderos-home [--book FILE] [--library DIR] [--input DEVICE]\n");
        return 2;
    }
    struct sigaction action = {.sa_handler = on_signal};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL) ||
        sigaction(SIGHUP, &action, NULL)) return 125;
    ereaderos_touch_reset(&touch);
    if (open_home(&o, &geometry, &input, &touch, status, &enabled) < 0) {
        perror("ereaderos-home: display or input");
        return 125;
    }
    while (!stop_signal) {
        struct pollfd pfd = {input.fd, POLLIN, 0};
        int ready = ereaderos_poll_input(&pfd, -1, &stop_signal);
        if (ready < 0) { if (errno == EINTR) continue; break; }
        if (!ready || !(pfd.revents & POLLIN)) {
            if (pfd.revents & (POLLERR | POLLNVAL | POLLHUP)) break;
            continue;
        }
        ssize_t count = read(input.fd, (char *)&event + filled, sizeof(event) - filled);
        if (count < 0) { if (errno == EINTR || errno == EAGAIN) continue; break; }
        if (count == 0) break;
        filled += (size_t)count;
        if (filled != sizeof(event)) continue;
        filled = 0;
        int x, y, dropped = touch.dropped;
        int tapped = ereaderos_touch_feed(&touch, &event, &x, &y);
        if (dropped && !touch.dropped) {
            if (ereaderos_input_sync(o.replay, &input, &touch) < 0) break;
            continue;
        }
        if (!tapped) continue;
        int selected = ereaderos_hit_action(&geometry, &input, x, y);
        if (selected == EREADEROS_CONTINUE && o.resolved_book[0] == '\0')
            selected = EREADEROS_BOOKS;
        if (selected < 0) continue;
        char selected_book[PATH_MAX] = "";
        if (selected == EREADEROS_CONTINUE ||
            (selected >= EREADEROS_RECENT1 && selected <= EREADEROS_RECENT3)) {
            const char *path = o.resolved_book;
            if (selected != EREADEROS_CONTINUE) {
                size_t index = (size_t)(selected - EREADEROS_RECENT1) + 1U;
                path = index < o.books.count ? o.books.books[index].path : NULL;
            }
            if (resolve_book_path(&o, path, selected_book) < 0)
                enabled &= ~(1U << (unsigned int)selected);
        }
        if (!(enabled & (1U << (unsigned int)selected))) {
            (void)snprintf(status, sizeof(status), "Action unavailable.");
            if (draw_home(&o, status, enabled) < 0) break;
            continue;
        }
        if (selected == EREADEROS_EXIT) {
            char reply[96];
            (void)ereaderos_request("sleep", reply, sizeof reply);
            continue;
        }
        const char *program = NULL, *argument = NULL;
        if (selected == EREADEROS_CONTINUE ||
            (selected >= EREADEROS_RECENT1 && selected <= EREADEROS_RECENT3)) {
            program = o.reader; argument = selected_book;
        } else if (selected == EREADEROS_BOOKS) { program = o.reader; argument = o.library; }
        else if (selected == EREADEROS_TERMINAL) program = o.terminal;
        else if (selected == EREADEROS_FILES) { program = o.files; argument = o.library; }
        else if (selected == EREADEROS_SETTINGS) program = o.settings;
        if (!program) continue;
        /* The Home frame stays visible until the app draws its first frame. */
        close_home(&input);
        int app = ereaderos_app_run(program, argument);
        if (app == 0 || app == EREADEROS_APP_HOME_EXIT) (void)snprintf(status, sizeof(status), "Ready to read.");
        else if (app == 126 || app == 127) (void)snprintf(status, sizeof(status), "App unavailable.");
        else (void)snprintf(status, sizeof(status), "App exited with code %d.", app);
        if (stop_signal) return 0;
        if (open_home(&o, &geometry, &input, &touch, status, &enabled) < 0) return 125;
    }
    close_home(&input);
    return stop_signal ? 0 : 125;
}
