#include "b7xp.h"

#include <wchar.h>

#define NATIVE_BASIC 4
#define NATIVE_STANDARD 5
#define NATIVE_NAME 9
#define NATIVE_RENAME 10
#define NATIVE_DISPOSITION 13
#define NATIVE_ALLOCATION 19
#define NATIVE_END 20
#define NATIVE_STREAMS 22
#define NATIVE_COMPRESSION 28
#define NATIVE_ATTRIBUTE_TAG 35
#define NATIVE_LIST 37
#define OBJECT_NAME 1
#define PROCESS_IMAGE_NAME 27
#define LONGEST_NAME (0x7FFF * sizeof(WCHAR))
#define STATUS_NO_MORE ((LONG)0x80000006)
#define STATUS_NO_ROOM ((LONG)0xC0000017)
#define STATUS_NO_NAME ((LONG)0xC0000039)
#define CRASH_HANDLER_PIPE L"\\crashpad_"

typedef LONG (NTAPI *FileInformation)(HANDLE, IO_STATUS_BLOCK *, void *, ULONG, int);
typedef LONG (NTAPI *DirectoryInformation)(HANDLE, HANDLE, void *, void *, IO_STATUS_BLOCK *, void *, ULONG, int, BOOLEAN,
                                           UNICODE_STRING *, BOOLEAN);
typedef LONG (NTAPI *ObjectInformation)(HANDLE, int, void *, ULONG, ULONG *);
typedef BOOLEAN (NTAPI *ToNativePath)(const WCHAR *, UNICODE_STRING *, WCHAR **, void *);

typedef struct {
    BOOLEAN replace;
    HANDLE root;
    ULONG length;
    WCHAR name[1];
} RenameInformation;

static int native_class(FILE_INFO_BY_HANDLE_CLASS kind) {
    switch (kind) {
        case FileBasicInfo: return NATIVE_BASIC;
        case FileStandardInfo: return NATIVE_STANDARD;
        case FileNameInfo: return NATIVE_NAME;
        case FileStreamInfo: return NATIVE_STREAMS;
        case FileCompressionInfo: return NATIVE_COMPRESSION;
        case FileAttributeTagInfo: return NATIVE_ATTRIBUTE_TAG;
        case FileIdBothDirectoryInfo:
        case FileIdBothDirectoryRestartInfo: return NATIVE_LIST;
        case FileDispositionInfo: return NATIVE_DISPOSITION;
        case FileAllocationInfo: return NATIVE_ALLOCATION;
        case FileEndOfFileInfo: return NATIVE_END;
        default: return 0;
    }
}

BOOL WINAPI b7_GetFileInformationByHandleEx(HANDLE file, FILE_INFO_BY_HANDLE_CLASS kind, LPVOID out, DWORD size) {
    const int native = native_class(kind);
    IO_STATUS_BLOCK io = {0};
    LONG status;
    if (!native || native == NATIVE_DISPOSITION || native == NATIVE_ALLOCATION || native == NATIVE_END)
        return refuse(ERROR_INVALID_PARAMETER);
    if (native == NATIVE_LIST) {
        const DirectoryInformation list = NATIVE(DirectoryInformation, "NtQueryDirectoryFile");
        status = list(file, NULL, NULL, NULL, &io, out, size, native, FALSE, NULL, kind == FileIdBothDirectoryRestartInfo);
        if (status == STATUS_NO_MORE) return refuse(ERROR_NO_MORE_FILES);
    } else {
        status = NATIVE(FileInformation, "NtQueryInformationFile")(file, &io, out, size, native);
        if (status >= 0 && native == NATIVE_STREAMS && !io.Information) return refuse(ERROR_HANDLE_EOF);
    }
    return status >= 0 || refuse_status(status);
}

static LONG rename_file(HANDLE file, const FILE_RENAME_INFO *wanted) {
    const HANDLE heap = GetProcessHeap();
    UNICODE_STRING native = {0};
    RenameInformation *information = NULL;
    IO_STATUS_BLOCK io;
    LONG status = STATUS_NO_ROOM;
    WCHAR *path = HeapAlloc(heap, HEAP_ZERO_MEMORY, wanted->FileNameLength + sizeof(WCHAR));
    if (path) {
        memcpy(path, wanted->FileName, wanted->FileNameLength);
        status = STATUS_NO_NAME;
        if (NATIVE(ToNativePath, "RtlDosPathNameToNtPathName_U")(path, &native, NULL, NULL))
            information = HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof *information + native.Length);
        HeapFree(heap, 0, path);
    }
    if (information) {
        information->replace = wanted->ReplaceIfExists;
        information->length = native.Length;
        memcpy(information->name, native.Buffer, native.Length);
        status = NATIVE(FileInformation, "NtSetInformationFile")(
            file, &io, information, (ULONG)offsetof(RenameInformation, name) + native.Length, NATIVE_RENAME);
        HeapFree(heap, 0, information);
    }
    if (native.Buffer) HeapFree(heap, 0, native.Buffer);
    return status;
}

BOOL WINAPI b7_SetFileInformationByHandle(HANDLE file, FILE_INFO_BY_HANDLE_CLASS kind, LPVOID in, DWORD size) {
    const int native = native_class(kind);
    IO_STATUS_BLOCK io;
    LONG status;
    if (kind == FileIoPriorityHintInfo) return TRUE;
    if (kind == FileRenameInfo && !((const FILE_RENAME_INFO *)in)->RootDirectory) {
        status = rename_file(file, in);
    } else if (kind == FileRenameInfo || native == NATIVE_BASIC || native == NATIVE_DISPOSITION || native == NATIVE_ALLOCATION ||
               native == NATIVE_END) {
        status = NATIVE(FileInformation, "NtSetInformationFile")(file, &io, in, size, native ? native : NATIVE_RENAME);
    } else {
        return refuse(ERROR_INVALID_PARAMETER);
    }
    return status >= 0 || refuse_status(status);
}

static DWORD put_path(const WCHAR *start, const WCHAR *rest, DWORD rest_length, WCHAR *out, DWORD room) {
    const DWORD start_length = (DWORD)wcslen(start), length = start_length + rest_length;
    if (length >= room) return length + 1;
    wmemcpy(out, start, start_length);
    wmemcpy(out + start_length, rest, rest_length);
    out[length] = 0;
    return length;
}

static DWORD dos_path(const WCHAR *native, DWORD length, BOOL long_form, WCHAR *out, DWORD room) {
    static const WCHAR *const networks[] = {L"\\Device\\LanmanRedirector", L"\\Device\\WebDavRedirector", L"\\Device\\Mup"};
    WCHAR drives[256], start[] = L"\\\\?\\A:";
    const WCHAR *drive;
    size_t i;
    if (!GetLogicalDriveStringsW(256, drives)) drives[0] = 0;
    for (drive = drives; *drive; drive += wcslen(drive) + 1) {
        const WCHAR letter[] = {drive[0], L':', 0};
        WCHAR target[512];
        const DWORD size = QueryDosDeviceW(letter, target, 512) ? (DWORD)wcslen(target) : 0;
        if (!size || size > length || _wcsnicmp(native, target, size) || (size < length && native[size] != L'\\')) continue;
        start[4] = drive[0];
        return put_path(long_form ? start : start + 4, native + size, length - size, out, room);
    }
    for (i = 0; i < sizeof networks / sizeof *networks; i++) {
        const DWORD size = (DWORD)wcslen(networks[i]);
        const WCHAR *share = native + size;
        if (size >= length || _wcsnicmp(native, networks[i], size) || *share != L'\\') continue;
        if (share[1] == L';') share = wcschr(share + 1, L'\\');
        return share ? put_path(long_form ? L"\\\\?\\UNC" : L"\\", share, length - (DWORD)(share - native), out, room) : 0;
    }
    return 0;
}

DWORD WINAPI b7_GetFinalPathNameByHandleW(HANDLE file, LPWSTR out, DWORD room, DWORD flags) {
    const DWORD form = flags & (VOLUME_NAME_GUID | VOLUME_NAME_NT | VOLUME_NAME_NONE);
    const HANDLE heap = GetProcessHeap();
    UNICODE_STRING *name;
    DWORD length = 0;
    LONG status;
    if (form != VOLUME_NAME_DOS && form != VOLUME_NAME_NT) return refuse(ERROR_INVALID_PARAMETER);
    if (GetFileType(file) == FILE_TYPE_UNKNOWN) return 0;
    name = HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof *name + LONGEST_NAME + sizeof(WCHAR));
    if (!name) return refuse(ERROR_NOT_ENOUGH_MEMORY);
    status = NATIVE(ObjectInformation, "NtQueryObject")(file, OBJECT_NAME, name, sizeof *name + LONGEST_NAME, NULL);
    if (status < 0) {
        refuse_status(status);
    } else {
        const DWORD native_length = name->Length / sizeof(WCHAR);
        length = form == VOLUME_NAME_NT ? put_path(L"", name->Buffer, native_length, out, room)
                                        : dos_path(name->Buffer, native_length, TRUE, out, room);
        if (!length) SetLastError(ERROR_PATH_NOT_FOUND);
    }
    HeapFree(heap, 0, name);
    return length;
}

BOOL WINAPI b7_QueryFullProcessImageNameW(HANDLE process, DWORD flags, LPWSTR out, PDWORD room) {
    struct {
        UNICODE_STRING name;
        WCHAR text[1024];
    } image = {0};
    const LONG status = NATIVE(ObjectInformation, "NtQueryInformationProcess")(process, PROCESS_IMAGE_NAME, &image,
                                                                              sizeof image - sizeof(WCHAR), NULL);
    const DWORD native_length = image.name.Length / sizeof(WCHAR);
    DWORD length;
    if (status < 0) return refuse_status(status);
    length = flags & PROCESS_NAME_NATIVE ? put_path(L"", image.name.Buffer, native_length, out, *room)
                                         : dos_path(image.name.Buffer, native_length, FALSE, out, *room);
    if (!length) return refuse(ERROR_PATH_NOT_FOUND);
    if (length >= *room) return refuse(ERROR_INSUFFICIENT_BUFFER);
    *room = length;
    return TRUE;
}

HANDLE WINAPI b7_FindFirstFileExW(LPCWSTR name, FINDEX_INFO_LEVELS level, LPVOID data, FINDEX_SEARCH_OPS search, LPVOID filter,
                                  DWORD flags) {
    (void)level;
    return FindFirstFileExW(name, FindExInfoStandard, data, search, filter, flags & ~FIND_FIRST_EX_LARGE_FETCH);
}

HANDLE WINAPI b7_FindFirstFileExA(LPCSTR name, FINDEX_INFO_LEVELS level, LPVOID data, FINDEX_SEARCH_OPS search, LPVOID filter,
                                  DWORD flags) {
    (void)level;
    return FindFirstFileExA(name, FindExInfoStandard, data, search, filter, flags & ~FIND_FIRST_EX_LARGE_FETCH);
}

BOOL WINAPI b7_CancelIoEx(HANDLE file, LPOVERLAPPED io) {
    (void)io;
    return CancelIo(file);
}

HANDLE WINAPI b7_CreateNamedPipeW(LPCWSTR name, DWORD open, DWORD mode, DWORD most, DWORD out, DWORD in, DWORD wait,
                                  LPSECURITY_ATTRIBUTES security) {
    SECURITY_ATTRIBUTES inherited = {sizeof inherited, NULL, TRUE};
    if (!security && open & FILE_FLAG_FIRST_PIPE_INSTANCE && wcsstr(name, CRASH_HANDLER_PIPE))
        security = &inherited;
    return CreateNamedPipeW(name, open, mode & ~PIPE_REJECT_REMOTE_CLIENTS, most, out, in, wait, security);
}

BOOL WINAPI b7_GetNamedPipeClientProcessId(HANDLE pipe, PULONG id) {
    (void)pipe;
    (void)id;
    return refuse(ERROR_NOT_SUPPORTED);
}

BOOL WINAPI b7_GetNamedPipeServerProcessId(HANDLE pipe, PULONG id) {
    (void)pipe;
    (void)id;
    return refuse(ERROR_NOT_SUPPORTED);
}
