#define COBJMACROS
#include "layer.h"
#include <d3d11.h>

NTSYSAPI LONG NTAPI RtlGetVersion(PRTL_OSVERSIONINFOW info);

#define WANT_MS 2000
#define FIRST_FRAME_MS 1000
#define MAX_MISSES 30
#define MAX_POPUPS 64
#define WAIT_TIMER 0x5337
#define FRAME_STYLES (WS_CAPTION | WS_THICKFRAME)
#define DXGI_UNSUPPORTED ((HRESULT)0x887A0004)

typedef HRESULT(WINAPI *CreateFactory)(REFIID, void **);
typedef HRESULT(WINAPI *QueryFn)(void *, const GUID *, void **);
typedef ULONG(WINAPI *CountFn)(void *);
typedef HRESULT(WINAPI *SwapChainFn)(void *, void *, DXGI_SWAP_CHAIN_DESC *, void **);
typedef HRESULT(WINAPI *WindowChainFn)(void *, void *, HWND, const void *, const void *, void *, void **);
typedef HRESULT(WINAPI *PresentFn)(void *, UINT, UINT);
typedef HRESULT(WINAPI *Present1Fn)(void *, UINT, UINT, const void *);
typedef HRESULT(WINAPI *BufferFn)(void *, UINT, const GUID *, void **);

typedef struct {
    LONG_PTR(WINAPI *get_long)(HWND, int);
    LONG_PTR(WINAPI *set_long)(HWND, int, LONG_PTR);
    LRESULT(WINAPI *call_proc)(WNDPROC, HWND, UINT, WPARAM, LPARAM);
    LRESULT(WINAPI *def_proc)(HWND, UINT, WPARAM, LPARAM);
    BOOL(WINAPI *update)(HWND, HDC, POINT *, SIZE *, HDC, POINT *, COLORREF, BLENDFUNCTION *, DWORD);
    BOOL(WINAPI *get_layered)(HWND, COLORREF *, BYTE *, DWORD *);
    DWORD(WINAPI *window_thread)(HWND, DWORD *);
    HWND(WINAPI *ancestor)(HWND, UINT);
    HWND(WINAPI *next)(HWND, UINT);
    BOOL(WINAPI *get_rect)(HWND, RECT *);
    BOOL(WINAPI *visible)(HWND);
    UINT_PTR(WINAPI *set_timer)(HWND, UINT_PTR, UINT, TIMERPROC);
    BOOL(WINAPI *kill_timer)(HWND, UINT_PTR);
    HDC(WINAPI *memory_dc)(HDC);
    HBITMAP(WINAPI *dib)(HDC, const BITMAPINFO *, UINT, void **, HANDLE, DWORD);
    HGDIOBJ(WINAPI *select)(HDC, HGDIOBJ);
    BOOL(WINAPI *drop)(HGDIOBJ);
    BOOL(WINAPI *drop_dc)(HDC);
} Ui;

typedef struct {
    HWND window;
    WNDPROC proc;
    BOOL layered, fresh, changing, waiting;
    ID3D11Device *device;
    ID3D11Texture2D *staging;
    LONG width, height;
    DXGI_FORMAT format;
    HDC memory;
    HBITMAP bitmap;
    HGDIOBJ old;
    UINT32 *bits;
} Popup;

typedef struct {
    void *const *vtable;
    void *inner;
    volatile LONG refs;
} Factory;

typedef struct {
    void *const *vtable;
    void *inner;
    volatile LONG refs;
    HWND window;
    int misses;
    BOOL failed, newer;
} Chain;

typedef struct {
    volatile DWORD thread, at;
} Mark;

enum {
    SLOT_QUERY,
    SLOT_ADDREF,
    SLOT_RELEASE,
    SLOT_PRESENT = 8,
    SLOT_GET_BUFFER = 9,
    SLOT_CREATE_SWAP_CHAIN = 10,
    SLOT_WINDOW_CHAIN = 15,
    SLOT_PRESENT1 = 22
};

static const GUID g_unknown = {0x00000000, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID g_object = {0xaec22fb8, 0x76f3, 0x4639, {0x9b, 0xe0, 0x28, 0xeb, 0x43, 0xa6, 0x7a, 0x2e}};
static const GUID g_factory = {0x7b7166ec, 0x21c7, 0x44ae, {0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69}};
static const GUID g_factory1 = {0x770aae78, 0xf26f, 0x4dba, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}};
static const GUID g_factory2 = {0x50c83a1c, 0xe072, 0x4c48, {0x87, 0xb0, 0x36, 0x30, 0xfa, 0x36, 0xa6, 0xd0}};
static const GUID g_sub_object = {0x3d3e0379, 0xf9de, 0x4d58, {0xbb, 0x6c, 0x18, 0xd6, 0x29, 0x92, 0xf1, 0xa6}};
static const GUID g_swap_chain = {0x310d36a0, 0xd2e7, 0x4c0a, {0xaa, 0x04, 0x6a, 0x9d, 0x23, 0xb8, 0x88, 0x6a}};
static const GUID g_swap_chain1 = {0x790a45f7, 0x0d42, 0x4876, {0x98, 0x3a, 0x0a, 0x55, 0xcf, 0xe6, 0xf4, 0xaa}};
static const GUID g_texture2d = {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};

static CreateFactory g_create, g_create1;
static Mark g_asked, g_refused;
static Ui g_ui;
static volatile LONG g_ui_state;
static Popup *g_popups[MAX_POPUPS];

HRESULT WINAPI DCompositionCreateDevice(void *dxgi_device, REFIID iid, void **device) {
    (void)dxgi_device;
    (void)iid;
    if (device) *device = NULL;
    return E_NOTIMPL;
}

HRESULT WINAPI DCompositionCreateDevice2(void *rendering_device, REFIID iid, void **device) {
    return DCompositionCreateDevice(rendering_device, iid, device);
}

HRESULT WINAPI DCompositionCreateDevice3(void *rendering_device, REFIID iid, void **device) {
    return DCompositionCreateDevice(rendering_device, iid, device);
}

static BOOL composition_missing(void) {
    static volatile LONG state;
    RTL_OSVERSIONINFOW info;

    if (!state) {
        memset(&info, 0, sizeof(info));
        info.dwOSVersionInfoSize = sizeof(info);
        RtlGetVersion(&info);
        state = info.dwMajorVersion < 6 || (info.dwMajorVersion == 6 && info.dwMinorVersion < 2) ? 2 : 1;
    }
    return state == 2;
}

static BOOL from_studio(void *at) {
    HMODULE caller = NULL;

    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              (LPCWSTR)at, &caller) &&
           caller == GetModuleHandleW(NULL);
}

static BOOL ui_ready(void) {
    HMODULE user, gdi;

    if (g_ui_state) return g_ui_state == 2;
    user = GetModuleHandleW(L"user32.dll");
    gdi = GetModuleHandleW(L"gdi32.dll");
    if (user && gdi) {
        *(FARPROC *)&g_ui.get_long = GetProcAddress(user, "GetWindowLongPtrW");
        *(FARPROC *)&g_ui.set_long = GetProcAddress(user, "SetWindowLongPtrW");
        *(FARPROC *)&g_ui.call_proc = GetProcAddress(user, "CallWindowProcW");
        *(FARPROC *)&g_ui.def_proc = GetProcAddress(user, "DefWindowProcW");
        *(FARPROC *)&g_ui.update = GetProcAddress(user, "UpdateLayeredWindow");
        *(FARPROC *)&g_ui.get_layered = GetProcAddress(user, "GetLayeredWindowAttributes");
        *(FARPROC *)&g_ui.window_thread = GetProcAddress(user, "GetWindowThreadProcessId");
        *(FARPROC *)&g_ui.ancestor = GetProcAddress(user, "GetAncestor");
        *(FARPROC *)&g_ui.next = GetProcAddress(user, "GetWindow");
        *(FARPROC *)&g_ui.get_rect = GetProcAddress(user, "GetWindowRect");
        *(FARPROC *)&g_ui.visible = GetProcAddress(user, "IsWindowVisible");
        *(FARPROC *)&g_ui.set_timer = GetProcAddress(user, "SetTimer");
        *(FARPROC *)&g_ui.kill_timer = GetProcAddress(user, "KillTimer");
        *(FARPROC *)&g_ui.memory_dc = GetProcAddress(gdi, "CreateCompatibleDC");
        *(FARPROC *)&g_ui.dib = GetProcAddress(gdi, "CreateDIBSection");
        *(FARPROC *)&g_ui.select = GetProcAddress(gdi, "SelectObject");
        *(FARPROC *)&g_ui.drop = GetProcAddress(gdi, "DeleteObject");
        *(FARPROC *)&g_ui.drop_dc = GetProcAddress(gdi, "DeleteDC");
    }
    g_ui_state = user && gdi && g_ui.get_long && g_ui.set_long && g_ui.call_proc && g_ui.def_proc && g_ui.update &&
                         g_ui.get_layered && g_ui.window_thread && g_ui.ancestor && g_ui.next && g_ui.get_rect &&
                         g_ui.visible && g_ui.set_timer && g_ui.kill_timer && g_ui.memory_dc && g_ui.dib &&
                         g_ui.select && g_ui.drop && g_ui.drop_dc
                     ? 2
                     : 1;
    return g_ui_state == 2;
}

static void *slot(void *object, int index) {
    return (*(void ***)object)[index];
}

static void release(void *object) {
    ((CountFn)slot(object, SLOT_RELEASE))(object);
}

static BOOL same(const GUID *a, const GUID *b) {
    const UINT64 *x = (const UINT64 *)a, *y = (const UINT64 *)b;

    return x[0] == y[0] && x[1] == y[1];
}

static BOOL known_factory(const GUID *iid) {
    return same(iid, &g_factory) || same(iid, &g_factory1) || same(iid, &g_factory2);
}

static BOOL starts(const char *text, const char *prefix) {
    while (*prefix)
        if (*text++ != *prefix++) return FALSE;
    return TRUE;
}

#define FORWARD(index) \
    __attribute__((naked)) static void forward_##index(void) { \
        __asm__("movq 8(%rcx), %rcx\n\tmovq (%rcx), %rax\n\tjmpq *8*" #index "(%rax)"); \
    }

FORWARD(3) FORWARD(4) FORWARD(5) FORWARD(6) FORWARD(7) FORWARD(8) FORWARD(9) FORWARD(10) FORWARD(11) FORWARD(12)
FORWARD(13) FORWARD(14) FORWARD(15) FORWARD(16) FORWARD(17) FORWARD(18) FORWARD(19) FORWARD(20) FORWARD(21)
FORWARD(22) FORWARD(23) FORWARD(24) FORWARD(25) FORWARD(26) FORWARD(27) FORWARD(28)

static void mark(Mark *m) {
    m->at = GetTickCount();
    m->thread = GetCurrentThreadId();
}

static BOOL take(Mark *m) {
    if (m->thread != GetCurrentThreadId()) return FALSE;
    m->thread = 0;
    return GetTickCount() - m->at < WANT_MS;
}

static BOOL ours(HWND window) {
    return window && g_ui.window_thread(window, NULL) == GetCurrentThreadId();
}

static Popup *find_popup(HWND window) {
    int i;

    for (i = 0; i < MAX_POPUPS; i++)
        if (g_popups[i] && g_popups[i]->window == window) return g_popups[i];
    return NULL;
}

static void set_layered(Popup *p, BOOL on) {
    LONG_PTR style = g_ui.get_long(p->window, GWL_EXSTYLE);

    p->changing = TRUE;
    g_ui.set_long(p->window, GWL_EXSTYLE, on ? style | WS_EX_LAYERED : style & ~WS_EX_LAYERED);
    p->changing = FALSE;
}

static void stop_waiting(Popup *p) {
    if (p->waiting) g_ui.kill_timer(p->window, WAIT_TIMER);
    p->waiting = FALSE;
}

static void unlayer(Popup *p) {
    stop_waiting(p);
    if (!p->layered) return;
    p->layered = FALSE;
    set_layered(p, FALSE);
}

static VOID CALLBACK first_frame_late(HWND window, UINT message, UINT_PTR id, DWORD now) {
    Popup *p = find_popup(window);

    (void)message;
    (void)now;
    g_ui.kill_timer(window, id);
    if (!p) return;
    p->waiting = FALSE;
    if (p->fresh) unlayer(p);
}

static void wait_first_frame(Popup *p) {
    if (!p->waiting) p->waiting = g_ui.set_timer(p->window, WAIT_TIMER, FIRST_FRAME_MS, first_frame_late) != 0;
}

static void drop_picture(Popup *p) {
    if (p->staging) ID3D11Texture2D_Release(p->staging);
    if (p->memory) {
        if (p->old) g_ui.select(p->memory, p->old);
        g_ui.drop_dc(p->memory);
    }
    if (p->bitmap) g_ui.drop(p->bitmap);
    p->staging = NULL;
    p->device = NULL;
    p->memory = NULL;
    p->bitmap = NULL;
    p->old = NULL;
    p->bits = NULL;
    p->width = p->height = 0;
}

static BOOL make_picture(Popup *p, LONG width, LONG height) {
    BITMAPINFO info;
    void *bits = NULL;

    if (p->bits && p->width == width && p->height == height) return TRUE;
    drop_picture(p);
    memset(&info, 0, sizeof(info));
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    p->memory = g_ui.memory_dc(NULL);
    p->bitmap = p->memory ? g_ui.dib(p->memory, &info, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;
    if (!p->bitmap || !bits) {
        drop_picture(p);
        return FALSE;
    }
    p->old = g_ui.select(p->memory, p->bitmap);
    p->bits = bits;
    p->width = width;
    p->height = height;
    p->fresh = TRUE;
    return TRUE;
}

static BOOL push(Popup *p) {
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    POINT zero = {0, 0};
    SIZE size = {p->width, p->height};

    return g_ui.update(p->window, NULL, NULL, &size, p->memory, &zero, 0, &blend, ULW_ALPHA);
}

static void empty(Popup *p) {
    RECT area;

    p->fresh = TRUE;
    if (!g_ui.get_rect(p->window, &area) || !make_picture(p, area.right - area.left, area.bottom - area.top)) return;
    memset(p->bits, 0, (size_t)p->width * p->height * sizeof(*p->bits));
    push(p);
}

static LRESULT CALLBACK popup_proc(HWND window, UINT message, WPARAM w, LPARAM l);

static void forget(Popup *p) {
    int i;

    stop_waiting(p);
    if ((WNDPROC)g_ui.get_long(p->window, GWLP_WNDPROC) == popup_proc)
        g_ui.set_long(p->window, GWLP_WNDPROC, (LONG_PTR)p->proc);
    for (i = 0; i < MAX_POPUPS; i++)
        if (g_popups[i] == p) g_popups[i] = NULL;
    drop_picture(p);
    HeapFree(GetProcessHeap(), 0, p);
}

static LRESULT CALLBACK popup_proc(HWND window, UINT message, WPARAM w, LPARAM l) {
    Popup *p = find_popup(window);
    WNDPROC proc;
    LRESULT result;

    if (!p) return g_ui.def_proc(window, message, w, l);
    proc = p->proc;
    if (message == WM_NCDESTROY) {
        forget(p);
        return g_ui.call_proc(proc, window, message, w, l);
    }
    result = g_ui.call_proc(proc, window, message, w, l);
    p = find_popup(window);
    if (!p) return result;
    if (message == WM_STYLECHANGING && w == (WPARAM)GWL_EXSTYLE && p->layered && !p->changing) {
        ((STYLESTRUCT *)l)->styleNew |= WS_EX_LAYERED;
    } else if (message == WM_WINDOWPOSCHANGED && p->layered) {
        if (((WINDOWPOS *)l)->flags & SWP_HIDEWINDOW) {
            stop_waiting(p);
            empty(p);
        } else if ((((WINDOWPOS *)l)->flags & SWP_SHOWWINDOW) && p->fresh) {
            wait_first_frame(p);
        }
    }
    return result;
}

static Popup *adopt(HWND window) {
    Popup *p = find_popup(window);
    int i;

    if (p) return p;
    for (i = 0; i < MAX_POPUPS && g_popups[i]; i++) continue;
    if (i == MAX_POPUPS || !(p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*p)))) return NULL;
    p->window = window;
    p->proc = (WNDPROC)g_ui.set_long(window, GWLP_WNDPROC, (LONG_PTR)popup_proc);
    if (!p->proc) {
        HeapFree(GetProcessHeap(), 0, p);
        return NULL;
    }
    g_popups[i] = p;
    return p;
}

static BOOL same_rect(const RECT *a, const RECT *b) {
    return a->left == b->left && a->top == b->top && a->right == b->right && a->bottom == b->bottom;
}

static HWND popup_root(HWND window) {
    HWND at = window, up;

    if (!window || g_ui.next(window, GW_CHILD)) return NULL;
    while (g_ui.get_long(at, GWL_STYLE) & WS_CHILD) {
        up = g_ui.ancestor(at, GA_PARENT);
        if (!up || g_ui.next(up, GW_CHILD) != at || g_ui.next(at, GW_HWNDNEXT)) return NULL;
        at = up;
    }
    return (g_ui.get_long(at, GWL_STYLE) & (WS_POPUP | FRAME_STYLES)) == WS_POPUP && ours(at) ? at : NULL;
}

static BOOL fills(HWND window, HWND root, RECT *area) {
    RECT outer;

    return g_ui.get_rect(window, area) && g_ui.get_rect(root, &outer) && same_rect(area, &outer);
}

static BOOL fit(Popup *p, ID3D11Device *device, const D3D11_TEXTURE2D_DESC *desc) {
    D3D11_TEXTURE2D_DESC copy = *desc;

    if (!make_picture(p, (LONG)desc->Width, (LONG)desc->Height)) return FALSE;
    if (p->staging && p->device == device && p->format == desc->Format) return TRUE;
    if (p->staging) ID3D11Texture2D_Release(p->staging);
    copy.MipLevels = 1;
    copy.ArraySize = 1;
    copy.Usage = D3D11_USAGE_STAGING;
    copy.BindFlags = 0;
    copy.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    copy.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(device, &copy, NULL, &p->staging))) p->staging = NULL;
    p->device = device;
    p->format = desc->Format;
    return p->staging != NULL;
}

static BOOL take_rows(Popup *p, const D3D11_MAPPED_SUBRESOURCE *mapped) {
    BOOL swap = p->format == DXGI_FORMAT_R8G8B8A8_UNORM, changed = FALSE;
    LONG x, y;

    for (y = 0; y < p->height; y++) {
        const UINT32 *from = (const UINT32 *)((const BYTE *)mapped->pData + (size_t)y * mapped->RowPitch);
        UINT32 *to = p->bits + (size_t)y * p->width;

        for (x = 0; x < p->width; x++) {
            UINT32 pixel = from[x];

            if (swap) pixel = (pixel & 0xff00ff00u) | (pixel & 0xffu) << 16 | (pixel >> 16 & 0xffu);
            changed |= to[x] != pixel;
            to[x] = pixel;
        }
    }
    return changed;
}

static void put_back(HWND window) {
    HWND root = window && g_ui_state == 2 ? g_ui.ancestor(window, GA_ROOT) : NULL;
    Popup *p = root && ours(root) ? find_popup(root) : NULL;

    if (p) unlayer(p);
}

static void give_up(Chain *c) {
    c->failed = TRUE;
    put_back(c->window);
}

static BOOL missed(Chain *c) {
    if (++c->misses >= MAX_MISSES) give_up(c);
    return FALSE;
}

static void prepare(HWND window) {
    HWND root = popup_root(window);
    RECT area;
    Popup *p;

    if (!root || !fills(window, root, &area) || (g_ui.get_long(root, GWL_EXSTYLE) & WS_EX_LAYERED) ||
        !(p = adopt(root)))
        return;
    p->layered = TRUE;
    set_layered(p, TRUE);
    empty(p);
    if (g_ui.visible(root)) wait_first_frame(p);
}

static BOOL show_layered(Chain *c) {
    ID3D11Texture2D *back = NULL;
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    D3D11_TEXTURE2D_DESC desc;
    D3D11_MAPPED_SUBRESOURCE mapped;
    RECT area;
    HWND root;
    Popup *p;
    LONG_PTR style;
    BOOL shown = FALSE, changed;

    if (c->failed) return FALSE;
    if (!(root = popup_root(c->window))) {
        give_up(c);
        return FALSE;
    }
    if (!fills(c->window, root, &area)) return missed(c);
    if (!(p = adopt(root))) return FALSE;
    style = g_ui.get_long(root, GWL_EXSTYLE);
    if ((style & WS_EX_LAYERED) && (!p->layered || g_ui.get_layered(root, NULL, NULL, NULL))) {
        p->layered = FALSE;
        return FALSE;
    }
    if (FAILED(((BufferFn)slot(c->inner, SLOT_GET_BUFFER))(c->inner, 0, &g_texture2d, (void **)&back)) || !back)
        return FALSE;
    ID3D11Texture2D_GetDesc(back, &desc);
    ID3D11Texture2D_GetDevice(back, &device);
    if ((desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) ||
        desc.SampleDesc.Count != 1) {
        give_up(c);
    } else if ((LONG)desc.Width != area.right - area.left || (LONG)desc.Height != area.bottom - area.top) {
        missed(c);
    } else if (device && fit(p, device, &desc)) {
        c->misses = 0;
        ID3D11Device_GetImmediateContext(device, &context);
        if (context) {
            ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)p->staging, (ID3D11Resource *)back);
            if (SUCCEEDED(
                    ID3D11DeviceContext_Map(context, (ID3D11Resource *)p->staging, 0, D3D11_MAP_READ, 0, &mapped))) {
                changed = take_rows(p, &mapped);
                ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)p->staging, 0);
                if (!(style & WS_EX_LAYERED)) {
                    p->layered = TRUE;
                    p->fresh = TRUE;
                    set_layered(p, TRUE);
                }
                shown = (!changed && !p->fresh) || push(p);
                if (shown) {
                    p->fresh = FALSE;
                    stop_waiting(p);
                } else {
                    unlayer(p);
                    c->failed = TRUE;
                }
            }
            ID3D11DeviceContext_Release(context);
        }
    }
    if (device) ID3D11Device_Release(device);
    ID3D11Texture2D_Release(back);
    return shown;
}

static HRESULT WINAPI chain_query(Chain *self, const GUID *iid, void **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    if (same(iid, &g_unknown) || same(iid, &g_object) || same(iid, &g_sub_object) || same(iid, &g_swap_chain) ||
        (self->newer && same(iid, &g_swap_chain1))) {
        InterlockedIncrement(&self->refs);
        *out = self;
        return S_OK;
    }
    if (same(iid, &g_swap_chain1)) return E_NOINTERFACE;
    return ((QueryFn)slot(self->inner, SLOT_QUERY))(self->inner, iid, out);
}

static ULONG WINAPI chain_addref(Chain *self) {
    return (ULONG)InterlockedIncrement(&self->refs);
}

static ULONG WINAPI chain_release(Chain *self) {
    LONG left = InterlockedDecrement(&self->refs);

    if (!left) {
        release(self->inner);
        HeapFree(GetProcessHeap(), 0, self);
    }
    return (ULONG)left;
}

static HRESULT WINAPI chain_present(Chain *self, UINT sync, UINT flags) {
    if (!(flags & DXGI_PRESENT_TEST)) show_layered(self);
    return ((PresentFn)slot(self->inner, SLOT_PRESENT))(self->inner, sync, flags);
}

static HRESULT WINAPI chain_present1(Chain *self, UINT sync, UINT flags, const void *parameters) {
    if (!(flags & DXGI_PRESENT_TEST)) show_layered(self);
    return ((Present1Fn)slot(self->inner, SLOT_PRESENT1))(self->inner, sync, flags, parameters);
}

static void *const g_chain_vtable[] = {
    chain_query, chain_addref, chain_release, forward_3, forward_4, forward_5, forward_6, forward_7, chain_present,
    forward_9, forward_10, forward_11, forward_12, forward_13, forward_14, forward_15, forward_16, forward_17,
    forward_18, forward_19, forward_20, forward_21, chain_present1, forward_23, forward_24, forward_25, forward_26,
    forward_27, forward_28,
};

static void *layered_chain(void *inner, HWND window, BOOL newer) {
    Chain *c;

    if (!window || !ui_ready()) return inner;
    c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*c));
    if (!c) return inner;
    c->vtable = g_chain_vtable;
    c->inner = inner;
    c->refs = 1;
    c->window = window;
    c->newer = newer;
    prepare(window);
    return c;
}

static HRESULT WINAPI factory_query(Factory *self, const GUID *iid, void **out) {
    void *inner = NULL;
    HRESULT hr;

    if (!out) return E_POINTER;
    *out = NULL;
    if (same(iid, &g_unknown) || same(iid, &g_object)) {
        InterlockedIncrement(&self->refs);
        *out = self;
        return S_OK;
    }
    if (same(iid, &g_factory2)) mark(&g_asked);
    hr = ((QueryFn)slot(self->inner, SLOT_QUERY))(self->inner, iid, &inner);
    if (FAILED(hr) || !inner) return FAILED(hr) ? hr : E_NOINTERFACE;
    if (inner != self->inner || !known_factory(iid)) {
        *out = inner;
        return hr;
    }
    release(inner);
    InterlockedIncrement(&self->refs);
    *out = self;
    return S_OK;
}

static ULONG WINAPI factory_addref(Factory *self) {
    return (ULONG)InterlockedIncrement(&self->refs);
}

static ULONG WINAPI factory_release(Factory *self) {
    LONG left = InterlockedDecrement(&self->refs);

    if (!left) {
        release(self->inner);
        HeapFree(GetProcessHeap(), 0, self);
    }
    return (ULONG)left;
}

static HRESULT finished(HRESULT hr, HWND window, void **chain, BOOL wanted, BOOL newer) {
    if (FAILED(hr) || !chain || !*chain) return hr;
    if (wanted) *chain = layered_chain(*chain, window, newer);
    else put_back(window);
    return hr;
}

static HRESULT WINAPI factory_swap_chain(Factory *self, void *device, DXGI_SWAP_CHAIN_DESC *desc, void **chain) {
    HRESULT hr = ((SwapChainFn)slot(self->inner, SLOT_CREATE_SWAP_CHAIN))(self->inner, device, desc, chain);
    BOOL wanted = take(&g_asked);

    take(&g_refused);
    return finished(hr, desc ? desc->OutputWindow : NULL, chain, wanted, FALSE);
}

static HRESULT WINAPI factory_window_chain(Factory *self, void *device, HWND window, const void *desc,
                                           const void *full, void *output, void **chain) {
    HRESULT hr = ((WindowChainFn)slot(self->inner, SLOT_WINDOW_CHAIN))(self->inner, device, window, desc, full, output,
                                                                        chain);
    BOOL wanted = take(&g_refused);

    take(&g_asked);
    return finished(hr, window, chain, wanted, TRUE);
}

static HRESULT WINAPI factory_composition(Factory *self, void *device, const void *desc, void *output, void **chain) {
    (void)self;
    (void)device;
    (void)desc;
    (void)output;
    if (chain) *chain = NULL;
    mark(&g_refused);
    return DXGI_UNSUPPORTED;
}

static void *const g_factory_vtable[] = {
    factory_query, factory_addref, factory_release, forward_3, forward_4, forward_5, forward_6, forward_7, forward_8,
    forward_9, factory_swap_chain, forward_11, forward_12, forward_13, forward_14, factory_window_chain, forward_16,
    forward_17, forward_18, forward_19, forward_20, forward_21, forward_22, forward_23, factory_composition,
};

static HRESULT wrapped(HRESULT hr, const GUID *iid, void **out) {
    Factory *w;

    if (FAILED(hr) || !out || !*out || !known_factory(iid)) return hr;
    w = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*w));
    if (!w) return hr;
    w->vtable = g_factory_vtable;
    w->inner = *out;
    w->refs = 1;
    *out = w;
    return hr;
}

static HRESULT WINAPI create_factory(REFIID iid, void **out) {
    return wrapped(g_create(iid, out), iid, out);
}

static HRESULT WINAPI create_factory1(REFIID iid, void **out) {
    return wrapped(g_create1(iid, out), iid, out);
}

HMODULE WINAPI s7_LoadLibraryA(LPCSTR name) {
    HMODULE module = LoadLibraryA(name), self = NULL;
    DWORD error;

    if (module || !name) return module;
    error = GetLastError();
    if (!lstrcmpiA(name, "dcomp.dll") && composition_missing() && from_studio(__builtin_return_address(0)) &&
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(void *)DCompositionCreateDevice, &self))
        return self;
    SetLastError(error);
    return NULL;
}

FARPROC WINAPI s7_GetProcAddress(HMODULE module, LPCSTR name) {
    FARPROC found = GetProcAddress(module, name);

    if (!found || IS_INTRESOURCE(name) || !starts(name, "CreateDXGIFactory") || !composition_missing() ||
        !from_studio(__builtin_return_address(0)))
        return found;
    if (!lstrcmpA(name, "CreateDXGIFactory1")) {
        g_create1 = (CreateFactory)(void *)found;
        return (FARPROC)(void *)create_factory1;
    }
    if (!lstrcmpA(name, "CreateDXGIFactory")) {
        g_create = (CreateFactory)(void *)found;
        return (FARPROC)(void *)create_factory;
    }
    return found;
}
