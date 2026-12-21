#ifndef PK_COPY_UP_H
#define PK_COPY_UP_H
#include <errno.h>
#include <stdint.h>
#include <unistd.h>

/* Bounded sources include the launcher's ZIP/APK regions. Never copy their trailing bytes. */
static int pk_copy_up_bytes(int source, int destination, int64_t offset, uint64_t length)
{
    unsigned char buffer[65536];
    while (length) {
        size_t want = length < sizeof buffer ? (size_t)length : sizeof buffer;
        ssize_t n = pread(source, buffer, want, (off_t)offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { if (!n) errno = EIO; return -1; }
        size_t at = 0;
        while (at < (size_t)n) {
            ssize_t written = write(destination, buffer + at, (size_t)n - at);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) { if (!written) errno = EIO; return -1; }
            at += (size_t)written;
        }
        offset += n;
        length -= (uint64_t)n;
    }
    return 0;
}
#endif
