/* Run with the real launcher-created index: checks the adapter, not a second ZIP parser. */
#define _GNU_SOURCE
#include "../android/host/pk_zip.h"
#include <assert.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int bins, data, files;
static void entry(const char *name, unsigned char kind, void *unused)
{
    (void)unused;
    assert(!strchr(name, '/'));
    if (!strcasecmp(name, "Bin") && kind == DT_DIR) ++bins;
    if (!strcasecmp(name, "Data") && kind == DT_DIR) ++data;
    if (!strcasecmp(name, "Engine.dll") && kind == DT_REG) ++files;
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    int archive = open(argv[1], O_RDONLY);
    assert(archive >= 0);
    char fd_text[32];
    snprintf(fd_text, sizeof fd_text, "%d", archive);
    assert(!setenv("PORT_PART_GAME", "/virtual/game", 1));
    assert(!setenv("PORT_MOUNT_GAME", argv[2], 1));
    assert(!setenv("PORT_MOUNT_FD_GAME", fd_text, 1));
    assert(pk_zip_list("/virtual/game", entry, NULL) && bins && data);
    assert(pk_zip_list("/virtual/game/bIN", entry, NULL) && files == 1);
    assert(!pk_zip_list("/virtual/game-missing", entry, NULL));
    int64_t offset, size, offset2, size2;
    int a = pk_zip_open("/virtual/game/bin/engine.DLL", &offset, &size);
    int b = pk_zip_open("/virtual/game/BIN/ENGINE.dll", &offset2, &size2);
    assert(a >= 0 && b >= 0 && offset == offset2 && size == 4440064 && size2 == size);
    assert(lseek(a, offset, SEEK_SET) == offset);
    assert(lseek(b, offset + 128, SEEK_SET) == offset + 128);
    assert(lseek(a, 0, SEEK_CUR) == offset);
    char magic[2];
    assert(read(a, magic, 2) == 2 && !memcmp(magic, "MZ", 2));
    assert(pk_zip_open("/virtual/game/missing", &offset, &size) < 0);
    assert(pk_zip_open("/virtual/game/../other", &offset, &size) < 0);
    close(a); close(b); close(archive);
    puts("PASS: ZIP lookup, directory enumeration, independent seek cursors, PE bytes, missing paths");
    return 0;
}
