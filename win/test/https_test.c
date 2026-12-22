#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <bearssl.h>
#include <stdarg.h>
#include <stdio.h>

#define const
#include "../studio7/roots.h"
#undef const

static int here(const char *host, const char *port, const struct addrinfo *hints, struct addrinfo **found) {
    (void)host;
    return getaddrinfo("127.0.0.1", port, hints, found);
}
static void noon(FILETIME *clock) {
    const ULONG64 now = 134424144000000000ull;
    clock->dwLowDateTime = (DWORD)now;
    clock->dwHighDateTime = (DWORD)(now >> 32);
}
#define getaddrinfo here
#define GetSystemTimeAsFileTime noon
#include "../studio7/net.c"
#undef getaddrinfo
#undef GetSystemTimeAsFileTime
#include "certs.h"

#define BIG (5u << 20)

void text_format(char *out, size_t room, const char *format, ...) {
    va_list args;
    va_start(args, format);
    _vsnprintf(out, room - 1, format, args);
    va_end(args);
    out[room - 1] = 0;
}

BOOL ui_cancelled(void) { return FALSE; }

static BYTE pattern(size_t at) { return (BYTE)(at * 31 + (at >> 8) * 7 + (at >> 16)); }

static int plain_read(void *context, unsigned char *data, size_t length) {
    const int got = recv(*(SOCKET *)context, (char *)data, (int)length, 0);
    return got > 0 ? got : -1;
}

static int plain_write(void *context, const unsigned char *data, size_t length) {
    const int sent = send(*(SOCKET *)context, (const char *)data, (int)length, 0);
    return sent > 0 ? sent : -1;
}

static int case_named(const char *name) {
    int i;
    for (i = 0; strcmp(kCases[i].name, name); i++) {}
    return i;
}

static void answer(br_sslio_context *io, const char *request, SOCKET s) {
    static BYTE block[16000];
    const char *range = strstr(request, "Range: bytes=");
    size_t from = range ? (size_t)atoi(range + 13) : 0, at, i;
    const size_t size = strstr(request, "GET /small") ? 11 : BIG;
    const BOOL chunked = strstr(request, "GET /chunked") != NULL, cut = strstr(request, "GET /cut") != NULL;
    char head[300];

    if (strstr(request, "GET /moved")) {
        br_sslio_write_all(io, "HTTP/1.1 302 Found\r\nLocation: https://files.blox7.test:47443/small\r\n\r\n", 71);
        br_sslio_flush(io);
        return;
    }
    if (chunked) text_format(head, sizeof head, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n");
    else text_format(head, sizeof head, "HTTP/1.1 %s\r\nContent-Length: %u\r\n\r\n", from ? "206 Partial Content" : "200 OK", (unsigned)(size - from));
    br_sslio_write_all(io, head, strlen(head));
    for (at = from; at < size; at += i) {
        for (i = 0; i < sizeof block && at + i < size; i++) block[i] = pattern(at + i);
        if (chunked) {
            text_format(head, sizeof head, "%x\r\n", (unsigned)i);
            br_sslio_write_all(io, head, strlen(head));
        }
        if (br_sslio_write_all(io, block, i)) return;
        if (chunked) br_sslio_write_all(io, "\r\n", 2);
        if (cut && at > size / 2) {
            br_sslio_flush(io);
            closesocket(s);
            return;
        }
    }
    if (chunked) br_sslio_write_all(io, "0\r\n\r\n", 5);
    br_sslio_flush(io);
}

static DWORD WINAPI serve(void *arg) {
    static br_ssl_server_context server;
    static unsigned char buffer[BR_SSL_BUFSIZE_BIDI];
    const SOCKET listening = *(SOCKET *)arg;
    const br_rsa_private_key key = {kKeyBits, kKeyP, sizeof kKeyP, kKeyQ, sizeof kKeyQ, kKeyDp, sizeof kKeyDp, kKeyDq, sizeof kKeyDq, kKeyIq, sizeof kKeyIq};
    int served;

    for (served = 0;; served++) {
        SOCKET s = accept(listening, NULL, NULL);
        br_x509_certificate chain[2];
        br_sslio_context io;
        char request[3000];
        int size = 0, got, number, i;

        if (s == INVALID_SOCKET) return 0;
        number = case_named(served == 0 ? "not valid yet" : served == 1 ? "expired" : served == 2 ? "self-signed" : "rsa");
        for (i = 0; i < kCases[number].count && i < 2; i++) {
            chain[i].data = (unsigned char *)(ULONG_PTR)kCases[number].sent[i].data;
            chain[i].data_len = kCases[number].sent[i].size;
        }
        br_ssl_server_init_full_rsa(&server, chain, (size_t)i, &key);
        br_ssl_engine_set_versions(&server.eng, BR_TLS12, BR_TLS12);
        br_ssl_engine_set_buffer(&server.eng, buffer, sizeof buffer, 1);
        br_ssl_server_reset(&server);
        br_sslio_init(&io, &server.eng, plain_read, &s, plain_write, &s);
        while (size < (int)sizeof request - 1 && (got = br_sslio_read(&io, request + size, sizeof request - 1 - (size_t)size)) > 0) {
            request[size += got] = 0;
            if (strstr(request, "\r\n\r\n")) {
                answer(&io, request, s);
                br_sslio_close(&io);
                break;
            }
        }
        closesocket(s);
    }
}

static struct {
    size_t from, size;
    BOOL right;
} g_got;

static BOOL take(void *context, const BYTE *data, DWORD size) {
    DWORD i;
    (void)context;
    for (i = 0; i < size; i++) g_got.right = g_got.right && data[i] == pattern(g_got.from + g_got.size + i);
    g_got.size += size;
    return TRUE;
}

static int g_failed;

static void check(const char *what, const char *path, size_t from, BOOL wanted, size_t size, const char *words) {
    HttpResult result;
    char url[200];
    const DWORD began = GetTickCount();
    BOOL ok, right;

    memset(&g_got, 0, sizeof g_got);
    g_got.right = TRUE;
    g_got.from = from;
    text_format(url, sizeof url, "https://%s:47443%s", strstr(what, "wrong name") ? "evil.test" : "files.blox7.test", path);
    ok = http_get(url, take, NULL, from, &result);
    right = ok == wanted && g_got.right && (!wanted || g_got.size == size) && (!words || strstr(result.error, words));
    printf("%s  %s: %u bytes in %lu ms%s%s\n", right ? "ok  " : "FAIL", what, (unsigned)g_got.size, GetTickCount() - began, result.error[0] ? ", " : "", result.error);
    g_failed += !right;
}

int main(void) {
    SOCKET listening;
    struct sockaddr_in at;
    WSADATA wsa;

    WSAStartup(MAKEWORD(2, 2), &wsa);
    g_roots[0] = (br_x509_trust_anchor){{kRootName, sizeof kRootName}, BR_X509_TA_CA,
                                        {.key_type = BR_KEYTYPE_RSA, .key.rsa = {kRootN, sizeof kRootN, kRootE, sizeof kRootE}}};
    g_root_ends[0] = ~0ull;
    listening = socket(AF_INET, SOCK_STREAM, 0);
    memset(&at, 0, sizeof at);
    at.sin_family = AF_INET;
    at.sin_port = htons(47443);
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listening, (struct sockaddr *)&at, sizeof at) || listen(listening, 5)) {
        printf("cannot listen (%d)\n", WSAGetLastError());
        return 1;
    }
    CloseHandle(CreateThread(NULL, 0, serve, &listening, 0, NULL));
    printf("%s\n", windows_knows_sha256() ? "Windows checks certificates first" : "our own certificate check alone");
    check("a certificate that isn't valid yet", "/small", 0, FALSE, 0, "Windows says it's ");
    check("an expired certificate", "/small", 0, FALSE, 0, "TLS error 54");
    check("a self-signed certificate", "/small", 0, FALSE, 0, "did not present a certificate");
    check("a small file", "/small", 0, TRUE, 11, NULL);
    check("5 MB", "/big", 0, TRUE, BIG, NULL);
    check("5 MB in chunks", "/chunked", 0, TRUE, BIG, NULL);
    check("the rest of 5 MB", "/big", 3000001, TRUE, BIG - 3000001, NULL);
    check("sent on to another address", "/moved", 0, TRUE, 11, NULL);
    check("a connection that breaks", "/cut", 0, FALSE, 0, "");
    check("a wrong name", "/small", 0, FALSE, 0, "did not present a certificate");
    printf("%d failed\n", g_failed);
    return g_failed != 0;
}
