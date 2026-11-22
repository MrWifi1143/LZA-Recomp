// lasrecomp.log across starts (runtime/platform.h: plat_log_carry_over, called by platform/*.c's plat_init).
//
// A new start moves the last run's log aside to lasrecomp-prev.log and writes a new lasrecomp.log. A player who starts
// the game again before sending the log - to look for the file, to check something - used to send a log of the
// launcher alone, with the run they meant in lasrecomp-prev.log (a GTX 1060 report, 2026-11-22: twice). So the new log
// starts with the end of the last one (up to LOG_CARRY bytes, from a line start) and a line that marks the new start;
// all of the last run stays in lasrecomp-prev.log.
#include <stdio.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <io.h>
#define log_write(fd, p, n) _write(fd, p, (unsigned)(n))
#define log_end(fd) _lseeki64(fd, 0, SEEK_END)
#else
#include <unistd.h>
#define log_write(fd, p, n) write(fd, p, n)
#define log_end(fd) lseek(fd, 0, SEEK_END)
#endif

#include "platform.h"

#define LOG_CARRY (2ll << 20)  // (a play session logs ~0.5-1 MB; the file stays well under Discord's 10 MB)

long long plat_log_carry_over(int fd, const char *prev_path) {
    FILE *f = fopen(prev_path, "rb");
    bool any = false;
    if (f) {
        static char buf[65536];
        long long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
        if (size > 0) {
            long long from = size > LOG_CARRY ? size - LOG_CARRY : 0;
            fseek(f, (long)from, SEEK_SET);
            bool skip = from > 0, last_nl = true;  // (cut in the middle of a line: from the next one)
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
                char *p = buf;
                if (skip) {
                    char *nl = memchr(buf, '\n', n);
                    if (!nl) continue;
                    skip = false;
                    p = nl + 1;
                    n -= (size_t)(p - buf);
                }
                if (!n) continue;
                if (log_write(fd, p, n) != (long long)n) break;
                any = true;
                last_nl = p[n - 1] == '\n';
            }
            if (any && !last_nl) log_write(fd, "\n", 1);
        }
        fclose(f);
    }
    if (any) {
        char line[256];
        time_t now = time(NULL);
        struct tm tm;
#ifdef _WIN32
        localtime_s(&tm, &now);
#else
        localtime_r(&now, &tm);
#endif
        int k = snprintf(line, sizeof line,
                         "==== started again %04d-%02d-%02d %02d:%02d:%02d - above: the end of the last run's log (all of it: "
                         "lasrecomp-prev.log) ====\n",
                         tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
        log_write(fd, line, k);
    }
    long long end = log_end(fd);
    return end > 0 ? end : 0;
}
