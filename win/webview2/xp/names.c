#include "b7xp.h"

#include "../../boot/xp.h"

#include <stdio.h>
#include <wchar.h>

#define MOST_LOCALES 512
#define NAME_ROOM 24
#define RIGHT_TO_LEFT_BIT (1u << 27)

typedef struct {
    LCID id;
    WCHAR name[NAME_ROOM];
} Locale;

static Locale g_locales[MOST_LOCALES];
static int g_locale_count;
static INIT_ONCE g_locales_read;

static const Locale g_named[] = {
    {0x0004, L"zh-Hans"},    {0x7C04, L"zh-Hant"},    {0x040A, L"es-ES_tradnl"}, {0x0414, L"nb-NO"},
    {0x0428, L"tg-Cyrl-TJ"}, {0x042C, L"az-Latn-AZ"}, {0x0443, L"uz-Latn-UZ"},   {0x045D, L"iu-Cans-CA"},
    {0x0464, L"fil-PH"},     {0x0468, L"ha-Latn-NG"}, {0x0814, L"nn-NO"},        {0x081A, L"sr-Latn-CS"},
    {0x082C, L"az-Cyrl-AZ"}, {0x0843, L"uz-Cyrl-UZ"}, {0x085D, L"iu-Latn-CA"},   {0x0C1A, L"sr-Cyrl-CS"},
    {0x141A, L"bs-Latn-BA"}, {0x181A, L"sr-Latn-BA"}, {0x1C1A, L"sr-Cyrl-BA"},   {0x201A, L"bs-Cyrl-BA"},
};

static const Locale g_neutral[] = {
    {0x0804, L"zh-Hans"}, {0x0404, L"zh-Hant"}, {0x0414, L"no"},      {0x0C0A, L"es"},      {0x081A, L"sr"},
    {0x081A, L"sr-Latn"}, {0x0C1A, L"sr-Cyrl"}, {0x141A, L"bs-Latn"}, {0x201A, L"bs-Cyrl"},
};

static int put(const WCHAR *text, LPWSTR out, int room) {
    const int size = (int)wcslen(text) + 1;
    if (!room) return size;
    if (room < size) return refuse(ERROR_INSUFFICIENT_BUFFER);
    wmemcpy(out, text, size);
    return size;
}

static BOOL name_of(LCID id, WCHAR name[NAME_ROOM]) {
    WCHAR language[9], region[9];
    size_t i;
    if (id == LOCALE_NEUTRAL || id == LOCALE_USER_DEFAULT) id = GetUserDefaultLCID();
    if (id == LOCALE_SYSTEM_DEFAULT) id = GetSystemDefaultLCID();
    if (PRIMARYLANGID(id) == LANG_INVARIANT) {
        name[0] = 0;
        return TRUE;
    }
    for (i = 0; i < sizeof g_named / sizeof *g_named; i++)
        if (g_named[i].id == LANGIDFROMLCID(id)) {
            wcscpy(name, g_named[i].name);
            return TRUE;
        }
    if (!GetLocaleInfoW(id, LOCALE_SISO639LANGNAME, language, 9) || !GetLocaleInfoW(id, LOCALE_SISO3166CTRYNAME, region, 9))
        return FALSE;
    _snwprintf(name, NAME_ROOM, L"%ls-%ls", language, region);
    return TRUE;
}

static BOOL CALLBACK add_locale(LPWSTR digits) {
    const LCID id = wcstoul(digits, NULL, 16);
    if (SORTIDFROMLCID(id) == SORT_DEFAULT && g_locale_count < MOST_LOCALES && name_of(id, g_locales[g_locale_count].name))
        g_locales[g_locale_count++].id = id;
    return TRUE;
}

static BOOL CALLBACK read_locales(PINIT_ONCE once, PVOID parameter, PVOID *context) {
    (void)once;
    (void)parameter;
    (void)context;
    return EnumSystemLocalesW(add_locale, LCID_SUPPORTED);
}

static LCID locale_of(const WCHAR *name) {
    size_t length, n;
    int i, any = -1;
    if (!name) return GetUserDefaultLCID();
    if (!*name) return LOCALE_INVARIANT;
    if (!_wcsicmp(name, LOCALE_NAME_SYSTEM_DEFAULT)) return GetSystemDefaultLCID();
    xp_InitOnceExecuteOnce(&g_locales_read, read_locales, NULL, NULL);
    for (i = 0; i < g_locale_count; i++)
        if (!_wcsicmp(g_locales[i].name, name)) return g_locales[i].id;
    for (n = 0; n < sizeof g_neutral / sizeof *g_neutral; n++)
        if (!_wcsicmp(g_neutral[n].name, name)) return g_neutral[n].id;
    length = wcslen(name);
    for (i = 0; i < g_locale_count; i++) {
        if (_wcsnicmp(g_locales[i].name, name, length) || g_locales[i].name[length] != L'-') continue;
        if (SUBLANGID(g_locales[i].id) == SUBLANG_DEFAULT) return g_locales[i].id;
        if (any < 0) any = i;
    }
    return any < 0 ? 0 : g_locales[any].id;
}

static LCID known_locale(const WCHAR *name) {
    const LCID id = locale_of(name);
    if (!id) SetLastError(ERROR_INVALID_PARAMETER);
    return id;
}

LCID WINAPI b7_LocaleNameToLCID(LPCWSTR name, DWORD flags) {
    (void)flags;
    return known_locale(name);
}

int WINAPI b7_LCIDToLocaleName(LCID id, LPWSTR out, int room, DWORD flags) {
    WCHAR name[NAME_ROOM];
    (void)flags;
    return name_of(id, name) ? put(name, out, room) : refuse(ERROR_INVALID_PARAMETER);
}

int WINAPI b7_GetUserDefaultLocaleName(LPWSTR out, int room) { return b7_LCIDToLocaleName(GetUserDefaultLCID(), out, room, 0); }

BOOL WINAPI b7_IsValidLocaleName(LPCWSTR name) { return name && locale_of(name) != 0; }

int WINAPI b7_ResolveLocaleName(LPCWSTR name, LPWSTR out, int room) {
    WCHAR rest[LOCALE_NAME_MAX_LENGTH], found[NAME_ROOM];
    if (!name) return b7_GetUserDefaultLocaleName(out, room);
    wcsncpy(rest, name, LOCALE_NAME_MAX_LENGTH - 1);
    rest[LOCALE_NAME_MAX_LENGTH - 1] = 0;
    for (;;) {
        const LCID id = locale_of(rest);
        WCHAR *dash;
        if (id && name_of(id, found)) return put(found, out, room);
        dash = wcsrchr(rest, L'-');
        if (!dash) return put(L"", out, room);
        *dash = 0;
    }
}

static int put_number(DWORD value, LCTYPE type, LPWSTR out, int room) {
    WCHAR digits[12];
    if (type & LOCALE_RETURN_NUMBER) {
        if (room && room < 2) return refuse(ERROR_INSUFFICIENT_BUFFER);
        if (room) memcpy(out, &value, sizeof value);
        return 2;
    }
    _snwprintf(digits, 12, L"%lu", value);
    return put(digits, out, room);
}

static int put_pair(LCID id, LCTYPE first, LCTYPE second, LPWSTR out, int room) {
    WCHAR a[80], b[80], both[170];
    if (!GetLocaleInfoW(id, first, a, 80) || !GetLocaleInfoW(id, second, b, 80)) return 0;
    _snwprintf(both, 170, L"%ls (%ls)", a, b);
    return put(both, out, room);
}

int WINAPI b7_GetLocaleInfoEx(LPCWSTR name, LCTYPE type, LPWSTR out, int room) {
    const LCID id = known_locale(name);
    WCHAR text[NAME_ROOM];
    LOCALESIGNATURE signature;
    WCHAR *dash;
    if (!id) return 0;
    switch (type & 0xFFFF) {
        case LOCALE_SNAME:
        case LOCALE_SSORTLOCALE:
        case LOCALE_SCONSOLEFALLBACKNAME:
        case LOCALE_SOPENTYPELANGUAGETAG:
            return name_of(id, text) ? put(text, out, room) : 0;
        case LOCALE_SPARENT:
            if (!name_of(id, text)) return 0;
            dash = wcsrchr(text, L'-');
            if (dash) *dash = 0;
            return put(dash ? text : L"", out, room);
        case LOCALE_INEUTRAL:
            return put_number(0, type, out, room);
        case LOCALE_IREADINGLAYOUT:
            if (!GetLocaleInfoW(id, LOCALE_FONTSIGNATURE, (LPWSTR)&signature, sizeof signature / sizeof(WCHAR))) return 0;
            return put_number((signature.lsUsb[3] & RIGHT_TO_LEFT_BIT) != 0, type, out, room);
        case LOCALE_SENGLISHDISPLAYNAME:
            return put_pair(id, LOCALE_SENGLANGUAGE, LOCALE_SENGCOUNTRY, out, room);
        case LOCALE_SNATIVEDISPLAYNAME:
            return put_pair(id, LOCALE_SNATIVELANGNAME, LOCALE_SNATIVECTRYNAME, out, room);
        case LOCALE_SLOCALIZEDLANGUAGENAME:
            return GetLocaleInfoW(id, LOCALE_SENGLANGUAGE, out, room);
        case LOCALE_SISO639LANGNAME2:
            if (!GetLocaleInfoW(id, LOCALE_SABBREVLANGNAME, text, NAME_ROOM)) return 0;
            return put(_wcslwr(text), out, room);
        case LOCALE_SISO3166CTRYNAME2:
            return GetLocaleInfoW(id, LOCALE_SABBREVCTRYNAME, out, room);
        case LOCALE_SPERCENT:
            return put(L"%", out, room);
        case LOCALE_SPERMILLE:
            return put(L"\x2030", out, room);
        case LOCALE_SNAN:
            return put(L"NaN", out, room);
        case LOCALE_SPOSINFINITY:
            return put(L"Infinity", out, room);
        case LOCALE_SNEGINFINITY:
            return put(L"-Infinity", out, room);
        default:
            return GetLocaleInfoW(id, type, out, room);
    }
}

BOOL WINAPI b7_EnumSystemLocalesEx(LOCALE_ENUMPROCEX call, DWORD flags, LPARAM parameter, LPVOID reserved) {
    int i;
    (void)flags;
    (void)reserved;
    xp_InitOnceExecuteOnce(&g_locales_read, read_locales, NULL, NULL);
    for (i = 0; i < g_locale_count; i++) {
        WCHAR name[NAME_ROOM];
        wcscpy(name, g_locales[i].name);
        if (!call(name, LOCALE_WINDOWS, parameter)) break;
    }
    return TRUE;
}

static DWORD flags_for_xp(DWORD flags) {
    if (flags & LINGUISTIC_IGNORECASE) flags |= NORM_IGNORECASE;
    if (flags & LINGUISTIC_IGNOREDIACRITIC) flags |= NORM_IGNORENONSPACE;
    return flags & ~(LINGUISTIC_IGNORECASE | LINGUISTIC_IGNOREDIACRITIC | NORM_LINGUISTIC_CASING | SORT_DIGITSASNUMBERS);
}

int WINAPI b7_CompareStringEx(LPCWSTR name, DWORD flags, LPCWCH a, int a_length, LPCWCH b, int b_length,
                              LPNLSVERSIONINFO version, LPVOID reserved, LPARAM parameter) {
    const LCID id = known_locale(name);
    (void)version;
    (void)reserved;
    (void)parameter;
    return id ? CompareStringW(id, flags_for_xp(flags), a, a_length, b, b_length) : 0;
}

int WINAPI b7_LCMapStringEx(LPCWSTR name, DWORD flags, LPCWSTR in, int length, LPWSTR out, int room, LPNLSVERSIONINFO version,
                            LPVOID reserved, LPARAM parameter) {
    const LCID id = known_locale(name);
    (void)version;
    (void)reserved;
    (void)parameter;
    return id ? LCMapStringW(id, flags_for_xp(flags), in, length, out, room) : 0;
}

int WINAPI b7_CompareStringOrdinal(LPCWCH a, int a_length, LPCWCH b, int b_length, BOOL ignore_case) {
    typedef WCHAR (NTAPI *Upper)(WCHAR);
    const Upper upper = NATIVE(Upper, "RtlUpcaseUnicodeChar");
    int i;
    if (!a || !b || a_length < -1 || b_length < -1) return refuse(ERROR_INVALID_PARAMETER);
    if (a_length < 0) a_length = (int)wcslen(a);
    if (b_length < 0) b_length = (int)wcslen(b);
    for (i = 0; i < a_length && i < b_length; i++) {
        const WCHAR x = ignore_case ? upper(a[i]) : a[i], y = ignore_case ? upper(b[i]) : b[i];
        if (x != y) return x < y ? CSTR_LESS_THAN : CSTR_GREATER_THAN;
    }
    return a_length == b_length ? CSTR_EQUAL : a_length < b_length ? CSTR_LESS_THAN : CSTR_GREATER_THAN;
}

int WINAPI b7_GetDateFormatEx(LPCWSTR name, DWORD flags, const SYSTEMTIME *date, LPCWSTR format, LPWSTR out, int room,
                              LPCWSTR calendar) {
    const LCID id = known_locale(name);
    (void)calendar;
    return id ? GetDateFormatW(id, flags & ~(DATE_AUTOLAYOUT | DATE_MONTHDAY), date, format, out, room) : 0;
}

int WINAPI b7_GetTimeFormatEx(LPCWSTR name, DWORD flags, const SYSTEMTIME *time, LPCWSTR format, LPWSTR out, int room) {
    const LCID id = known_locale(name);
    return id ? GetTimeFormatW(id, flags, time, format, out, room) : 0;
}

int WINAPI b7_GetNumberFormatEx(LPCWSTR name, DWORD flags, LPCWSTR value, const NUMBERFMTW *format, LPWSTR out, int room) {
    const LCID id = known_locale(name);
    return id ? GetNumberFormatW(id, flags, value, format, out, room) : 0;
}

int WINAPI b7_GetCurrencyFormatEx(LPCWSTR name, DWORD flags, LPCWSTR value, const CURRENCYFMTW *format, LPWSTR out, int room) {
    const LCID id = known_locale(name);
    return id ? GetCurrencyFormatW(id, flags, value, format, out, room) : 0;
}

int WINAPI b7_NormalizeString(NORM_FORM form, LPCWSTR in, int length, LPWSTR out, int room) {
    const DWORD shape = form == NormalizationC || form == NormalizationKC ? MAP_PRECOMPOSED : MAP_COMPOSITE;
    if (form != NormalizationC && form != NormalizationD && form != NormalizationKC && form != NormalizationKD)
        return refuse(ERROR_INVALID_PARAMETER);
    return FoldStringW(form >= NormalizationKC ? shape | MAP_FOLDCZONE : shape, in, length, out, room);
}

static BOOL list_language(LANGID id, DWORD flags, PULONG count, PZZWSTR out, PULONG size) {
    WCHAR text[NAME_ROOM];
    ULONG need;
    if (!size || (!out && *size)) return refuse(ERROR_INVALID_PARAMETER);
    if (flags & MUI_LANGUAGE_ID) _snwprintf(text, NAME_ROOM, L"%04X", id);
    else if (!name_of(MAKELCID(id, SORT_DEFAULT), text)) return refuse(ERROR_INVALID_PARAMETER);
    need = (ULONG)wcslen(text) + 2;
    if (count) *count = 1;
    if (out && *size < need) {
        *size = need;
        return refuse(ERROR_INSUFFICIENT_BUFFER);
    }
    if (out) {
        wcscpy(out, text);
        out[need - 1] = 0;
    }
    *size = need;
    return TRUE;
}

BOOL WINAPI b7_GetUserPreferredUILanguages(DWORD flags, PULONG count, PZZWSTR out, PULONG size) {
    return list_language(GetUserDefaultUILanguage(), flags, count, out, size);
}

BOOL WINAPI b7_GetThreadPreferredUILanguages(DWORD flags, PULONG count, PZZWSTR out, PULONG size) {
    return list_language(GetUserDefaultUILanguage(), flags, count, out, size);
}

BOOL WINAPI b7_GetSystemPreferredUILanguages(DWORD flags, PULONG count, PZZWSTR out, PULONG size) {
    return list_language(GetSystemDefaultUILanguage(), flags, count, out, size);
}
