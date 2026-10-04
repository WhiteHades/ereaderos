/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#include "ereaderos-runtime.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FILES_PAGE_SIZE 3
#define FILES_SCAN_SIZE (FILES_PAGE_SIZE + 1)
#define FILES_STATUS_SIZE 512
#define FILES_LABEL_SIZE 512

struct options {
    const char *reader;
    const char *session;
    const char *input;
    const char *root;
    int seconds;
    int replay;
};

struct entry {
    char *name;
    int directory;
};

struct browser {
    char root[PATH_MAX];
    char path[PATH_MAX];
    struct entry entries[FILES_PAGE_SIZE];
    size_t count;
    struct entry cursor;
    int cursor_set;
    int scan_backwards;
    int has_previous;
    int has_next;
    unsigned long page;
};

static volatile sig_atomic_t stop_signal;

static void on_signal(int signo)
{
    stop_signal = signo;
}

static void clear_entries(struct entry *entries, size_t count)
{
    size_t index;
    for (index = 0; index < count; ++index) {
        free(entries[index].name);
        entries[index].name = NULL;
    }
}

static int compare_entry(const struct entry *left, const struct entry *right)
{
    if (left->directory != right->directory)
        return left->directory ? -1 : 1;
    return strcmp(left->name, right->name);
}

static int within_root(const char *root, const char *path)
{
    size_t length = strlen(root);
    if (strncmp(root, path, length) != 0)
        return 0;
    if (length == 1 && root[0] == '/')
        return path[0] == '/';
    return path[length] == '\0' || path[length] == '/';
}

static int parse_options(int argc, char **argv, struct options *options)
{
    int index;
    int root_seen = 0;
    memset(options, 0, sizeof(*options));
    options->reader = "/usr/bin/ereaderos-reader";
    options->session = "/usr/bin/ereaderos-session";
    options->input = "/dev/input/event2";
    options->root = "/mnt/us/documents";
    for (index = 1; index < argc; ++index) {
        const char *argument = argv[index];
        const char *value;
        if (!strcmp(argument, "--replay")) {
#ifdef EREADEROS_REPLAY
            if (++index >= argc) return -1;
            options->input = argv[index];
            options->replay = 1;
            continue;
#else
            return -1;
#endif
        }
        if (argument[0] != '-') {
            if (root_seen) return -1;
            options->root = argument;
            root_seen = 1;
            continue;
        }
        if (++index >= argc) return -1;
        value = argv[index];
        if (!strcmp(argument, "--reader")) options->reader = value;
        else if (!strcmp(argument, "--session")) options->session = value;
        else if (!strcmp(argument, "--input")) options->input = value;
        else if (!strcmp(argument, "--seconds")) {
            char *end;
            long seconds;
            errno = 0;
            seconds = strtol(value, &end, 10);
            if (errno || !*value || *end || seconds < 0 || seconds > 86400)
                return -1;
            options->seconds = (int)seconds;
        } else return -1;
    }
    return 0;
}

/* Keep only the lexically nearest four candidates on one side of the cursor. */
static int retain_candidate(struct entry candidates[FILES_SCAN_SIZE],
                            size_t *count, const char *name, int directory,
                            int backwards)
{
    struct entry candidate;
    size_t position;

    candidate.name = (char *)name;
    candidate.directory = directory;
    if (*count == FILES_SCAN_SIZE) {
        int edge = compare_entry(&candidate,
                                 &candidates[backwards ? 0 : *count - 1]);
        if ((backwards && edge <= 0) || (!backwards && edge >= 0))
            return 0;
    }
    candidate.name = strdup(name);
    if (candidate.name == NULL)
        return -1;
    if (*count == FILES_SCAN_SIZE) {
        if (backwards) {
            free(candidates[0].name);
            memmove(candidates, candidates + 1,
                    (FILES_SCAN_SIZE - 1) * sizeof(*candidates));
        } else {
            free(candidates[*count - 1].name);
        }
        --*count;
    }
    for (position = 0; position < *count; ++position) {
        if (compare_entry(&candidate, &candidates[position]) < 0)
            break;
    }
    if (*count > position)
        memmove(candidates + position + 1, candidates + position,
                (*count - position) * sizeof(*candidates));
    candidates[position] = candidate;
    ++*count;
    return 0;
}

static int scan_directory(const struct browser *browser,
                          struct entry candidates[FILES_SCAN_SIZE],
                          size_t *count)
{
    DIR *directory;
    struct dirent *item;
    int directory_fd, backwards = browser->scan_backwards;
    int saved_error = 0;

    directory = opendir(browser->path);
    if (directory == NULL)
        return -errno;
    directory_fd = dirfd(directory);
    errno = 0;
    while ((item = readdir(directory)) != NULL) {
        struct stat status;
        struct entry candidate;
        int is_directory, relation;
        if (item->d_name[0] == '.' || !strcmp(item->d_name, ".") ||
            !strcmp(item->d_name, "..")) {
            errno = 0;
            continue;
        }
        if (fstatat(directory_fd, item->d_name, &status,
                    AT_SYMLINK_NOFOLLOW) < 0) {
            errno = 0;
            continue;
        }
        if (S_ISDIR(status.st_mode)) is_directory = 1;
        else if (S_ISREG(status.st_mode)) is_directory = 0;
        else {
            errno = 0;
            continue;
        }
        candidate.name = item->d_name;
        candidate.directory = is_directory;
        if (browser->cursor_set) {
            relation = compare_entry(&candidate, &browser->cursor);
            if ((!backwards && relation <= 0) || (backwards && relation >= 0)) {
                errno = 0;
                continue;
            }
        }
        if (retain_candidate(candidates, count, item->d_name, is_directory,
                            backwards) < 0) {
            saved_error = errno ? errno : ENOMEM;
            break;
        }
        errno = 0;
    }
    if (saved_error == 0 && errno != 0)
        saved_error = errno;
    if (closedir(directory) < 0 && saved_error == 0)
        saved_error = errno;
    return saved_error == 0 ? 0 : -saved_error;
}

static int copy_key(struct entry *target, const struct entry *source)
{
    char *name = strdup(source->name);
    if (name == NULL)
        return -1;
    free(target->name);
    target->name = name;
    target->directory = source->directory;
    return 0;
}

static int refresh_page(struct browser *browser, char *status, size_t status_size)
{
    struct entry candidates[FILES_SCAN_SIZE] = {{0}};
    size_t count = 0, first = 0, visible, index;
    int result = scan_directory(browser, candidates, &count);

    clear_entries(browser->entries, browser->count);
    browser->count = 0;
    if (result < 0) {
        browser->has_previous = browser->cursor_set && !browser->scan_backwards;
        browser->has_next = browser->cursor_set && browser->scan_backwards;
        (void)snprintf(status, status_size, "Cannot read folder (%s)",
                       strerror(-result));
        clear_entries(candidates, count);
        return 0;
    }
    if (browser->scan_backwards && count > FILES_PAGE_SIZE)
        first = count - FILES_PAGE_SIZE;
    visible = count - first;
    if (visible > FILES_PAGE_SIZE)
        visible = FILES_PAGE_SIZE;
    for (index = 0; index < visible; ++index) {
        if (copy_key(&browser->entries[index], &candidates[first + index]) < 0) {
            browser->count = index;
            clear_entries(candidates, count);
            (void)snprintf(status, status_size, "Cannot read folder (memory)");
            return 0;
        }
        ++browser->count;
    }
    browser->has_previous = browser->scan_backwards
        ? count > FILES_PAGE_SIZE : browser->cursor_set;
    browser->has_next = browser->scan_backwards
        ? browser->cursor_set && count > 0 : count > FILES_PAGE_SIZE;
    if (within_root(browser->root, browser->path)) {
        const char *relative = browser->path + strlen(browser->root);
        if (*relative == '\0') relative = "/";
        (void)snprintf(status, status_size, "Page %lu | %s",
                       browser->page, relative);
    } else {
        (void)snprintf(status, status_size, "Page %lu", browser->page);
    }
    clear_entries(candidates, count);
    return 0;
}

static void make_labels(const struct browser *browser, char labels[6][FILES_LABEL_SIZE],
                        const char **view)
{
    size_t index;
    for (index = 0; index < 6; ++index) {
        labels[index][0] = '\0';
        view[index] = labels[index];
    }
    for (index = 0; index < browser->count && index < FILES_PAGE_SIZE; ++index) {
        (void)snprintf(labels[index], FILES_LABEL_SIZE, "%s%s",
                       browser->entries[index].name,
                       browser->entries[index].directory ? "/" : "");
    }
    (void)snprintf(labels[3], FILES_LABEL_SIZE, "%s",
                   browser->has_previous ? "Previous page" : "");
    (void)snprintf(labels[4], FILES_LABEL_SIZE, "%s",
                   browser->has_next ? "Next page" : "");
    (void)snprintf(labels[5], FILES_LABEL_SIZE, "%s",
                   strcmp(browser->path, browser->root) == 0
                       ? "Return home" : "Up one folder");
}

static unsigned int enabled_actions(const struct browser *browser)
{
    unsigned int mask = 1U << 5;
    size_t index;
    for (index = 0; index < browser->count && index < FILES_PAGE_SIZE; ++index)
        mask |= 1U << index;
    if (browser->has_previous) mask |= 1U << 3;
    if (browser->has_next) mask |= 1U << 4;
    return mask;
}

static int build_path(char output[PATH_MAX], const char *directory,
                      const char *basename)
{
    int length = snprintf(output, PATH_MAX, "%s%s%s", directory,
                          strcmp(directory, "/") == 0 ? "" : "/", basename);
    if (length < 0 || length >= PATH_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

static int enter_directory(struct browser *browser, const char *name)
{
    char candidate[PATH_MAX];
    char resolved[PATH_MAX];
    struct stat status;
    if (build_path(candidate, browser->path, name) < 0)
        return -1;
    if (fstatat(AT_FDCWD, candidate, &status, AT_SYMLINK_NOFOLLOW) < 0)
        return -1;
    if (!S_ISDIR(status.st_mode)) {
        errno = ENOTDIR;
        return -1;
    }
    if (realpath(candidate, resolved) == NULL)
        return -1;
    if (!within_root(browser->root, resolved)) {
        errno = EXDEV;
        return -1;
    }
    if (snprintf(browser->path, sizeof(browser->path), "%s", resolved) >=
        (int)sizeof(browser->path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    clear_entries(browser->entries, browser->count);
    browser->count = 0;
    free(browser->cursor.name);
    browser->cursor.name = NULL;
    browser->cursor_set = 0;
    browser->scan_backwards = 0;
    browser->has_previous = 0;
    browser->has_next = 0;
    browser->page = 1;
    return 0;
}

static int go_up(struct browser *browser)
{
    char parent[PATH_MAX];
    char *slash;
    struct stat status;
    if (strcmp(browser->path, browser->root) == 0)
        return 1;
    if (snprintf(parent, sizeof(parent), "%s", browser->path) >=
        (int)sizeof(parent)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    slash = strrchr(parent, '/');
    if (slash == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (slash == parent) slash[1] = '\0';
    else *slash = '\0';
    if (!within_root(browser->root, parent) || stat(parent, &status) < 0 ||
        !S_ISDIR(status.st_mode)) {
        (void)snprintf(parent, sizeof(parent), "%s", browser->root);
    }
    if (snprintf(browser->path, sizeof(browser->path), "%s", parent) >=
        (int)sizeof(browser->path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    clear_entries(browser->entries, browser->count);
    browser->count = 0;
    free(browser->cursor.name);
    browser->cursor.name = NULL;
    browser->cursor_set = 0;
    browser->scan_backwards = 0;
    browser->has_previous = 0;
    browser->has_next = 0;
    browser->page = 1;
    return 0;
}

static int launch_entry(const struct options *options, struct browser *browser,
                        size_t index, struct ereaderos_input *input,
                        int *display_open, struct ereaderos_geometry *geometry,
                        double deadline, char *status, size_t status_size)
{
    char path[PATH_MAX];
    struct stat file_status;
    int result = 0, app_status, cleanup_confirmed = 0;
    const char *labels[6];
    char label_text[6][FILES_LABEL_SIZE];
    if (index >= browser->count)
        return 0;
    if (browser->entries[index].directory) {
        if (enter_directory(browser, browser->entries[index].name) < 0) {
            (void)snprintf(status, status_size, "Folder unavailable (%s)",
                           strerror(errno));
            return 2;
        }
        return 0;
    }
    if (fstatat(AT_FDCWD, browser->path, &file_status, AT_SYMLINK_NOFOLLOW) < 0) {
        (void)snprintf(status, status_size, "Folder unavailable (%s)",
                       strerror(errno));
        return 2;
    }
    if (!S_ISDIR(file_status.st_mode)) {
        (void)snprintf(status, status_size, "Folder unavailable (%s)",
                       strerror(ENOTDIR));
        return 2;
    }
    if (build_path(path, browser->path, browser->entries[index].name) < 0) {
        (void)snprintf(status, status_size, "File unavailable (%s)", strerror(errno));
        return 2;
    }
    if (fstatat(AT_FDCWD, path, &file_status, AT_SYMLINK_NOFOLLOW) < 0) {
        (void)snprintf(status, status_size, "File unavailable (%s)",
                       strerror(errno));
        return 2;
    }
    if (!S_ISREG(file_status.st_mode)) {
        (void)snprintf(status, status_size, "File unavailable (%s)",
                       strerror(EINVAL));
        return 2;
    }
    make_labels(browser, label_text, labels);
    if (ereaderos_display_draw_menu("Files", labels, "Opening book...",
                                    enabled_actions(browser)) < 0)
        return -1;
    if (ereaderos_input_close(input) < 0)
        return -1;
    if (ereaderos_display_close() < 0) {
        *display_open = 0;
        return -1;
    }
    *display_open = 0;
    app_status = ereaderos_run_app(options->session, options->reader, path,
                                   deadline, &stop_signal, &result,
                                   &cleanup_confirmed);
    if (!cleanup_confirmed)
        return -1;
    if (result != 0 || stop_signal)
        return -2;
    if (app_status == 0)
        (void)snprintf(status, status_size, "Returned from reader");
    else if (app_status == 126 || app_status == 127)
        (void)snprintf(status, status_size, "Reader unavailable");
    else
        (void)snprintf(status, status_size, "Reader exited with code %d", app_status);
    (void)geometry;
    return 1;
}

int main(int argc, char **argv)
{
    struct options options;
    struct browser browser;
    struct ereaderos_input input = {.fd = -1};
    struct ereaderos_touch touch;
    struct ereaderos_geometry geometry;
    struct input_event event;
    struct sigaction action;
    struct sigaction child_action;
    char status[FILES_STATUS_SIZE] = "Choose a folder or book.";
    char returned_status[FILES_STATUS_SIZE] = "";
    double deadline = 0;
    size_t filled = 0;
    int result = 0, display_open = 0, show_return_status = 0;

    if (parse_options(argc, argv, &options) < 0) {
        fprintf(stderr, "usage: ereaderos-files [--reader PROGRAM] [--session PROGRAM] [--input DEVICE] [--seconds N] [--replay FIFO] [ROOT]\n");
        return 2;
    }
    memset(&browser, 0, sizeof(browser));
    if (realpath(options.root, browser.root) == NULL) {
        perror("ereaderos-files: root path");
        return 2;
    }
    {
        struct stat root_status;
        if (stat(browser.root, &root_status) < 0 || !S_ISDIR(root_status.st_mode)) {
            fprintf(stderr, "ereaderos-files: root is not a directory\n");
            return 2;
        }
    }
    (void)snprintf(browser.path, sizeof(browser.path), "%s", browser.root);
    browser.page = 1;
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    memset(&child_action, 0, sizeof(child_action));
    child_action.sa_handler = SIG_DFL;
    sigemptyset(&child_action.sa_mask);
    if (sigaction(SIGCHLD, &child_action, NULL) < 0) {
        perror("ereaderos-files: SIGCHLD setup");
        return 125;
    }
    if (sigaction(SIGINT, &action, NULL) < 0 ||
        sigaction(SIGTERM, &action, NULL) < 0 ||
        sigaction(SIGHUP, &action, NULL) < 0) {
        perror("ereaderos-files: signal setup");
        return 125;
    }
    if (options.seconds > 0) {
        deadline = ereaderos_now();
        if (deadline < 0) return 125;
        deadline += options.seconds;
    }
    ereaderos_touch_reset(&touch);

reopen:
    if (stop_signal) {
        result = 128 + stop_signal;
        goto done;
    }
    if (deadline > 0) {
        double current = ereaderos_now();
        if (current < 0) {
            result = 125;
            goto done;
        }
        if (current >= deadline) {
            result = 124;
            goto done;
        }
    }
    if (ereaderos_display_open(&geometry) < 0) {
        result = 125;
        goto done;
    }
    display_open = 1;
    if (ereaderos_input_open(options.input, options.replay, &input, &touch) < 0) {
        perror("ereaderos-files: input open or state query");
        result = 125;
        goto done;
    }
    (void)refresh_page(&browser, status, sizeof(status));
    if (show_return_status) {
        (void)snprintf(status, sizeof(status), "%s", returned_status);
        show_return_status = 0;
    }
    {
        char labels[6][FILES_LABEL_SIZE];
        const char *view[6];
        make_labels(&browser, labels, view);
        if (ereaderos_display_draw_menu("Files", view, status,
                                        enabled_actions(&browser)) < 0) {
            result = 125;
            goto done;
        }
    }
    filled = 0;
    while (!stop_signal) {
        struct pollfd descriptor = {input.fd, POLLIN, 0};
        int timeout = -1, ready, x, y, selected;
        ssize_t amount;
        char action_status[FILES_STATUS_SIZE] = "";
        if (deadline > 0) {
            double current = ereaderos_now();
            double remaining;
            if (current < 0) { result = 125; break; }
            remaining = deadline - current;
            if (remaining <= 0) { result = 124; break; }
            timeout = remaining > INT_MAX / 1000.0
                ? INT_MAX : (int)(remaining * 1000.0) + 1;
        }
        ready = poll(&descriptor, 1, timeout);
        if (ready < 0) {
            if (errno == EINTR) continue;
            result = 125;
            break;
        }
        if (ready == 0) continue;
        if (descriptor.revents & (POLLERR | POLLNVAL)) { result = 125; break; }
        amount = read(input.fd, (char *)&event + filled, sizeof(event) - filled);
        if (amount < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            result = 125;
            break;
        }
        if (amount == 0) { result = 125; break; }
        filled += (size_t)amount;
        if (filled != sizeof(event)) continue;
        filled = 0;
        {
            int dropped = touch.dropped;
            int tapped = ereaderos_touch_feed(&touch, &event, &x, &y);
            if (dropped && !touch.dropped) {
                if (ereaderos_input_sync(options.replay, &input, &touch) < 0) {
                    result = 125;
                    break;
                }
                continue;
            }
            if (!tapped) continue;
        }
        selected = ereaderos_hit_action(&geometry, &input, x, y);
        if (stop_signal) break;
        if (selected < 0 || selected >= 6) continue;
        if (selected < FILES_PAGE_SIZE) {
            int opened = launch_entry(&options, &browser, (size_t)selected,
                                     &input, &display_open, &geometry, deadline,
                                     status, sizeof(status));
            if (opened < 0) {
                if (opened == -2) {
                    result = stop_signal ? 128 + stop_signal : 124;
                    goto done;
                }
                result = 125;
                goto done;
            }
            if (opened == 1) {
                (void)snprintf(returned_status, sizeof(returned_status), "%s", status);
                show_return_status = 1;
                goto reopen;
            }
            if (opened == 2)
                (void)snprintf(action_status, sizeof(action_status), "%s", status);
        } else if (selected == 3 && browser.has_previous) {
            if (browser.count > 0) {
                if (copy_key(&browser.cursor, &browser.entries[0]) < 0) {
                    result = 125;
                    break;
                }
                browser.cursor_set = 1;
            }
            browser.scan_backwards = 1;
            if (browser.page > 1) --browser.page;
        } else if (selected == 4 && browser.has_next) {
            if (browser.count == 0) continue;
            if (copy_key(&browser.cursor, &browser.entries[browser.count - 1]) < 0) {
                result = 125;
                break;
            }
            browser.cursor_set = 1;
            browser.scan_backwards = 0;
            ++browser.page;
        } else if (selected == 5) {
            int up = go_up(&browser);
            if (up == 1) goto done;
            if (up < 0)
                (void)snprintf(action_status, sizeof(action_status),
                               "Cannot go up (%s)", strerror(errno));
        }
        (void)refresh_page(&browser, status, sizeof(status));
        if (action_status[0] != '\0')
            (void)snprintf(status, sizeof(status), "%s", action_status);
        {
            char labels[6][FILES_LABEL_SIZE];
            const char *view[6];
            make_labels(&browser, labels, view);
            if (ereaderos_display_draw_menu("Files", view, status,
                                            enabled_actions(&browser)) < 0) {
                result = 125;
                break;
            }
        }
    }
    if (stop_signal && result == 0)
        result = 128 + stop_signal;
done:
    clear_entries(browser.entries, browser.count);
    free(browser.cursor.name);
    if (ereaderos_input_close(&input) < 0) result = 125;
    if (display_open && ereaderos_display_close() < 0) result = 125;
    return result;
}
