#include "b7xp.h"

#include <aclapi.h>
#include <sddl.h>
#include <wchar.h>

#define KINDS_SINCE_VISTA                                                                                              \
    (LABEL_SECURITY_INFORMATION | ATTRIBUTE_SECURITY_INFORMATION | SCOPE_SECURITY_INFORMATION |                         \
     PROCESS_TRUST_LABEL_SECURITY_INFORMATION | ACCESS_FILTER_SECURITY_INFORMATION | BACKUP_SECURITY_INFORMATION)

static TOKEN_GROUPS *groups_of(HANDLE token) {
    TOKEN_GROUPS *groups = NULL;
    DWORD size = 0;
    SYSTEM("advapi32.dll", GetTokenInformation)(token, TokenGroups, NULL, 0, &size);
    if (size) groups = HeapAlloc(GetProcessHeap(), 0, size);
    if (groups && !SYSTEM("advapi32.dll", GetTokenInformation)(token, TokenGroups, groups, size, &size)) {
        const DWORD error = GetLastError();
        HeapFree(GetProcessHeap(), 0, groups);
        SetLastError(error);
        return NULL;
    }
    return groups;
}

static BOOL is_administrator(HANDLE token) {
    BYTE administrators[SECURITY_MAX_SID_SIZE];
    TOKEN_GROUPS *groups;
    DWORD size = sizeof administrators, i;
    BOOL found = FALSE;
    if (!SYSTEM("advapi32.dll", CreateWellKnownSid)(WinBuiltinAdministratorsSid, NULL, administrators, &size)) return FALSE;
    groups = groups_of(token);
    for (i = 0; groups && i < groups->GroupCount && !found; i++)
        found = groups->Groups[i].Attributes & SE_GROUP_ENABLED &&
                SYSTEM("advapi32.dll", EqualSid)(groups->Groups[i].Sid, administrators);
    if (groups) HeapFree(GetProcessHeap(), 0, groups);
    return found;
}

static BOOL put_logon_sid(HANDLE token, TOKEN_GROUPS *out, DWORD room, PDWORD need) {
    TOKEN_GROUPS *groups = groups_of(token);
    DWORD error = ERROR_NOT_FOUND, size, i;
    if (!groups) return FALSE;
    for (i = 0; i < groups->GroupCount; i++) {
        if ((groups->Groups[i].Attributes & SE_GROUP_LOGON_ID) != SE_GROUP_LOGON_ID) continue;
        size = SYSTEM("advapi32.dll", GetLengthSid)(groups->Groups[i].Sid);
        *need = sizeof *out + size;
        error = room < *need ? ERROR_INSUFFICIENT_BUFFER : ERROR_SUCCESS;
        if (error) break;
        out->GroupCount = 1;
        out->Groups[0].Attributes = groups->Groups[i].Attributes;
        out->Groups[0].Sid = out + 1;
        memcpy(out + 1, groups->Groups[i].Sid, size);
        break;
    }
    HeapFree(GetProcessHeap(), 0, groups);
    return !error || refuse(error);
}

static BOOL put_value(DWORD value, void *out, DWORD room, PDWORD need) {
    *need = sizeof value;
    if (room < sizeof value) return refuse(ERROR_INSUFFICIENT_BUFFER);
    memcpy(out, &value, sizeof value);
    return TRUE;
}

BOOL WINAPI b7_GetTokenInformation(HANDLE token, TOKEN_INFORMATION_CLASS kind, LPVOID out, DWORD room, PDWORD need) {
    if (kind == TokenElevationType) return put_value(TokenElevationTypeDefault, out, room, need);
    if (kind == TokenElevation) return put_value(is_administrator(token), out, room, need);
    if (kind == TokenLogonSid) return put_logon_sid(token, out, room, need);
    if (kind > TokenOrigin) return refuse(ERROR_INVALID_PARAMETER);
    return SYSTEM("advapi32.dll", GetTokenInformation)(token, kind, out, room, need);
}

BOOL WINAPI b7_SetTokenInformation(HANDLE token, TOKEN_INFORMATION_CLASS kind, LPVOID in, DWORD size) {
    if (kind == TokenIntegrityLevel) return TRUE;
    return SYSTEM("advapi32.dll", SetTokenInformation)(token, kind, in, size);
}

static BOOL is_for(const WCHAR *end, const WCHAR *trustee) { return !wcsncmp(end - 3, trustee, 3); }

static BOOL known_entry(const WCHAR *entry, const WCHAR *end) {
    return wcsncmp(entry, L"ML;", 3) && (end - entry < 3 || !is_for(end, L";AC"));
}

static const WCHAR *end_of_labels(const WCHAR *text) {
    if (wcsncmp(text, L"S:(", 3)) return NULL;
    for (text += 2; *text == L'('; text++) {
        const WCHAR *end = wcschr(text, L')');
        if (!end || known_entry(text + 1, end)) return NULL;
        text = end;
    }
    return text;
}

static WCHAR *owner_of_new_objects(void) {
    union {
        TOKEN_OWNER owner;
        BYTE room[sizeof(TOKEN_OWNER) + SECURITY_MAX_SID_SIZE];
    } data;
    WCHAR *text = NULL;
    HANDLE token;
    DWORD size;
    if (!SYSTEM("advapi32.dll", OpenProcessToken)(GetCurrentProcess(), TOKEN_QUERY, &token)) return NULL;
    if (SYSTEM("advapi32.dll", GetTokenInformation)(token, TokenOwner, &data, sizeof data, &size) &&
        !SYSTEM("advapi32.dll", ConvertSidToStringSidW)(data.owner.Owner, &text))
        text = NULL;
    CloseHandle(token);
    return text;
}

static WCHAR *for_xp(const WCHAR *text) {
    static const WCHAR owner_rights[] = L";OW)";
    WCHAR *owner = wcsstr(text, owner_rights) ? owner_of_new_objects() : NULL, *plain, *at;
    const size_t length = owner ? wcslen(owner) : 0;
    size_t room = wcslen(text) + 1;
    const WCHAR *found;
    for (found = text; (found = wcsstr(found, owner_rights)) != NULL; found++) room += length;
    plain = at = HeapAlloc(GetProcessHeap(), 0, room * sizeof(WCHAR));
    while (plain && *text) {
        const WCHAR *labels = end_of_labels(text), *end = *text == L'(' ? wcschr(text, L')') : NULL;
        const BOOL owned = end && end - text > 3 && is_for(end, L";OW");
        if (labels) {
            text = labels;
        } else if (end && (!known_entry(text + 1, end) || (owned && !owner))) {
            text = end + 1;
        } else if (owned) {
            wmemcpy(at, text, (size_t)(end - 2 - text));
            at += end - 2 - text;
            wmemcpy(at, owner, length);
            at += length;
            *at++ = L')';
            text = end + 1;
        } else {
            *at++ = *text++;
        }
    }
    if (plain) *at = 0;
    LocalFree(owner);
    return plain;
}

BOOL WINAPI b7_ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR text, DWORD revision, PSECURITY_DESCRIPTOR *out,
                                                                    PULONG size) {
    WCHAR *plain = for_xp(text);
    BOOL done;
    DWORD error;
    if (!plain) return refuse(ERROR_NOT_ENOUGH_MEMORY);
    done = SYSTEM("advapi32.dll", ConvertStringSecurityDescriptorToSecurityDescriptorW)(plain, revision, out, size);
    error = GetLastError();
    HeapFree(GetProcessHeap(), 0, plain);
    return done || refuse(error);
}

BOOL WINAPI b7_AddMandatoryAce(PACL acl, DWORD revision, DWORD flags, DWORD policy, PSID label) {
    (void)acl;
    (void)revision;
    (void)flags;
    (void)policy;
    (void)label;
    return TRUE;
}

BOOL WINAPI b7_GetSecurityDescriptorSacl(PSECURITY_DESCRIPTOR descriptor, LPBOOL present, PACL *acl, LPBOOL defaulted) {
    static ACL empty = {ACL_REVISION, 0, sizeof empty, 0, 0};
    if (!SYSTEM("advapi32.dll", GetSecurityDescriptorSacl)(descriptor, present, acl, defaulted)) return FALSE;
    if (!*present) *acl = &empty;
    return TRUE;
}

BOOL WINAPI b7_GetKernelObjectSecurity(HANDLE object, SECURITY_INFORMATION kinds, PSECURITY_DESCRIPTOR out, DWORD room,
                                       LPDWORD need) {
    return SYSTEM("advapi32.dll", GetKernelObjectSecurity)(object, kinds & ~KINDS_SINCE_VISTA, out, room, need);
}

BOOL WINAPI b7_SetKernelObjectSecurity(HANDLE object, SECURITY_INFORMATION kinds, PSECURITY_DESCRIPTOR descriptor) {
    kinds &= ~KINDS_SINCE_VISTA;
    return !kinds || SYSTEM("advapi32.dll", SetKernelObjectSecurity)(object, kinds, descriptor);
}

DWORD WINAPI b7_GetSecurityInfo(HANDLE object, SE_OBJECT_TYPE type, SECURITY_INFORMATION kinds, PSID *owner, PSID *group,
                                PACL *dacl, PACL *sacl, PSECURITY_DESCRIPTOR *descriptor) {
    if (sacl) *sacl = NULL;
    return SYSTEM("advapi32.dll", GetSecurityInfo)(object, type, kinds & ~KINDS_SINCE_VISTA, owner, group, dacl,
                                                   kinds & SACL_SECURITY_INFORMATION ? sacl : NULL, descriptor);
}

DWORD WINAPI b7_SetSecurityInfo(HANDLE object, SE_OBJECT_TYPE type, SECURITY_INFORMATION kinds, PSID owner, PSID group, PACL dacl,
                                PACL sacl) {
    kinds &= ~KINDS_SINCE_VISTA;
    return kinds ? SYSTEM("advapi32.dll", SetSecurityInfo)(object, type, kinds, owner, group, dacl, sacl) : ERROR_SUCCESS;
}

DWORD WINAPI b7_GetNamedSecurityInfoW(LPCWSTR object, SE_OBJECT_TYPE type, SECURITY_INFORMATION kinds, PSID *owner, PSID *group,
                                      PACL *dacl, PACL *sacl, PSECURITY_DESCRIPTOR *descriptor) {
    if (sacl) *sacl = NULL;
    return SYSTEM("advapi32.dll", GetNamedSecurityInfoW)(object, type, kinds & ~KINDS_SINCE_VISTA, owner, group, dacl,
                                                         kinds & SACL_SECURITY_INFORMATION ? sacl : NULL, descriptor);
}

DWORD WINAPI b7_SetNamedSecurityInfoW(LPWSTR object, SE_OBJECT_TYPE type, SECURITY_INFORMATION kinds, PSID owner, PSID group,
                                      PACL dacl, PACL sacl) {
    kinds &= ~KINDS_SINCE_VISTA;
    return kinds ? SYSTEM("advapi32.dll", SetNamedSecurityInfoW)(object, type, kinds, owner, group, dacl, sacl) : ERROR_SUCCESS;
}
