#include "../studio7/studio7.h"

#define MB 1048576ull
#define GB (1024 * MB)
#define SAMPLE_MS 2000
#define TEST_MINUTES(m) ((m) * 30)

static int g_failed;

void ui_status(const char *format, ...) {
    (void)format;
}

void ui_progress(double fraction) {
    (void)fraction;
}

BOOL ui_cancelled(void) {
    return FALSE;
}

static void check(BOOL ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_failed = 1;
}

static int feed_promised(MemoryWatch *w, ULONG64 free, ULONG64 promised, ULONG64 limit, int samples, DWORD *now) {
    int warnings = 0, i;

    for (i = 0; i < samples; i++) {
        MemorySample m = {3 * GB, free, limit - promised, limit};

        warnings += memory_watch_step(w, &m, *now);
        *now += SAMPLE_MS;
    }
    return warnings;
}

static int feed(MemoryWatch *w, ULONG64 free, int samples, DWORD *now) {
    return feed_promised(w, free, 3 * GB, 8 * GB, samples, now);
}

int main(void) {
    MemoryWatch w;
    DWORD now = 1000;

    memory_watch_init(&w, 3 * GB);
    check(w.low == 3 * GB / 10, "3 GB PC: the line is a tenth, 307 MB free");
    memory_watch_init(&w, 1536 * MB);
    check(w.low == 200 * MB, "1.5 GB PC: never under 200 MB");
    memory_watch_init(&w, 16 * GB);
    check(w.low == 512 * MB, "16 GB PC: never over 512 MB");

    memory_watch_init(&w, 3 * GB);
    check(feed_promised(&w, 613 * MB, 4400 * MB, 5124 * MB, TEST_MINUTES(15), &now) == 0,
          "Studio in Test on 3 GB as in the VM run, 613 MB free, 4.4 GB promised: no warning in 15 minutes");
    check(feed(&w, w.low, 10, &now) == 0, "exactly on the line: no warning");
    check(feed(&w, 250 * MB, 2, &now) == 0 && feed(&w, 700 * MB, 1, &now) == 0, "a 4 second dip: no warning");
    check(feed(&w, 250 * MB, 3, &now) == 1, "6 seconds under the line: one warning");
    check(feed(&w, 700 * MB, 20, &now) == 0 && feed(&w, 250 * MB, 3, &now) == 0,
          "40 s of normal memory and low again: no second warning yet");
    check(feed(&w, 150 * MB, TEST_MINUTES(10), &now) == 0, "staying low for 10 minutes: still one warning");
    check(feed(&w, 700 * MB, TEST_MINUTES(10), &now) == 0 && feed(&w, 250 * MB, 3, &now) == 1,
          "10 normal minutes, then low again: it warns again");
    check(feed(&w, 400 * MB, TEST_MINUTES(20), &now) == 0 && feed(&w, 250 * MB, 3, &now) == 0,
          "memory that only climbs back halfway does not count as recovered");

    memory_watch_init(&w, 3 * GB);
    check(feed_promised(&w, 330 * MB, 6 * GB, 8 * GB, 3, &now) == 1,
          "held at Windows' floor, 330 MB free with 6 GB promised on 3 GB (the hog run): warns");
    memory_watch_init(&w, 3 * GB);
    check(feed_promised(&w, GB, 6 * GB, 8 * GB, 30, &now) == 0, "6 GB promised but 1 GB free: no warning");
    check(feed_promised(&w, 400 * MB, 3500 * MB, 8 * GB, 30, &now) == 0,
          "400 MB free with no more promised than RAM can hold: no warning");
    check(feed_promised(&w, GB, 8 * GB - 8 * GB / 50, 8 * GB, 3, &now) == 1,
          "almost nothing left to promise: warns even with 1 GB free");
    memory_watch_init(&w, 3 * GB);
    check(feed_promised(&w, GB, 8 * GB - 8 * GB / 10, 8 * GB, 3, &now) == 0, "a tenth left to promise: no warning");

    memory_watch_init(&w, 3 * GB);
    now = 0xFFFFF000;
    check(feed(&w, 250 * MB, 3, &now) == 1, "low just before the tick count wraps: warns");
    check(feed(&w, 700 * MB, TEST_MINUTES(10), &now) == 0 && feed(&w, 250 * MB, 3, &now) == 1,
          "and warns again 10 minutes later, across the wrap");

    printf(g_failed ? "FAILED\n" : "all passed\n");
    return g_failed;
}
