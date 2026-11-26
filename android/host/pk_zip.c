/* The launcher's stored ZIP is another bounded, read-only file source, like APK assets. */
#define _GNU_SOURCE
#include "pk_zip.h"
#include "../launcher/native/zipmount.h"
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static pthread_once_t once = PTHREAD_ONCE_INIT;
static zm_mount *mount;
static const char *root;
static int archive_fd = -1;

static void initialize(void)
{
    const char *fd = getenv("PORT_MOUNT_FD_GAME");
    root = getenv("PORT_PART_GAME");
    if (!root || !*root || !fd || !*fd) return;
    char *end;
    long value = strtol(fd, &end, 10);
    if (*end || value < 0 || value > 0x7fffffff) return;
    archive_fd = (int)value;
    mount = zm_from_env("GAME");
}

static const char *relative(const char *path)
{
    pthread_once(&once, initialize);
    if (!mount || !path) return NULL;
    size_t n = strlen(root);
    if (strncmp(path, root, n) || (path[n] && path[n] != '/')) return NULL;
    return path + n + (path[n] == '/');
}

int pk_zip_open(const char *path, int64_t *offset, int64_t *size)
{
    const char *name = relative(path);
    const zm_entry *entry = name ? zm_find(mount, name) : NULL;
    if (!entry) return -1;
    char source[2048];
    if (entry->flags & ZM_SIDECAR) {
        if (zm_sidecar_path(mount, entry, source, sizeof source)) return -1;
        *offset = 0;
    } else {
        /* dup shares the seek cursor: Win32 handles need independent open file descriptions. */
        snprintf(source, sizeof source, "/proc/self/fd/%d", archive_fd);
        *offset = (int64_t)entry->offset;
    }
    int fd = open(source, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) *size = (int64_t)entry->size;
    return fd;
}

typedef struct {
    const char *folder;
    size_t length;
    void (*add)(const char *, unsigned char, void *);
    void *opaque;
    int count;
} listing;

static int visit(const zm_entry *entry, void *opaque)
{
    listing *list = opaque;
    const char *name = entry->path;
    size_t n = entry->length;
    if (list->length) {
        if (n <= list->length || strncasecmp(name, list->folder, list->length) || name[list->length] != '/') return 0;
        name += list->length + 1;
        n -= list->length + 1;
    }
    const char *slash = memchr(name, '/', n);
    if (slash) n = (size_t)(slash - name);
    char child[1024];
    if (!n || n >= sizeof child) return 0;
    memcpy(child, name, n);
    child[n] = 0;
    list->add(child, slash ? DT_DIR : DT_REG, list->opaque);
    ++list->count;
    return 0;
}

int pk_zip_list(const char *path, void (*add)(const char *, unsigned char, void *), void *opaque)
{
    const char *name = relative(path);
    if (!name) return 0;
    listing list = { name, strlen(name), add, opaque, 0 };
    zm_list(mount, name, visit, &list);
    return list.count != 0;
}
