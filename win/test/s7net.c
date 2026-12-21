#include <winsock2.h>
#include <ws2tcpip.h>

#include "../studio7/studio7.h"

#define BODY 100000
#define SENT_BEFORE_CUT 40000

enum { CUT, RESET, WHOLE, MISSING, SCENES };

static SOCKET g_listener;
static BYTE g_body[BODY];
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

static void read_request(SOCKET s) {
    char seen[4] = {0};
    char c;

    while (recv(s, &c, 1, 0) == 1) {
        memmove(seen, seen + 1, 3);
        seen[3] = c;
        if (!memcmp(seen, "\r\n\r\n", 4)) return;
    }
}

static void send_all(SOCKET s, const void *data, int size) {
    const char *at = data;

    while (size > 0) {
        int sent = send(s, at, size, 0);

        if (sent <= 0) return;
        at += sent;
        size -= sent;
    }
}

static DWORD WINAPI serve(LPVOID unused) {
    static const char head[] = "HTTP/1.1 200 OK\r\nContent-Length: 100000\r\nConnection: close\r\n\r\n";
    static const char missing[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    int scene;

    (void)unused;
    for (scene = 0; scene < SCENES; scene++) {
        SOCKET s = accept(g_listener, NULL, NULL);
        struct linger now = {1, 0};

        if (s == INVALID_SOCKET) return 1;
        read_request(s);
        if (scene == MISSING) {
            send_all(s, missing, (int)sizeof(missing) - 1);
        } else {
            send_all(s, head, (int)sizeof(head) - 1);
            send_all(s, g_body, scene == WHOLE ? BODY : SENT_BEFORE_CUT);
        }
        if (scene == RESET) {
            Sleep(200);
            setsockopt(s, SOL_SOCKET, SO_LINGER, (const char *)&now, sizeof(now));
        } else {
            shutdown(s, SD_SEND);
        }
        closesocket(s);
    }
    return 0;
}

static BOOL count_sink(void *context, const BYTE *data, DWORD size) {
    (void)context;
    (void)data;
    (void)size;
    return TRUE;
}

static int port_of(SOCKET s) {
    struct sockaddr_in at;
    int size = sizeof(at);

    getsockname(s, (struct sockaddr *)&at, &size);
    return ntohs(at.sin_port);
}

static SOCKET listen_any(void) {
    struct sockaddr_in at;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

    memset(&at, 0, sizeof(at));
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s == INVALID_SOCKET || bind(s, (struct sockaddr *)&at, sizeof(at)) || listen(s, 4)) return INVALID_SOCKET;
    return s;
}

int main(void) {
    WSADATA wsa;
    HttpResult r;
    HANDLE server;
    SOCKET closed;
    char url[100];
    BOOL ok;

    WSAStartup(MAKEWORD(2, 2), &wsa);
    g_listener = listen_any();
    closed = listen_any();
    if (g_listener == INVALID_SOCKET || closed == INVALID_SOCKET) {
        puts("FAIL no loopback socket");
        return 1;
    }
    text_format(url, sizeof(url), "http://127.0.0.1:%d/package", port_of(closed));
    closesocket(closed);
    ok = http_get(url, count_sink, NULL, 0, &r);
    check(!ok && r.dropped && strstr(r.error, "cannot connect to 127.0.0.1"),
          "nothing listening: dropped, cannot connect");

    server = CreateThread(NULL, 0, serve, NULL, 0, NULL);
    text_format(url, sizeof(url), "http://127.0.0.1:%d/package", port_of(g_listener));

    ok = http_get(url, count_sink, NULL, 0, &r);
    check(!ok && r.dropped && r.received == SENT_BEFORE_CUT, "server stops halfway: dropped, with the bytes it got");
    check(strstr(r.error, "127.0.0.1 closed the connection early") != NULL, "  and says the server closed it");

    ok = http_get(url, count_sink, NULL, 0, &r);
    check(!ok && r.dropped, "connection reset halfway: dropped");
    check(strstr(r.error, "the connection to 127.0.0.1 was lost (error 10054)") != NULL,
          "  and says it was lost, 10054");

    ok = http_get(url, count_sink, NULL, 0, &r);
    check(ok && !r.dropped && r.received == BODY && r.status == 200, "whole answer: done, not dropped");

    ok = http_get(url, count_sink, NULL, 0, &r);
    check(!ok && !r.dropped && r.status == 404, "a 404 is an answer, not a drop");

    WaitForSingleObject(server, 10000);
    printf(g_failed ? "FAILED\n" : "all passed\n");
    return g_failed;
}
