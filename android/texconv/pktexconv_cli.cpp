/* adb-shell front end of the texture converter (pktexconv.h), for tests:
 *   pktexconv scan GAME [CACHE]
 *   pktexconv convert GAME CACHE etc2|astc [THREADS [dxt1,dxt3,dxt5]]   (those formats only: a selective
 *                                                                       conversion extending a cache of the same format)
 *   pktexconv remove CACHE
 * Prints the progress every two seconds; exit status 0 done, 1 cancelled, 2 failed. */
#include "pktexconv.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s scan GAME [CACHE] | convert GAME CACHE etc2|astc [THREADS] | remove CACHE\n", argv[0]);
        return 2;
    }
    const char *command = argv[1];
    pktex_progress p;
    if (!strcmp(command, "scan")) {
        pktex_status s;
        auto started = std::chrono::steady_clock::now();
        if (pktex_scan(argv[2], argc > 3 ? argv[3] : nullptr, nullptr, -1, &s)) {
            pktex_get_progress(&p);
            fprintf(stderr, "scan failed: %s\n", p.message);
            return 2;
        }
        double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        printf("archives %lld (unreadable %lld), DXT textures %lld (%.1f MB), formats mask %X, other DDS %lld; "
               "cache format %d, %lld textures, %.1f MB, covers mask %X%s; %.2f s\n",
               static_cast<long long>(s.archives), static_cast<long long>(s.unreadable), static_cast<long long>(s.textures),
               s.bytes / 1e6, s.source_formats, static_cast<long long>(s.other), s.converted_format,
               static_cast<long long>(s.converted_textures), s.converted_bytes / 1e6, s.converted_formats, s.stale ? " (stale)" : "",
               seconds);
        return 0;
    }
    if (!strcmp(command, "remove")) return pktex_remove(argv[2]) ? 2 : 0;
    if (strcmp(command, "convert") || argc < 5) {
        fprintf(stderr, "unknown command\n");
        return 2;
    }
    int format = !strcmp(argv[4], "astc") ? 2 : 1;
    int threads = argc > 5 ? atoi(argv[5]) : 0;
    unsigned sources = 0;      /* bit PKTC_SRC_*: DXT1 2, DXT3 8, DXT5 32 */
    if (argc > 6) {
        if (strstr(argv[6], "dxt1")) sources |= 2u;
        if (strstr(argv[6], "dxt3")) sources |= 8u;
        if (strstr(argv[6], "dxt5")) sources |= 32u;
        if (!sources) { fprintf(stderr, "unknown source formats %s\n", argv[6]); return 2; }
    }
    int result = 0;
    std::atomic<bool> finished{false};
    auto started = std::chrono::steady_clock::now();
    std::thread worker([&]() { result = pktex_convert_sources(argv[2], argv[3], format, threads, sources, nullptr, -1); finished = true; });
    while (!finished) {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        pktex_get_progress(&p);
        double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        printf("%6.0f s  textures %lld/%lld  bytes %.0f/%.0f MB\n", seconds, static_cast<long long>(p.done),
               static_cast<long long>(p.total), p.bytes_done / 1e6, p.bytes_total / 1e6);
        fflush(stdout);
    }
    worker.join();
    pktex_get_progress(&p);
    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (result < 0) fprintf(stderr, "failed: %s\n", p.message);
    else printf("%s in %.0f s, %lld textures\n", result ? "cancelled" : "done", seconds, static_cast<long long>(p.done));
    return result < 0 ? 2 : result;
}
