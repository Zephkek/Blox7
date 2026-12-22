#include "b7xp.h"

#define SIDE_BY_SIDE_MANIFEST 100

static HMODULE load_side_by_side(const WCHAR *dll) {
    ACTCTXW wanted = {.cbSize = sizeof wanted,
                      .dwFlags = ACTCTX_FLAG_HMODULE_VALID | ACTCTX_FLAG_RESOURCE_NAME_VALID,
                      .lpResourceName = MAKEINTRESOURCEW(SIDE_BY_SIDE_MANIFEST),
                      .hModule = SELF};
    const HANDLE context = CreateActCtxW(&wanted);
    HMODULE module = NULL;
    ULONG_PTR cookie;
    if (context == INVALID_HANDLE_VALUE) return NULL;
    if (ActivateActCtx(context, &cookie)) {
        module = LoadLibraryW(dll);
        DeactivateActCtx(0, cookie);
    }
    ReleaseActCtx(context);
    return module;
}

static BOOL WINAPI not_found(void) { return refuse(ERROR_PROC_NOT_FOUND); }

static void *proc_or_refusal(HMODULE module, const char *name) {
    const FARPROC found = module ? GetProcAddress(module, name) : NULL;
    return found ? (void *)found : (void *)not_found;
}

__attribute__((used)) static void *winhttp_proc(const char *name) {
    static HMODULE volatile kept;
    if (!kept) kept = load_side_by_side(L"winhttp.dll");
    return proc_or_refusal(kept, name);
}

__attribute__((used)) static void *gdiplus_proc(const char *name) {
    static HMODULE volatile kept;
    if (!kept) kept = load_side_by_side(L"gdiplus.dll");
    return proc_or_refusal(kept, name);
}

#define ELSEWHERE(find, name)                                                                                        \
    __asm__(".section .text$b7_" #name ",\"xr\"\n.globl b7_" #name "\n.def b7_" #name "; .scl 2; .type 32; .endef\n"    \
            ".seh_proc b7_" #name "\nb7_" #name ":\n"                                                                \
            "\tsubq $0x88, %rsp\n\t.seh_stackalloc 0x88\n\t.seh_endprologue\n"                                      \
            "\tmovq %rcx, 0x20(%rsp)\n\tmovq %rdx, 0x28(%rsp)\n\tmovq %r8, 0x30(%rsp)\n\tmovq %r9, 0x38(%rsp)\n"     \
            "\tmovaps %xmm0, 0x40(%rsp)\n\tmovaps %xmm1, 0x50(%rsp)\n"                                               \
            "\tmovaps %xmm2, 0x60(%rsp)\n\tmovaps %xmm3, 0x70(%rsp)\n"                                               \
            "\tleaq 1f(%rip), %rcx\n\tcallq " #find "\n"                                                             \
            "\tmovq 0x20(%rsp), %rcx\n\tmovq 0x28(%rsp), %rdx\n\tmovq 0x30(%rsp), %r8\n\tmovq 0x38(%rsp), %r9\n"     \
            "\tmovaps 0x40(%rsp), %xmm0\n\tmovaps 0x50(%rsp), %xmm1\n"                                               \
            "\tmovaps 0x60(%rsp), %xmm2\n\tmovaps 0x70(%rsp), %xmm3\n"                                               \
            "\taddq $0x88, %rsp\n\tjmpq *%rax\n\t.seh_endproc\n1:\t.asciz \"" #name "\"\n\t.text\n")

ELSEWHERE(winhttp_proc, WinHttpAddRequestHeaders);
ELSEWHERE(winhttp_proc, WinHttpCloseHandle);
ELSEWHERE(winhttp_proc, WinHttpConnect);
ELSEWHERE(winhttp_proc, WinHttpCrackUrl);
ELSEWHERE(winhttp_proc, WinHttpGetIEProxyConfigForCurrentUser);
ELSEWHERE(winhttp_proc, WinHttpGetProxyForUrl);
ELSEWHERE(winhttp_proc, WinHttpOpen);
ELSEWHERE(winhttp_proc, WinHttpOpenRequest);
ELSEWHERE(winhttp_proc, WinHttpQueryDataAvailable);
ELSEWHERE(winhttp_proc, WinHttpQueryHeaders);
ELSEWHERE(winhttp_proc, WinHttpReadData);
ELSEWHERE(winhttp_proc, WinHttpReceiveResponse);
ELSEWHERE(winhttp_proc, WinHttpSendRequest);
ELSEWHERE(winhttp_proc, WinHttpSetOption);
ELSEWHERE(winhttp_proc, WinHttpSetStatusCallback);
ELSEWHERE(winhttp_proc, WinHttpSetTimeouts);
ELSEWHERE(winhttp_proc, WinHttpWriteData);
ELSEWHERE(gdiplus_proc, GdipCreateFromHDC);
ELSEWHERE(gdiplus_proc, GdipCreatePen1);
ELSEWHERE(gdiplus_proc, GdipDeleteGraphics);
ELSEWHERE(gdiplus_proc, GdipDeletePen);
ELSEWHERE(gdiplus_proc, GdipDrawLineI);
ELSEWHERE(gdiplus_proc, GdipSetPenEndCap);
ELSEWHERE(gdiplus_proc, GdipSetPenStartCap);
ELSEWHERE(gdiplus_proc, GdipSetSmoothingMode);
ELSEWHERE(gdiplus_proc, GdiplusShutdown);
ELSEWHERE(gdiplus_proc, GdiplusStartup);
