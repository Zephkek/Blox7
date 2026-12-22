#define _NTSYSTEM_
#include "../studio7/layer/layer.h"

static HMODULE WINAPI test_load_library(LPCSTR name);

#define LoadLibraryA test_load_library
#define RtlGetVersion test_version
#include "../studio7/layer/compose.c"
#undef LoadLibraryA
#undef RtlGetVersion

#include <dxgi1_2.h>
#include <stdio.h>
#include <stdlib.h>

#define SIDE 48
#define FAR_AWAY (-20000)
#define ORANGE 0xff0080ffu
#define ORANGE_DIB 0xffff8000u
#define SLOT_COMPOSITION 24

typedef HRESULT(WINAPI *CompositionFn)(void *, void *, const void *, void *, void **);

static int g_failed, g_updates;
static DWORD g_major = 6, g_minor = 1;
static BOOL g_sent_empty;
static BOOL(WINAPI *g_real_update)(HWND, HDC, POINT *, SIZE *, HDC, POINT *, COLORREF, BLENDFUNCTION *, DWORD);

static HMODULE WINAPI test_load_library(LPCSTR name) {
    if (!lstrcmpiA(name, "dcomp.dll")) {
        SetLastError(ERROR_MOD_NOT_FOUND);
        return NULL;
    }
    return LoadLibraryA(name);
}

LONG NTAPI test_version(PRTL_OSVERSIONINFOW info) {
    info->dwMajorVersion = g_major;
    info->dwMinorVersion = g_minor;
    return 0;
}

static BOOL WINAPI counting_update(HWND window, HDC to, POINT *at, SIZE *size, HDC from, POINT *source, COLORREF key,
                                   BLENDFUNCTION *blend, DWORD flags) {
    Popup *p = find_popup(window);
    LONG i;

    g_updates++;
    g_sent_empty = TRUE;
    for (i = 0; i < p->width * p->height; i++) g_sent_empty &= !p->bits[i];
    return g_real_update(window, to, at, size, from, source, key, blend, flags);
}

static void check(BOOL ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_failed = 1;
}

static void pump(DWORD ms) {
    DWORD until = GetTickCount() + ms;
    MSG msg;

    while ((LONG)(until - GetTickCount()) > 0) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(10);
    }
}

static LRESULT CALLBACK borderless_proc(HWND window, UINT message, WPARAM w, LPARAM l) {
    return message == WM_NCCALCSIZE && w ? 0 : DefWindowProcW(window, message, w, l);
}

static HWND make_window(DWORD style, HWND parent, int width) {
    return CreateWindowExW(parent ? 0 : WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"S7ComposeTest", L"", style,
                           parent ? 0 : FAR_AWAY, parent ? 0 : FAR_AWAY, width, SIDE, parent, NULL, NULL, NULL);
}

static BOOL layered(HWND window) {
    return (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_LAYERED) != 0;
}

static void *new_chain(void *factory, ID3D11Device *device, HWND window, BOOL want) {
    DXGI_SWAP_CHAIN_DESC desc;
    void *factory2 = NULL, *chain = NULL;

    if (want && SUCCEEDED(((QueryFn)slot(factory, SLOT_QUERY))(factory, &g_factory2, &factory2))) release(factory2);
    memset(&desc, 0, sizeof(desc));
    desc.BufferDesc.Width = SIDE;
    desc.BufferDesc.Height = SIDE;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = window;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    if (FAILED(((SwapChainFn)slot(factory, SLOT_CREATE_SWAP_CHAIN))(factory, device, &desc, &chain))) return NULL;
    return chain;
}

static void paint(void *chain, ID3D11DeviceContext *context, UINT32 center) {
    static UINT32 pixels[SIDE * SIDE];
    ID3D11Texture2D *back = NULL;
    int x, y;

    for (y = 0; y < SIDE; y++)
        for (x = 0; x < SIDE; x++) pixels[y * SIDE + x] = x >= 8 && x < SIDE - 8 && y >= 8 && y < SIDE - 8 ? center : 0;
    if (FAILED(((BufferFn)slot(chain, SLOT_GET_BUFFER))(chain, 0, &g_texture2d, (void **)&back)) || !back) return;
    ID3D11DeviceContext_UpdateSubresource(context, (ID3D11Resource *)back, 0, NULL, pixels, SIDE * 4, 0);
    ID3D11Texture2D_Release(back);
}

static void present(void *chain) {
    ((PresentFn)slot(chain, SLOT_PRESENT))(chain, 0, 0);
}

static void popup_tests(void *factory, ID3D11Device *device, ID3D11DeviceContext *context) {
    HWND popup = make_window(WS_POPUP, NULL, SIDE), child = make_window(WS_CHILD | WS_VISIBLE, popup, SIDE);
    void *chain = new_chain(factory, device, child, TRUE), *same = NULL;
    Popup *p = find_popup(popup);
    Chain *c = chain;
    int before, i;

    check(chain && *(void *const **)chain == g_chain_vtable, "a swap chain asked for see-through is wrapped");
    if (!chain || !p) {
        check(FALSE, "the popup is tracked");
        return;
    }
    check(layered(popup) && p->fresh && g_updates && g_sent_empty, "its popup is layered and empty before it is shown");
    check((WNDPROC)GetWindowLongPtrW(popup, GWLP_WNDPROC) == popup_proc, "the popup is watched");
    check(SUCCEEDED(((QueryFn)slot(chain, SLOT_QUERY))(chain, &g_swap_chain, &same)) && same == chain,
          "the wrapper answers for IDXGISwapChain");
    if (same) release(same);
    same = (void *)1;
    check(((QueryFn)slot(chain, SLOT_QUERY))(chain, &g_swap_chain1, &same) == E_NOINTERFACE && !same,
          "the wrapper refuses IDXGISwapChain1");

    ShowWindow(popup, SW_SHOWNOACTIVATE);
    check(p->waiting, "showing it starts the wait for the first frame");
    paint(chain, context, ORANGE);
    before = g_updates;
    present(chain);
    check(g_updates == before + 1 && !p->fresh && !p->waiting, "the first frame goes to the popup");
    check(p->bits[0] == 0 && p->bits[SIDE / 2 * SIDE + SIDE / 2] == ORANGE_DIB,
          "the picture keeps see-through corners and turns RGBA into BGRA");
    check(!GetLayeredWindowAttributes(popup, NULL, NULL, NULL), "the popup is drawn with UpdateLayeredWindow");

    before = g_updates;
    present(chain);
    check(g_updates == before, "an unchanged frame is not sent again");
    paint(chain, context, 0xff00ff00u);
    present(chain);
    check(g_updates == before + 1, "a changed frame is sent");

    SetWindowLongPtrW(popup, GWL_EXSTYLE, WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
    check(layered(popup), "a style reset keeps the popup layered");

    before = g_updates;
    ShowWindow(popup, SW_HIDE);
    check(p->fresh && layered(popup) && g_updates == before + 1 && g_sent_empty,
          "hiding replaces the picture with nothing");
    ShowWindow(popup, SW_SHOWNOACTIVATE);
    check(p->waiting, "showing it again waits for a new frame");
    before = g_updates;
    present(chain);
    check(g_updates == before + 1 && !g_sent_empty && !p->waiting, "the same picture is sent again after a hide");

    SetWindowPos(popup, NULL, 0, 0, SIDE + 16, SIDE, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    for (i = 1; i < MAX_MISSES; i++) present(chain);
    check(!c->failed && layered(popup), "a short size mismatch keeps the last picture");
    present(chain);
    check(c->failed && !layered(popup), "a lasting size mismatch gives the popup back");
    release(chain);

    SetWindowPos(popup, NULL, 0, 0, SIDE, SIDE, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    chain = new_chain(factory, device, child, TRUE);
    check(chain && layered(popup) && p->fresh && g_sent_empty, "a new swap chain layers the popup again, empty");
    pump(FIRST_FRAME_MS + 300);
    check(!layered(popup) && !p->waiting, "a popup with no frame in time is shown the normal way");
    if (chain) paint(chain, context, ORANGE);
    before = g_updates;
    if (chain) present(chain);
    check(layered(popup) && g_updates == before + 1 && !g_sent_empty && !p->fresh,
          "its first frame makes it see-through even when it comes late");
    if (chain) release(chain);

    chain = new_chain(factory, device, child, TRUE);
    check(chain && layered(popup), "the next swap chain asks for see-through again");
    if (chain) release(chain);
    chain = new_chain(factory, device, child, FALSE);
    check(chain && !layered(popup), "an ordinary swap chain puts the popup back to normal");
    if (chain) release(chain);

    DestroyWindow(popup);
    check(!find_popup(popup), "a destroyed popup is forgotten");
}

static void other_tests(void *factory, ID3D11Device *device) {
    HWND top = make_window(WS_OVERLAPPEDWINDOW, NULL, SIDE), inside = make_window(WS_CHILD | WS_VISIBLE, top, SIDE);
    HWND popup = make_window(WS_POPUP, NULL, SIDE), first = make_window(WS_CHILD | WS_VISIBLE, popup, SIDE);
    HWND framed = make_window(WS_POPUP | WS_CAPTION, NULL, SIDE);
    HWND page = make_window(WS_CHILD | WS_VISIBLE, framed, SIDE);
    HWND wide = make_window(WS_POPUP, NULL, SIDE * 2), part = make_window(WS_CHILD | WS_VISIBLE, wide, SIDE);
    void *chain;
    RECT area;

    make_window(WS_CHILD | WS_VISIBLE, popup, SIDE);
    chain = new_chain(factory, device, inside, TRUE);
    check(chain && !find_popup(top) && !layered(top), "a window that is not a popup is left alone");
    if (chain) {
        present(chain);
        check(((Chain *)chain)->failed, "its frames go the normal way");
        release(chain);
    }
    chain = new_chain(factory, device, first, TRUE);
    check(chain && !find_popup(popup) && !layered(popup), "a popup with two child windows is left alone");
    if (chain) release(chain);
    SetWindowLongPtrW(framed, GWLP_WNDPROC, (LONG_PTR)borderless_proc);
    SetWindowPos(framed, NULL, 0, 0, SIDE * 4, SIDE * 2, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    SetWindowPos(page, NULL, 0, 0, SIDE * 4, SIDE * 2, SWP_NOZORDER | SWP_NOACTIVATE);
    chain = new_chain(factory, device, page, TRUE);
    check(chain && fills(page, framed, &area) && !find_popup(framed) && !layered(framed),
          "a window with a title bar is left alone");
    if (chain) release(chain);
    chain = new_chain(factory, device, part, TRUE);
    check(chain && !layered(wide), "a popup its picture does not fill is not hidden");
    if (chain) release(chain);
    chain = new_chain(factory, device, inside, FALSE);
    check(chain && *(void *const **)chain != g_chain_vtable,
          "a swap chain nobody asked see-through for is not wrapped");
    if (chain) release(chain);
    DestroyWindow(top);
    DestroyWindow(popup);
    DestroyWindow(framed);
    DestroyWindow(wide);
}

static void *newer_chain(void *factory, ID3D11Device *device, HWND window) {
    DXGI_SWAP_CHAIN_DESC1 desc;
    void *chain = NULL;

    memset(&desc, 0, sizeof(desc));
    desc.Width = SIDE;
    desc.Height = SIDE;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    ((WindowChainFn)slot(factory, SLOT_WINDOW_CHAIN))(factory, device, window, &desc, NULL, NULL, &chain);
    return chain;
}

static void newer_tests(void *factory, ID3D11Device *device, ID3D11DeviceContext *context) {
    HWND popup = make_window(WS_POPUP, NULL, SIDE), child = make_window(WS_CHILD | WS_VISIBLE, popup, SIDE);
    void *factory2 = NULL, *chain = NULL, *same = NULL;
    DXGI_PRESENT_PARAMETERS whole = {0, NULL, NULL, NULL};
    DXGI_SWAP_CHAIN_DESC1 desc;
    int before;

    if (FAILED(((QueryFn)slot(factory, SLOT_QUERY))(factory, &g_factory2, &factory2))) return;
    check(factory2 == factory, "IDXGIFactory2 comes back as the wrapper");
    chain = newer_chain(factory2, device, child);
    check(chain && *(void *const **)chain != g_chain_vtable && !g_asked.thread && !layered(popup),
          "the newer call makes an ordinary swap chain for an ordinary window");
    if (chain) release(chain);
    chain = (void *)1;
    check(((CompositionFn)slot(factory2, SLOT_COMPOSITION))(factory2, device, NULL, NULL, &chain) == DXGI_UNSUPPORTED &&
              !chain,
          "composition swap chains are refused");
    chain = newer_chain(factory2, device, child);
    check(chain && *(void *const **)chain == g_chain_vtable && layered(popup) && !g_refused.thread,
          "after that the newer call makes a see-through one");
    release(factory2);
    if (!chain) return;
    check(SUCCEEDED(((QueryFn)slot(chain, SLOT_QUERY))(chain, &g_swap_chain1, &same)) && same == chain,
          "that one answers for IDXGISwapChain1");
    if (same) release(same);
    memset(&desc, 0, sizeof(desc));
    check(SUCCEEDED(IDXGISwapChain1_GetDesc1((IDXGISwapChain1 *)chain, &desc)) && desc.Width == SIDE,
          "its newer functions reach the real swap chain");
    ShowWindow(popup, SW_SHOWNOACTIVATE);
    paint(chain, context, ORANGE);
    before = g_updates;
    IDXGISwapChain1_Present1((IDXGISwapChain1 *)chain, 0, 0, &whole);
    check(g_updates == before + 1 && !g_sent_empty && !find_popup(popup)->fresh,
          "Present1 sends the frame to the popup");
    release(chain);
    DestroyWindow(popup);
}

static void version_tests(void) {
    static const struct {
        DWORD major, minor, missing;
        const char *what;
    } cases[] = {
        {6, 0, 1, "Windows Vista has no composition swap chains"}, {6, 1, 1, "Windows 7 has none either"},
        {6, 2, 0, "Windows 8 has them"}, {6, 3, 0, "Windows 8.1 has them"}, {10, 0, 0, "Windows 10 has them"},
    };
    size_t i;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        STARTUPINFOW start = {0};
        PROCESS_INFORMATION process;
        WCHAR exe[MAX_PATH], line[MAX_PATH + 40];
        DWORD code = 99;

        GetModuleFileNameW(NULL, exe, MAX_PATH);
        swprintf(line, MAX_PATH + 40, L"\"%ls\" %lu %lu", exe, cases[i].major, cases[i].minor);
        start.cb = sizeof(start);
        if (CreateProcessW(exe, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &start, &process)) {
            WaitForSingleObject(process.hProcess, 10000);
            GetExitCodeProcess(process.hProcess, &code);
            CloseHandle(process.hProcess);
            CloseHandle(process.hThread);
        }
        check(code == cases[i].missing, cases[i].what);
    }
}

static void import_tests(void) {
    static const GUID factory5 = {0x7632e1f5, 0xee65, 0x4dca, {0x87, 0xfd, 0x84, 0xcd, 0x75, 0xf8, 0x83, 0x8d}};
    HMODULE dxgi = GetModuleHandleW(L"dxgi.dll"), kernel = GetModuleHandleW(L"kernel32.dll");
    FARPROC real = GetProcAddress(dxgi, "CreateDXGIFactory1");
    void *factory = NULL, *newer = NULL;

    check(s7_LoadLibraryA("dcomp.dll") == GetModuleHandleW(NULL), "a missing dcomp.dll is stood in for");
    check(!s7_LoadLibraryA("s7-no-such.dll") && GetLastError() == ERROR_MOD_NOT_FOUND,
          "other missing DLLs still fail with their error");
    check(s7_GetProcAddress(dxgi, "CreateDXGIFactory1") == (FARPROC)(void *)create_factory1,
          "CreateDXGIFactory1 is wrapped");
    check(s7_GetProcAddress(dxgi, "CreateDXGIFactory") == (FARPROC)(void *)create_factory,
          "CreateDXGIFactory is wrapped");
    check(s7_GetProcAddress(kernel, "GetTickCount") == GetProcAddress(kernel, "GetTickCount"),
          "other functions are returned as they are");
    check(s7_GetProcAddress(dxgi, MAKEINTRESOURCEA(1)) == GetProcAddress(dxgi, MAKEINTRESOURCEA(1)),
          "ordinals are returned as they are");
    check(g_create1 == (CreateFactory)(void *)real && SUCCEEDED(create_factory1(&g_factory1, &factory)) && factory &&
              *(void *const **)factory == g_factory_vtable,
          "factories from the wrapper are wrapped");
    if (!factory) return;
    if (SUCCEEDED(create_factory1(&factory5, &newer))) {
        check(*(void *const **)newer != g_factory_vtable, "factories newer than the wrapper are not wrapped");
        release(newer);
        check(SUCCEEDED(((QueryFn)slot(factory, SLOT_QUERY))(factory, &factory5, &newer)) && newer != factory,
              "the wrapper does not answer for newer factories");
        if (newer) release(newer);
    }
    release(factory);
}

int main(int argc, char **argv) {
    WNDCLASSW wc;
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    IDXGIDevice *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    void *factory = NULL;

    if (argc == 3) {
        g_major = strtoul(argv[1], NULL, 10);
        g_minor = strtoul(argv[2], NULL, 10);
        return composition_missing();
    }
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"S7ComposeTest";
    RegisterClassW(&wc);
    version_tests();
    check(ui_ready(), "the window functions are found");
    g_real_update = g_ui.update;
    g_ui.update = counting_update;
    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &device, NULL,
                                 &context)) ||
        FAILED(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi)) ||
        FAILED(IDXGIDevice_GetAdapter(dxgi, &adapter)) ||
        FAILED(IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory1, &factory))) {
        check(FALSE, "a WARP device is made");
        return 1;
    }
    wrapped(S_OK, &g_factory1, &factory);
    import_tests();
    popup_tests(factory, device, context);
    other_tests(factory, device);
    newer_tests(factory, device, context);
    release(factory);
    IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxgi);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    printf(g_failed ? "FAILED\n" : "all passed\n");
    return g_failed;
}
