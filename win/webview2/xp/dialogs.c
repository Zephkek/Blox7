#define COBJMACROS
#include "b7xp.h"

#include <commdlg.h>
#include <cderr.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wchar.h>

#define PATHS_ROOM 65536
#define DIALOG_FLAGS (OFN_EXPLORER | OFN_ENABLESIZING | OFN_HIDEREADONLY | OFN_NOCHANGEDIR)
#define SAME_FLAGS                                                                                                     \
    (FOS_OVERWRITEPROMPT | FOS_NOVALIDATE | FOS_ALLOWMULTISELECT | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST |              \
     FOS_CREATEPROMPT | FOS_SHAREAWARE | FOS_NOREADONLYRETURN | FOS_NOTESTFILECREATE | FOS_NODEREFERENCELINKS |         \
     FOS_DONTADDTORECENT | FOS_FORCESHOWHIDDEN)

typedef struct Object {
    void *const *methods;
    const IID *const *interfaces;
    void (*forget)(struct Object *object);
    volatile LONG references;
} Object;

typedef struct {
    Object object;
    WCHAR path[MAX_PATH];
} Item;

typedef struct {
    Object object;
    DWORD count;
    Item *items[1];
} ItemArray;

typedef struct {
    Object object;
    BOOL saves;
    DWORD options;
    UINT filter;
    WCHAR *filters, *title, *folder, *name, *extension;
    ItemArray *results;
} Dialog;

typedef struct {
    Object object;
    WCHAR from[MAX_PATH], to[MAX_PATH];
} Mover;

static HRESULT WINAPI object_query(Object *object, REFIID id, void **out) {
    const IID *const *known;
    for (known = object->interfaces; *known; known++) {
        if (!IsEqualIID(*known, id)) continue;
        InterlockedIncrement(&object->references);
        *out = object;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI object_add(Object *object) { return (ULONG)InterlockedIncrement(&object->references); }

static ULONG WINAPI object_release(Object *object) {
    const LONG left = InterlockedDecrement(&object->references);
    if (!left) {
        object->forget(object);
        HeapFree(GetProcessHeap(), 0, object);
    }
    return (ULONG)left;
}

static void *make_object(SIZE_T size, void *const *methods, const IID *const *interfaces, void (*forget)(Object *)) {
    Object *object = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
    if (!object) return NULL;
    object->methods = methods;
    object->interfaces = interfaces;
    object->forget = forget;
    object->references = 1;
    return object;
}

static HRESULT WINAPI no_method(void) { return E_NOTIMPL; }

static HRESULT WINAPI nothing_to_do(void) { return S_OK; }

static void forget_text(WCHAR **place) {
    if (*place) HeapFree(GetProcessHeap(), 0, *place);
    *place = NULL;
}

static HRESULT keep_text(WCHAR **place, const WCHAR *text) {
    forget_text(place);
    if (!text || !*text) return S_OK;
    *place = HeapAlloc(GetProcessHeap(), 0, (wcslen(text) + 1) * sizeof(WCHAR));
    if (!*place) return E_OUTOFMEMORY;
    wcscpy(*place, text);
    return S_OK;
}

static HRESULT path_of(IShellItem *item, WCHAR path[MAX_PATH]) {
    WCHAR *text = NULL;
    const HRESULT hr = IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &text);
    if (FAILED(hr)) return hr;
    wcsncpy(path, text, MAX_PATH);
    SYSTEM("ole32.dll", CoTaskMemFree)(text);
    return path[MAX_PATH - 1] ? HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE) : S_OK;
}

static void forget_nothing(Object *object) { (void)object; }

static HRESULT WINAPI item_name(Item *item, SIGDN form, WCHAR **out) {
    const WCHAR *slash = wcsrchr(item->path, L'\\'), *text = item->path;
    *out = NULL;
    if (form == SIGDN_NORMALDISPLAY && slash && slash[1]) text = slash + 1;
    else if (form != SIGDN_NORMALDISPLAY && form != SIGDN_FILESYSPATH && form != SIGDN_DESKTOPABSOLUTEPARSING) return E_INVALIDARG;
    *out = SYSTEM("ole32.dll", CoTaskMemAlloc)((wcslen(text) + 1) * sizeof(WCHAR));
    if (!*out) return E_OUTOFMEMORY;
    wcscpy(*out, text);
    return S_OK;
}

static void *const g_item_methods[] = {object_query, object_add, object_release, no_method, no_method, item_name, no_method, no_method};
static const IID *const g_item_interfaces[] = {&IID_IUnknown, &IID_IShellItem, NULL};

static void forget_items(Object *object) {
    ItemArray *array = (ItemArray *)object;
    DWORD i;
    for (i = 0; i < array->count; i++) object_release(&array->items[i]->object);
}

static HRESULT WINAPI array_count(ItemArray *array, DWORD *count) {
    *count = array->count;
    return S_OK;
}

static HRESULT WINAPI array_item(ItemArray *array, DWORD index, IShellItem **out) {
    *out = NULL;
    if (index >= array->count) return E_FAIL;
    object_add(&array->items[index]->object);
    *out = (IShellItem *)array->items[index];
    return S_OK;
}

static void *const g_array_methods[] = {object_query, object_add, object_release, no_method, no_method,
                                        no_method,    no_method,  array_count,    array_item, no_method};
static const IID *const g_array_interfaces[] = {&IID_IUnknown, &IID_IShellItemArray, NULL};

static const WCHAR *next_text(const WCHAR *text) { return text + wcslen(text) + 1; }

static HRESULT make_item(const WCHAR *folder, const WCHAR *name, Item **out) {
    const BOOL whole = !folder || name[1] == L':' || (name[0] == L'\\' && name[1] == L'\\');
    const size_t length = whole ? 0 : wcslen(folder);
    Item *item;
    if (length + 1 + wcslen(name) >= MAX_PATH) return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    *out = item = make_object(sizeof *item, g_item_methods, g_item_interfaces, forget_nothing);
    if (!item) return E_OUTOFMEMORY;
    wmemcpy(item->path, folder, length);
    if (length && folder[length - 1] != L'\\') wcscat(item->path, L"\\");
    wcscat(item->path, name);
    return S_OK;
}

static HRESULT keep_results(Dialog *dialog, const WCHAR *chosen) {
    const WCHAR *folder = *next_text(chosen) ? chosen : NULL, *first = folder ? next_text(chosen) : chosen, *name;
    ItemArray *array;
    DWORD count = 0;
    HRESULT hr = S_OK;
    for (name = first; *name; name = next_text(name)) count++;
    if (!count) return E_FAIL;
    array = make_object(sizeof *array + count * sizeof *array->items, g_array_methods, g_array_interfaces, forget_items);
    if (!array) return E_OUTOFMEMORY;
    for (name = first; *name && SUCCEEDED(hr); name = next_text(name)) {
        hr = make_item(folder, name, &array->items[array->count]);
        if (SUCCEEDED(hr)) array->count++;
    }
    if (FAILED(hr)) object_release(&array->object);
    else dialog->results = array;
    return hr;
}

static HRESULT WINAPI dialog_result(Dialog *dialog, IShellItem **out) {
    *out = NULL;
    return dialog->results ? array_item(dialog->results, 0, out) : E_UNEXPECTED;
}

static HRESULT WINAPI dialog_results(Dialog *dialog, IShellItemArray **out) {
    *out = (IShellItemArray *)dialog->results;
    if (!dialog->results) return E_UNEXPECTED;
    object_add(&dialog->results->object);
    return S_OK;
}

static void forget_results(Dialog *dialog) {
    if (dialog->results) object_release(&dialog->results->object);
    dialog->results = NULL;
}

static void forget_dialog(Object *object) {
    Dialog *dialog = (Dialog *)object;
    forget_text(&dialog->filters);
    forget_text(&dialog->title);
    forget_text(&dialog->folder);
    forget_text(&dialog->name);
    forget_text(&dialog->extension);
    forget_results(dialog);
}

static int CALLBACK browse_event(HWND window, UINT event, LPARAM value, LPARAM folder) {
    (void)value;
    if (event == BFFM_INITIALIZED && folder) SYSTEM("user32.dll", SendMessageW)(window, BFFM_SETSELECTIONW, TRUE, folder);
    return event == BFFM_VALIDATEFAILEDW;
}

static HRESULT choose_folder(const Dialog *dialog, HWND owner, WCHAR *chosen) {
    BROWSEINFOW ask = {.hwndOwner = owner,
                       .lpszTitle = dialog->title,
                       .ulFlags = BIF_RETURNONLYFSDIRS | BIF_USENEWUI | BIF_VALIDATE,
                       .lpfn = browse_event,
                       .lParam = (LPARAM)dialog->folder};
    const PIDLIST_ABSOLUTE list = SYSTEM("shell32.dll", SHBrowseForFolderW)(&ask);
    BOOL found;
    if (!list) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    found = SYSTEM("shell32.dll", SHGetPathFromIDListW)(list, chosen);
    SYSTEM("ole32.dll", CoTaskMemFree)(list);
    return found ? S_OK : E_FAIL;
}

static HRESULT choose_files(Dialog *dialog, HWND owner, WCHAR *chosen) {
    OPENFILENAMEW ask = {.lStructSize = sizeof ask,
                         .hwndOwner = owner,
                         .lpstrFilter = dialog->filters,
                         .nFilterIndex = dialog->filter,
                         .lpstrFile = chosen,
                         .nMaxFile = PATHS_ROOM,
                         .lpstrInitialDir = dialog->folder,
                         .lpstrTitle = dialog->title,
                         .Flags = (dialog->options & SAME_FLAGS) | DIALOG_FLAGS,
                         .lpstrDefExt = dialog->extension};
    __typeof__(&GetOpenFileNameW) choose =
        dialog->saves ? SYSTEM("comdlg32.dll", GetSaveFileNameW) : SYSTEM("comdlg32.dll", GetOpenFileNameW);
    BOOL done;
    if (dialog->name) wcsncpy(chosen, dialog->name, PATHS_ROOM - 1);
    done = choose(&ask);
    if (!done && SYSTEM("comdlg32.dll", CommDlgExtendedError)() == FNERR_INVALIDFILENAME) {
        chosen[0] = 0;
        done = choose(&ask);
    }
    if (done) dialog->filter = ask.nFilterIndex;
    if (done) return S_OK;
    return SYSTEM("comdlg32.dll", CommDlgExtendedError)() ? E_FAIL : HRESULT_FROM_WIN32(ERROR_CANCELLED);
}

static HRESULT WINAPI dialog_show(Dialog *dialog, HWND owner) {
    WCHAR *chosen = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (PATHS_ROOM + 2) * sizeof(WCHAR));
    HRESULT hr;
    if (!chosen) return E_OUTOFMEMORY;
    forget_results(dialog);
    hr = dialog->options & FOS_PICKFOLDERS ? choose_folder(dialog, owner, chosen) : choose_files(dialog, owner, chosen);
    if (SUCCEEDED(hr)) hr = keep_results(dialog, chosen);
    HeapFree(GetProcessHeap(), 0, chosen);
    return hr;
}

static HRESULT WINAPI dialog_set_types(Dialog *dialog, UINT count, const COMDLG_FILTERSPEC *types) {
    size_t size = 1;
    WCHAR *at;
    UINT i;
    for (i = 0; i < count; i++) size += wcslen(types[i].pszName) + wcslen(types[i].pszSpec) + 2;
    forget_text(&dialog->filters);
    dialog->filters = at = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size * sizeof(WCHAR));
    if (!at) return E_OUTOFMEMORY;
    for (i = 0; i < count; i++) {
        wcscpy(at, types[i].pszName);
        at += wcslen(at) + 1;
        wcscpy(at, types[i].pszSpec);
        at += wcslen(at) + 1;
    }
    return S_OK;
}

static HRESULT WINAPI dialog_set_type(Dialog *dialog, UINT index) {
    dialog->filter = index;
    return S_OK;
}

static HRESULT WINAPI dialog_get_type(Dialog *dialog, UINT *index) {
    *index = dialog->filter;
    return S_OK;
}

static HRESULT WINAPI dialog_set_options(Dialog *dialog, DWORD options) {
    dialog->options = options;
    return S_OK;
}

static HRESULT WINAPI dialog_get_options(Dialog *dialog, DWORD *options) {
    *options = dialog->options;
    return S_OK;
}

static HRESULT WINAPI dialog_set_folder(Dialog *dialog, IShellItem *folder) {
    WCHAR path[MAX_PATH];
    const HRESULT hr = path_of(folder, path);
    return FAILED(hr) ? hr : keep_text(&dialog->folder, path);
}

static HRESULT WINAPI dialog_set_name(Dialog *dialog, const WCHAR *name) { return keep_text(&dialog->name, name); }

static HRESULT WINAPI dialog_set_title(Dialog *dialog, const WCHAR *title) { return keep_text(&dialog->title, title); }

static HRESULT WINAPI dialog_set_extension(Dialog *dialog, const WCHAR *extension) {
    return keep_text(&dialog->extension, extension);
}

#define DIALOG_METHODS                                                                                                \
    object_query, object_add, object_release, dialog_show, dialog_set_types, dialog_set_type, dialog_get_type,         \
        no_method, no_method, dialog_set_options, dialog_get_options, dialog_set_folder, dialog_set_folder, no_method,  \
        no_method, dialog_set_name, no_method, dialog_set_title, nothing_to_do, nothing_to_do, dialog_result,           \
        nothing_to_do, dialog_set_extension, no_method, nothing_to_do, nothing_to_do, no_method

static void *const g_open_methods[] = {DIALOG_METHODS, dialog_results, no_method};
static void *const g_save_methods[] = {DIALOG_METHODS, no_method, no_method, no_method, no_method, no_method};
static const IID *const g_open_interfaces[] = {&IID_IUnknown, &IID_IModalWindow, &IID_IFileDialog, &IID_IFileOpenDialog, NULL};
static const IID *const g_save_interfaces[] = {&IID_IUnknown, &IID_IModalWindow, &IID_IFileDialog, &IID_IFileSaveDialog, NULL};

static HRESULT WINAPI mover_move(Mover *mover, IShellItem *item, IShellItem *folder, const WCHAR *name) {
    HRESULT hr = path_of(item, mover->from);
    if (SUCCEEDED(hr)) hr = path_of(folder, mover->to);
    if (FAILED(hr)) return hr;
    if (wcslen(mover->to) + wcslen(name) + 2 > MAX_PATH) return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    if (mover->to[wcslen(mover->to) - 1] != L'\\') wcscat(mover->to, L"\\");
    wcscat(mover->to, name);
    return S_OK;
}

static HRESULT WINAPI mover_perform(Mover *mover) {
    const DWORD flags = MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH;
    if (!mover->to[0]) return E_UNEXPECTED;
    return MoveFileExW(mover->from, mover->to, flags) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

static HRESULT WINAPI mover_aborted(Mover *mover, BOOL *aborted) {
    (void)mover;
    *aborted = FALSE;
    return S_OK;
}

static void *const g_mover_methods[] = {object_query, object_add,    object_release, no_method,  no_method,     nothing_to_do,
                                        no_method,    no_method,     no_method,      no_method,  no_method,     no_method,
                                        no_method,    no_method,     mover_move,     no_method,  no_method,     no_method,
                                        no_method,    no_method,     no_method,      mover_perform, mover_aborted};
static const IID *const g_mover_interfaces[] = {&IID_IUnknown, &IID_IFileOperation, NULL};

static void *make_dialog(BOOL saves) {
    Dialog *dialog = make_object(sizeof *dialog, saves ? g_save_methods : g_open_methods,
                                 saves ? g_save_interfaces : g_open_interfaces, forget_dialog);
    if (!dialog) return NULL;
    dialog->saves = saves;
    dialog->filter = 1;
    dialog->options = saves ? FOS_OVERWRITEPROMPT | FOS_NOREADONLYRETURN | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR
                            : FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR;
    return dialog;
}

HRESULT WINAPI b7_CoCreateInstance(REFCLSID class, IUnknown *outer, DWORD context, REFIID id, void **out) {
    const BOOL opens = IsEqualCLSID(class, &CLSID_FileOpenDialog), saves = IsEqualCLSID(class, &CLSID_FileSaveDialog);
    Object *object;
    HRESULT hr;
    if (!opens && !saves && !IsEqualCLSID(class, &CLSID_FileOperation))
        return SYSTEM("ole32.dll", CoCreateInstance)(class, outer, context, id, out);
    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    object = opens || saves ? make_dialog(saves)
                            : make_object(sizeof(Mover), g_mover_methods, g_mover_interfaces, forget_nothing);
    if (!object) return E_OUTOFMEMORY;
    hr = object_query(object, id, out);
    object_release(object);
    return hr;
}
