#include "studio7.h"
#include <shlobj.h>

#define CLASSES L"Software\\Classes\\"
#define PARKED L"Software\\Studio7\\Replaced links\\"
#define PLACE L"Roblox.Place"

static const WCHAR *const g_schemes[] = {L"roblox-studio", L"roblox-studio-auth"};
static const WCHAR *const g_types[] = {L".rbxl", L".rbxlx"};

static void own_exe(WCHAR *out) {
    GetModuleFileNameW(NULL, out, MAX_PATH);
    out[MAX_PATH - 1] = 0;
}

static void command_for(const WCHAR *exe, WCHAR *out) {
    wide_format(out, MAX_PATH + 16, L"\"%ls\" \"%%1\"", exe);
}

static BOOL key_exists(const WCHAR *path) {
    HKEY key;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ, &key)) return FALSE;
    RegCloseKey(key);
    return TRUE;
}

static BOOL links_to(const WCHAR *name, const WCHAR *exe) {
    WCHAR key[160], value[MAX_PATH + 64], command[MAX_PATH + 16];
    DWORD size = sizeof(value);

    if (!exe[0]) return FALSE;
    command_for(exe, command);
    wide_format(key, 160, CLASSES L"%ls\\shell\\open\\command", name);
    return !RegGetValueW(HKEY_CURRENT_USER, key, NULL, RRF_RT_REG_SZ, NULL, value, &size) && !_wcsicmp(value, command);
}

static LSTATUS copy_key(const WCHAR *from, const WCHAR *to) {
    HKEY source = NULL, target = NULL;
    LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, from, 0, KEY_READ, &source);

    if (!status) status = RegCreateKeyExW(HKEY_CURRENT_USER, to, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &target, NULL);
    if (!status) status = RegCopyTreeW(source, NULL, target);
    if (target) RegCloseKey(target);
    if (source) RegCloseKey(source);
    if (status) RegDeleteTreeW(HKEY_CURRENT_USER, to);
    return status;
}

static LSTATUS set_value(const WCHAR *key, const WCHAR *sub, const WCHAR *name, const WCHAR *value) {
    WCHAR path[200];

    wide_format(path, 200, L"%ls%ls", key, sub);
    return RegSetKeyValueW(HKEY_CURRENT_USER, path, name, REG_SZ, value, (DWORD)((wcslen(value) + 1) * sizeof(WCHAR)));
}

static LSTATUS take(const WCHAR *name, const WCHAR *exe, BOOL ours, const WCHAR *title, BOOL url) {
    WCHAR key[160], parked[160], command[MAX_PATH + 16], icon[MAX_PATH + 8];
    BOOL parking;
    LSTATUS status;

    wide_format(key, 160, CLASSES L"%ls", name);
    wide_format(parked, 160, PARKED L"%ls", name);
    parking = !ours && key_exists(key);
    if (!ours) RegDeleteTreeW(HKEY_CURRENT_USER, parked);
    if (parking) {
        status = copy_key(key, parked);
        if (status) return status;
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, key);
    command_for(exe, command);
    wide_format(icon, MAX_PATH + 8, L"%ls,0", exe);
    status = set_value(key, L"\\shell\\open\\command", NULL, command);
    if (!status) status = set_value(key, L"\\DefaultIcon", NULL, icon);
    if (!status) status = set_value(key, L"", NULL, title);
    if (!status && url) status = set_value(key, L"", L"URL Protocol", L"");
    if (status) {
        RegDeleteTreeW(HKEY_CURRENT_USER, key);
        if (parking && !copy_key(parked, key)) RegDeleteTreeW(HKEY_CURRENT_USER, parked);
    }
    return status;
}

static void give_back(const WCHAR *name, BOOL ours) {
    WCHAR key[160], parked[160];

    wide_format(key, 160, CLASSES L"%ls", name);
    wide_format(parked, 160, PARKED L"%ls", name);
    if (ours) {
        RegDeleteTreeW(HKEY_CURRENT_USER, key);
        if (key_exists(parked) && copy_key(parked, key)) return;
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, parked);
}

static void drop_if_empty(const WCHAR *path) {
    HKEY key;
    DWORD subkeys = 1, values = 1;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ, &key)) return;
    RegQueryInfoKeyW(key, NULL, NULL, NULL, &subkeys, NULL, NULL, &values, NULL, NULL, NULL, NULL);
    RegCloseKey(key);
    if (!subkeys && !values) RegDeleteKeyW(HKEY_CURRENT_USER, path);
}

static void tidy(void) {
    drop_if_empty(L"Software\\Studio7\\Replaced links");
    drop_if_empty(L"Software\\Studio7");
}

static void linked(const Paths *paths, WCHAR *out) {
    GetPrivateProfileStringW(L"studio", L"links", L"", out, MAX_PATH, paths->state);
}

BOOL links_wanted(const Paths *paths) {
    WCHAR exe[MAX_PATH];

    linked(paths, exe);
    return exe[0] != 0;
}

BOOL links_set(const Paths *paths, BOOL on) {
    WCHAR exe[MAX_PATH], before[MAX_PATH], parked[160];
    BOOL ok = TRUE;
    size_t i;

    if (paths->custom) return TRUE;
    own_exe(exe);
    linked(paths, before);
    for (i = 0; i < sizeof(g_schemes) / sizeof(g_schemes[0]); i++) {
        BOOL current = links_to(g_schemes[i], exe), ours = current || links_to(g_schemes[i], before);

        wide_format(parked, 160, PARKED L"%ls", g_schemes[i]);
        if (!on) {
            if (ours || key_exists(parked)) give_back(g_schemes[i], ours);
        } else if (!current && take(g_schemes[i], exe, ours, L"URL: Roblox Protocol", TRUE)) {
            ok = FALSE;
        }
    }
    tidy();
    WritePrivateProfileStringW(L"studio", L"links", on ? exe : NULL, paths->state);
    return ok;
}

void links_refresh(const Paths *paths) {
    WCHAR exe[MAX_PATH], before[MAX_PATH];
    BOOL current;
    size_t i;

    if (paths->custom) return;
    linked(paths, before);
    if (!before[0]) return;
    own_exe(exe);
    current = !_wcsicmp(before, exe);
    for (i = 0; i < sizeof(g_schemes) / sizeof(g_schemes[0]); i++) current = current && links_to(g_schemes[i], exe);
    if (!current) links_set(paths, TRUE);
}

static BOOL points_here(const WCHAR *type) {
    WCHAR key[32], value[16];
    DWORD size = sizeof(value);

    wide_format(key, 32, CLASSES L"%ls", type);
    return !RegGetValueW(HKEY_CURRENT_USER, key, NULL, RRF_RT_REG_SZ, NULL, value, &size) && !_wcsicmp(value, PLACE);
}

static LSTATUS copy_default(const WCHAR *from, const WCHAR *to) {
    HKEY source, target;
    DWORD type, size = 0;
    BYTE *data = NULL;
    LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, from, 0, KEY_READ, &source);

    if (status) return status;
    status = RegQueryValueExW(source, NULL, NULL, &type, NULL, &size);
    if (!status && !(data = malloc(size + 1))) status = ERROR_OUTOFMEMORY;
    if (!status) status = RegQueryValueExW(source, NULL, NULL, &type, data, &size);
    RegCloseKey(source);
    if (!status) status = RegCreateKeyExW(HKEY_CURRENT_USER, to, 0, NULL, 0, KEY_SET_VALUE, NULL, &target, NULL);
    if (!status) {
        status = RegSetValueExW(target, NULL, 0, type, data, size);
        RegCloseKey(target);
    }
    free(data);
    return status;
}

static LSTATUS point(const WCHAR *type, BOOL ours) {
    WCHAR key[32], parked[64];
    LSTATUS status;

    if (ours && points_here(type)) return ERROR_SUCCESS;
    wide_format(key, 32, CLASSES L"%ls", type);
    wide_format(parked, 64, PARKED L"%ls", type);
    if (!ours) RegDeleteTreeW(HKEY_CURRENT_USER, parked);
    status = copy_default(key, parked);
    if (status && status != ERROR_FILE_NOT_FOUND) return status;
    return set_value(key, L"", NULL, PLACE);
}

static void unpoint(const WCHAR *type, BOOL ours) {
    WCHAR key[32], parked[64];

    wide_format(key, 32, CLASSES L"%ls", type);
    wide_format(parked, 64, PARKED L"%ls", type);
    if (ours && points_here(type) && copy_default(parked, key)) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, key, NULL);
        drop_if_empty(key);
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, parked);
}

static void files_by(const Paths *paths, WCHAR *out) {
    GetPrivateProfileStringW(L"studio", L"files", L"", out, MAX_PATH, paths->state);
}

BOOL files_wanted(const Paths *paths) {
    WCHAR exe[MAX_PATH];

    files_by(paths, exe);
    return _wcsicmp(exe, L"off") != 0;
}

BOOL files_set(const Paths *paths, BOOL on) {
    WCHAR exe[MAX_PATH], before[MAX_PATH];
    BOOL current, ours, ok = TRUE;
    size_t i;

    if (paths->custom) return TRUE;
    own_exe(exe);
    files_by(paths, before);
    current = links_to(PLACE, exe);
    ours = current || links_to(PLACE, before);
    if (on) {
        ok = current || !take(PLACE, exe, ours, L"Roblox Place", FALSE);
        for (i = 0; ok && i < sizeof(g_types) / sizeof(g_types[0]); i++) ok = !point(g_types[i], ours);
    } else {
        for (i = 0; i < sizeof(g_types) / sizeof(g_types[0]); i++) unpoint(g_types[i], ours);
        give_back(PLACE, ours);
    }
    tidy();
    WritePrivateProfileStringW(L"studio", L"files", on ? exe : L"off", paths->state);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return ok;
}

void files_refresh(const Paths *paths) {
    WCHAR exe[MAX_PATH], before[MAX_PATH];
    char version[96];
    BOOL current;
    size_t i;

    if (paths->custom || !files_wanted(paths) || !studio_current(paths, version, sizeof(version))) return;
    files_by(paths, before);
    own_exe(exe);
    current = !_wcsicmp(before, exe) && links_to(PLACE, exe);
    for (i = 0; i < sizeof(g_types) / sizeof(g_types[0]); i++) current = current && points_here(g_types[i]);
    if (!current) files_set(paths, TRUE);
}

BOOL is_link(const WCHAR *text) {
    size_t i, length = wcslen(text);

    if (_wcsnicmp(text, L"roblox-studio:", 14) && _wcsnicmp(text, L"roblox-studio-auth:", 19)) return FALSE;
    if (length > 4000) return FALSE;
    for (i = 0; i < length; i++)
        if (text[i] <= L' ' || text[i] == L'"' || text[i] >= 0x7F) return FALSE;
    return TRUE;
}

BOOL place_file(const WCHAR *text, WCHAR *full) {
    const WCHAR *dot = wcsrchr(text, L'.');
    DWORD length, attributes;
    size_t i;

    for (i = 0; dot && i < sizeof(g_types) / sizeof(g_types[0]); i++) {
        if (_wcsicmp(dot, g_types[i])) continue;
        length = GetFullPathNameW(text, MAX_PATH, full, NULL);
        attributes = length && length < MAX_PATH ? GetFileAttributesW(full) : INVALID_FILE_ATTRIBUTES;
        return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
    }
    return FALSE;
}

BOOL webview_version(WCHAR *out, DWORD room) {
    static const WCHAR *const keys[] = {
        L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
        L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
    };
    static const HKEY roots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
    BOOL installed = wv2_system_usable();
    int root, key;

    for (root = 0; installed && root < 2; root++) {
        for (key = 0; key < 2; key++) {
            DWORD size = room * sizeof(WCHAR);

            if (!RegGetValueW(roots[root], keys[key], L"pv", RRF_RT_REG_SZ, NULL, out, &size) && out[0] &&
                wcscmp(out, L"0.0.0.0"))
                return TRUE;
        }
    }
    if (wv2_folder_complete() && room > wcslen(WV2_VERSION)) {
        wcscpy(out, WV2_VERSION);
        return TRUE;
    }
    out[0] = 0;
    return FALSE;
}

static BOOL own_webview(void) {
    WCHAR value[4];

    return GetEnvironmentVariableW(S7_WEBVIEW_FOLDER, value, 4) != 0;
}

BOOL webview_wanted(void) {
    if (own_webview()) return FALSE;
    if (wv2_windows_major() >= 10) return !wv2_system_usable() && !wv2_folder_complete();
    return wv2_needs_setup();
}

static WCHAR g_lent_arguments[2048];
static BOOL g_had_arguments, g_lent_folder, g_lent_switches;

static BOOL merge_feature(WCHAR *arguments, size_t room, const WCHAR *key, const WCHAR *feature) {
    WCHAR before[ARRAYSIZE(g_lent_arguments) + 256];
    const WCHAR *found;
    size_t at;

    if (wcsstr(arguments, feature)) return FALSE;
    wide_format(before, ARRAYSIZE(before), L"%ls", arguments);
    found = wcsstr(before, key);
    if (!found) {
        wide_format(arguments, room, L"%ls%ls%ls%ls", before, before[0] ? L" " : L"", key, feature);
    } else {
        at = wcscspn(found, L" ") + (size_t)(found - before);
        wide_format(arguments, room, L"%.*ls,%ls%ls", (int)at, before, feature, before + at);
    }
    return TRUE;
}

static void lend_switches(void) {
    WCHAR arguments[ARRAYSIZE(g_lent_arguments) + 256];
    DWORD length = GetEnvironmentVariableW(S7_WEBVIEW_ARGUMENTS, g_lent_arguments, ARRAYSIZE(g_lent_arguments));

    g_had_arguments = length > 0 && length < ARRAYSIZE(g_lent_arguments);
    if (!g_had_arguments) g_lent_arguments[0] = 0;
    if (length >= ARRAYSIZE(g_lent_arguments)) return;
    wide_format(arguments, ARRAYSIZE(arguments), L"%ls", g_lent_arguments);
    merge_feature(arguments, ARRAYSIZE(arguments), L"--enable-features=", L"msMicrosoftRootStoreUsed");
    if (merge_feature(arguments, ARRAYSIZE(arguments), L"--disable-features=", L"WebRtcHideLocalIpsWithMdns") &&
        !wcsstr(arguments, L"--force-webrtc-ip-handling-policy"))
        wcscat(arguments, L" --force-webrtc-ip-handling-policy=default_public_interface_only");
    g_lent_switches = SetEnvironmentVariableW(S7_WEBVIEW_ARGUMENTS, arguments);
}

BOOL webview_lend(void) {
    WCHAR folder[MAX_PATH];
    BOOL ten = wv2_windows_major() >= 10;

    g_lent_switches = FALSE;
    if (!ten) wv2_vista_refresh();
    g_lent_folder = !own_webview() && !wv2_system_usable() && wv2_folder_complete() && wv2_folder(folder, MAX_PATH) &&
                    SetEnvironmentVariableW(S7_WEBVIEW_FOLDER, folder);
    if (!ten || g_lent_folder) lend_switches();
    return g_lent_folder || g_lent_switches;
}

void webview_unlend(void) {
    if (g_lent_folder) SetEnvironmentVariableW(S7_WEBVIEW_FOLDER, NULL);
    if (g_lent_switches) SetEnvironmentVariableW(S7_WEBVIEW_ARGUMENTS, g_had_arguments ? g_lent_arguments : NULL);
    g_lent_folder = FALSE;
    g_lent_switches = FALSE;
}
