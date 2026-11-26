#define _GNU_SOURCE
#include "../android/host/pe_images.c"
#include <assert.h>
#include <fcntl.h>

static int64_t archive_length;
static int whole_reads;

void void_log(const char *format, ...) { (void)format; }
char *void_path_to_host(const char *path) { return strdup(path); }
int void_android_asset_open(const char *path, int64_t *offset, int64_t *size)
{
    (void)path;
    *offset = 123;
    *size = archive_length;
    return open("/dev/null", O_RDONLY);
}
uint8_t *void_android_asset_read(const char *path, size_t *size)
{
    (void)path;
    ++whole_reads;
    *size = 2;
    return (uint8_t *)strdup("MZ");
}

int main(void)
{
    size_t size;
    archive_length = (64LL << 20) + 1;
    errno = 0;
    assert(!read_all("/pk-qa-absent-image", &size) && errno == EFBIG && whole_reads == 0);
    archive_length = -1;
    errno = 0;
    assert(!read_all("/pk-qa-absent-image", &size) && errno == EFBIG && whole_reads == 0);
    archive_length = 2;
    uint8_t *bytes = read_all("/pk-qa-absent-image", &size);
    assert(bytes && size == 2 && !memcmp(bytes, "MZ", 2) && whole_reads == 1);
    free(bytes);
    puts("PASS: ZIP PE size limit checked before whole-file allocation; valid image source still reads");
    return 0;
}
