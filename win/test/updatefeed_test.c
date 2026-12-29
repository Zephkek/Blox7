#include "../update/update.c"

#include <stdarg.h>

static int g_failed;

void text_format(char *out, size_t room, const char *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(out, room, format, args);
    va_end(args);
}

void wide_format(WCHAR *out, size_t room, const WCHAR *format, ...) {
    va_list args;
    va_start(args, format);
    _vsnwprintf(out, room, format, args);
    va_end(args);
}

BOOL http_get(const char *url, HttpSink sink, void *context, ULONG64 resume_from, HttpResult *result) {
    (void)url, (void)sink, (void)context, (void)resume_from, (void)result;
    return FALSE;
}

BOOL ui_cancelled(void) { return TRUE; }

#define A64 "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define B64 "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
#define FILES "https://github.com/Zephkek/Blox7/releases/download/v0.9/"

static const char kCompact[] =
    "{\"url\":\"x\",\"tag_name\":\"v0.9\",\"name\":\"Blox7 0.9 and Studio7 0.5\",\"assets\":["
    "{\"url\":\"x\",\"name\":\"Blox7.exe\",\"label\":\"\",\"uploader\":{\"login\":\"Zephkek\",\"id\":7},\"size\":20666880,"
    "\"digest\":\"sha256:" A64 "\",\"download_count\":1,\"created_at\":\"2026-12-29T12:09:11Z\","
    "\"updated_at\":\"2026-12-29T12:09:22Z\",\"browser_download_url\":\"" FILES "Blox7.exe\"},"
    "{\"url\":\"x\",\"name\":\"Studio7.exe\",\"label\":null,\"uploader\":{\"login\":\"Zephkek\",\"id\":7},\"size\":2370048,"
    "\"digest\":\"sha256:" B64 "\",\"download_count\":1,\"created_at\":\"2026-12-23T01:26:12Z\","
    "\"updated_at\":\"2026-12-23T01:26:15Z\",\"browser_download_url\":\"" FILES "Studio7.exe\"}],"
    "\"body\":\"say \\\"name\\\": \\\"Blox7.exe\\\"\"}";

static void spaced(const char *json, char *out) {
    BOOL text = FALSE;

    for (; *json; json++) {
        *out++ = *json;
        if (*json == '\\') {
            *out++ = *++json;
            continue;
        }
        if (*json == '"') text = !text;
        if (text) continue;
        if (*json == ':') *out++ = ' ';
        if (*json == ',' || *json == '{' || *json == '[') out += sprintf(out, "\r\n      ");
    }
    *out = 0;
}

static void expect(BOOL good, const char *what) {
    printf("%s: %s\n", good ? "ok" : "FAIL", what);
    if (!good) g_failed = 1;
}

static void both_entries(const char *json, const char *form) {
    UpdateInfo blox, studio, other;
    SYSTEMTIME when;
    char what[96];

    sprintf(what, "%s: Blox7.exe", form);
    expect(read_feed(json, "Blox7.exe", &blox) && !strcmp(blox.tag, "v0.9") && !strcmp(blox.digest, A64) &&
               blox.size == 20666880 && !strcmp(blox.url, FILES "Blox7.exe") && FileTimeToSystemTime(&blox.uploaded, &when) &&
               when.wDay == 29 && when.wHour == 12 && when.wSecond == 22,
           what);
    sprintf(what, "%s: Studio7.exe", form);
    expect(read_feed(json, "Studio7.exe", &studio) && !strcmp(studio.digest, B64) && studio.size == 2370048 &&
               !strcmp(studio.url, FILES "Studio7.exe"),
           what);
    sprintf(what, "%s: a file that isn't there", form);
    expect(!read_feed(json, "Other.exe", &other), what);
}

static BOOL without(const char *part, const char *instead) {
    static char json[sizeof(kCompact) + 64];
    const char *at = strstr(kCompact, part);
    UpdateInfo info;

    sprintf(json, "%.*s%s%s", (int)(at - kCompact), kCompact, instead, at + strlen(part));
    return read_feed(json, "Blox7.exe", &info);
}

int main(int argc, char **argv) {
    static char wide[4 * sizeof(kCompact)];
    int i;

    both_entries(kCompact, "compact");
    spaced(kCompact, wide);
    both_entries(wide, "with spaces");
    expect(!without("\"tag_name\":\"v0.9\",", ""), "no tag");
    expect(!without("sha256:" A64, "sha256:12"), "a digest that is too short");
    expect(!without("\"size\":20666880", "\"size\":0"), "an empty file");
    expect(!without(FILES "Blox7.exe", "https://example.com/Blox7.exe"), "an address outside the releases");
    for (i = 1; i < argc; i++) {
        static char file[1 << 20];
        FILE *f = fopen(argv[i], "rb");
        UpdateInfo info;

        file[f ? fread(file, 1, sizeof(file) - 1, f) : 0] = 0;
        if (f) fclose(f);
        expect(read_feed(file, "Blox7.exe", &info), argv[i]);
        printf("  %s %.16s %I64u bytes %s\n", info.tag, info.digest, info.size, info.url);
    }
    printf(g_failed ? "FAILED\n" : "PASS\n");
    return g_failed;
}
