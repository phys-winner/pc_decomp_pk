/* native/replacements/renderer_failure.h on the PC: the record it writes (read back here and, by
   tests/test_renderer_failure.py, by the Java side), the cached environment, the one-line reason and the
   error path. Usage: renderer_failure_test FOLDER */
#include "../native/replacements/renderer_failure.h"
#include <stdio.h>
#include <string.h>

/* Not assert(): zig cc defines NDEBUG at -O1. */
#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); exit(1); } } while (0)

#ifdef _WIN32
#define setenv(name, value, overwrite) _putenv_s(name, value)
#endif

static char path_a[1024], path_b[1024], path_c[1024], path_d[1024];

static size_t slurp(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "rb");
    CHECK(f);
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = 0;
    return n;
}

/* The value of "key=" in a record, up to its newline. */
static const char *field(const char *record, const char *key, char *out, size_t cap)
{
    char needle[64];
    snprintf(needle, sizeof needle, "\n%s=", key);
    const char *at = strstr(record, needle);
    if (!at) return NULL;
    at += strlen(needle);
    size_t n = 0;
    while (at[n] && at[n] != '\n' && n + 1 < cap) { out[n] = at[n]; ++n; }
    out[n] = 0;
    return out;
}

static int valid_utf8(const unsigned char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        size_t need = s[i] < 0x80 ? 1 : s[i] >= 0xF0 ? 4 : s[i] >= 0xE0 ? 3 : s[i] >= 0xC0 ? 2 : 0;
        if (!need || i + need > n) return 0;
        for (size_t k = 1; k < need; ++k) if ((s[i + k] & 0xC0) != 0x80) return 0;
        i += need;
    }
    return 1;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    snprintf(path_a, sizeof path_a, "%s/native-a.txt", argv[1]);
    snprintf(path_b, sizeof path_b, "%s/native-b.txt", argv[1]);
    snprintf(path_c, sizeof path_c, "%s/native-start.txt", argv[1]);
    snprintf(path_d, sizeof path_d, "%s/native-lost.txt", argv[1]);
    char record[4096], value[1024];

    /* Without the launcher's environment nothing is written and errno is kept. */
    errno = EAGAIN;
    CHECK(port_renderer_failed("no path", 0) == -ENOENT && errno == EAGAIN);

    /* Before port_renderer_failure_init: read from the environment (a normal thread). */
    setenv("PORT_RENDERER_FAILURE", path_a, 1);
    setenv("PORT_RENDERER", "vulkan-turnip", 1);
    errno = EINTR;
    CHECK(port_renderer_failed("vkCreateDevice: VK_ERROR_INITIALIZATION_FAILED (-3)", 0) == 0 && errno == EINTR);
    slurp(path_a, record, sizeof record);
    CHECK(strncmp(record, "port-renderer-failure 1\npid=", 28) == 0);
    CHECK(strcmp(field(record, "kind", value, sizeof value), "start") == 0);
    CHECK(strcmp(field(record, "renderer", value, sizeof value), "vulkan-turnip") == 0);
    CHECK(strcmp(field(record, "since_present_ms", value, sizeof value), "-1") == 0);
    CHECK(strcmp(field(record, "reason", value, sizeof value), "vkCreateDevice: VK_ERROR_INITIALIZATION_FAILED (-3)") == 0);
    CHECK(atoll(field(record, "time_ms", value, sizeof value)) > 1700000000000LL);
    CHECK(atoll(field(record, "pid", value, sizeof value)) == (long long)getpid());
    CHECK(record[strlen(record) - 1] == '\n');

    /* After init the environment is not read again: the path and the renderer stay. */
    port_renderer_failure_init();
    setenv("PORT_RENDERER_FAILURE", path_b, 1);
    setenv("PORT_RENDERER", "gles", 1);
    port_renderer_presented();
    char reason[2000];
    size_t n = 0;
    const char *head = "line one\nline two\tTAB\x7f end ";
    while (*head) reason[n++] = *head++;
    while (n < PORT_RENDERER_FAILURE_REASON_MAX - 1) reason[n++] = 'x';
    /* "ж" (D0 B6) straddles the 480-byte limit: it is dropped, not cut. */
    reason[n++] = (char)0xD0;
    reason[n++] = (char)0xB6;
    reason[n++] = 'y';
    reason[n] = 0;
    CHECK(port_renderer_failed(reason, 1) == 0);
    FILE *b = fopen(path_b, "rb");
    CHECK(!b && "the path was taken at init");
    slurp(path_a, record, sizeof record);
    CHECK(strcmp(field(record, "kind", value, sizeof value), "lost") == 0);
    CHECK(strcmp(field(record, "renderer", value, sizeof value), "vulkan-turnip") == 0);
    long long since = atoll(field(record, "since_present_ms", value, sizeof value));
    CHECK(since >= 0 && since < 60000);
    field(record, "reason", value, sizeof value);
    CHECK(strncmp(value, "line one line two TAB  end ", 27) == 0);
    CHECK(strlen(value) == PORT_RENDERER_FAILURE_REASON_MAX - 1 && valid_utf8((const unsigned char *)value, strlen(value)));
    for (const char *p = value; *p; ++p) CHECK((unsigned char)*p >= 0x20 && *p != 0x7f);

    /* Two records for the Java side: it must parse them and write the same bytes. */
    port_renderer_failure_copy(port_renderer_failure_global.path, sizeof port_renderer_failure_global.path, path_c);
    port_renderer_failure_copy(port_renderer_failure_global.renderer, sizeof port_renderer_failure_global.renderer, "vulkan");
    port_renderer_failure_global.presented_ns = 0;
    CHECK(port_renderer_failed("eglCreateContext: EGL_BAD_MATCH (0x3009) on Mali-G615 «r47»", 0) == 0);
    port_renderer_presented();
    port_renderer_failure_copy(port_renderer_failure_global.path, sizeof port_renderer_failure_global.path, path_d);
    port_renderer_failure_copy(port_renderer_failure_global.renderer, sizeof port_renderer_failure_global.renderer, "native_turnip");
    CHECK(port_renderer_failed("vkQueueSubmit: VK_ERROR_DEVICE_LOST (-4)\tframe 12", 1) == 0);

    /* An unwritable path: an error code, errno kept. */
    port_renderer_failure_copy(port_renderer_failure_global.path, sizeof port_renderer_failure_global.path, "");
    CHECK(port_renderer_failed("x", 1) == -ENOENT);
    snprintf(value, sizeof value, "%s/missing-folder/record.txt", argv[1]);
    port_renderer_failure_copy(port_renderer_failure_global.path, sizeof port_renderer_failure_global.path, value);
    errno = 0;
    CHECK(port_renderer_failed("x", 1) < 0 && errno == 0);
    puts("PASS renderer_failure.h: record fields, cached environment, one-line UTF-8-safe reason, errors without touching errno");
    return 0;
}
