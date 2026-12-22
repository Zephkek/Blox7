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

static BOOL g_alone;
static FARPROC address_of(HMODULE module, const char *name) {
    return g_alone && !strcmp(name, "CryptImportPublicKeyInfoEx2") ? NULL : GetProcAddress(module, name);
}
static void noon(FILETIME *clock) {
    const ULONG64 now = 134424144000000000ull;
    clock->dwLowDateTime = (DWORD)now;
    clock->dwHighDateTime = (DWORD)(now >> 32);
}
#define GetProcAddress address_of
#define GetSystemTimeAsFileTime noon
#include "../studio7/net.c"
#undef GetProcAddress
#undef GetSystemTimeAsFileTime
#include "certs.h"

void text_format(char *out, size_t room, const char *format, ...) {
    va_list args;
    va_start(args, format);
    _vsnprintf(out, room - 1, format, args);
    va_end(args);
    out[room - 1] = 0;
}

BOOL ui_cancelled(void) { return FALSE; }

static BOOL g_early;

static unsigned verdict(const char *host, int number, int copies) {
    static Trust t;
    const br_x509_class **x = &t.vtable;
    unsigned error, usages = 0;
    int i, n;

    memset(&t, 0, sizeof t);
    t.vtable = &g_trust;
    (*x)->start_chain(x, host);
    for (n = 0; n < copies; n++)
        for (i = 0; i < kCases[number].count; i++) {
            const size_t size = kCases[number].sent[i].size, half = size / 2;
            (*x)->start_cert(x, (uint32_t)size);
            (*x)->append(x, kCases[number].sent[i].data, half);
            (*x)->append(x, kCases[number].sent[i].data + half, size - half);
            (*x)->end_cert(x);
        }
    error = (*x)->end_chain(x);
    g_early = not_valid_yet(&t);
    if (!error != !!(*x)->get_pkey(x, &usages)) return 9999;
    return error;
}

int main(int argc, char **argv) {
    const char *host = "files.blox7.test";
    const size_t count = sizeof kCases / sizeof kCases[0];
    size_t i, k;
    int failed = 0;

    g_alone = argc > 1 && !strcmp(argv[1], "alone");
    printf("%s\n", windows_knows_sha256() ? "Windows checks first" : "our own check alone");
    g_roots[0] = (br_x509_trust_anchor){{kRootName, sizeof kRootName}, BR_X509_TA_CA,
                                        {.key_type = BR_KEYTYPE_RSA, .key.rsa = {kRootN, sizeof kRootN, kRootE, sizeof kRootE}}};
    g_root_ends[0] = ~0ull;
    for (i = 0; i < count; i++) {
        unsigned error;
        BOOL ok;
        if (kCases[i].wanted == 2) {
            PCCERT_CONTEXT cert = CertCreateCertificateContext(X509_ASN_ENCODING, kCases[i].sent[0].data, (DWORD)kCases[i].sent[0].size);
            br_sha256_context hash;
            Parts p;
            cert_parts(cert, &p);
            br_sha256_init(&hash);
            br_sha256_update(&hash, p.issuer.at, p.issuer.size);
            br_sha256_update(&hash, p.serial.at, p.serial.size);
            error = verdict(host, (int)i, 1);
            printf("%s  %s, before it is on the list (%u)\n", error ? "FAIL" : "ok  ", kCases[i].name, error);
            failed += error != 0;
            br_sha256_out(&hash, g_revoked_serials[0]);
            for (k = 1; k < sizeof g_revoked_serials / sizeof g_revoked_serials[0]; k++)
                memcpy(g_revoked_serials[k], g_revoked_serials[0], 32);
            CertFreeCertificateContext(cert);
        }
        error = verdict(host, (int)i, 1);
        ok = (kCases[i].wanted == 1 ? !error : error && error != 9999) && g_early == !strcmp(kCases[i].name, "not valid yet");
        printf("%s  %s (%u)\n", ok ? "ok  " : "FAIL", kCases[i].name, error);
        failed += !ok;
    }
    printf("%s  another host (%u)\n", verdict("evil.test", 0, 1) ? "ok  " : "FAIL", verdict("evil.test", 0, 1));
    printf("%s  no host\n", verdict("", 0, 1) ? "ok  " : "FAIL");
    printf("%s  a host that only starts like it\n", verdict("files.blox7.test.evil.test", 0, 1) ? "ok  " : "FAIL");
    printf("%s  more certificates than fit\n", verdict(host, 0, 5) ? "ok  " : "FAIL");
    failed += !verdict("evil.test", 0, 1) + !verdict("", 0, 1) + !verdict("files.blox7.test.evil.test", 0, 1) + !verdict(host, 0, 5);
    printf("%d failed\n", failed);
    return failed != 0;
}
