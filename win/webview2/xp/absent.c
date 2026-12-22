#include "b7xp.h"

#define NOT_SUPPORTED_BY_CNG ((LONG)0x80090029)
#define NOT_SUPPORTED_BY_NT ((LONG)0xC00000BB)
#define NOT_SUPPORTED_BY_DXGI ((HRESULT)0x887A0004)
#define NOT_AVAILABLE_IN_D3D9 ((HRESULT)0x8876086A)
#define NOT_AVAILABLE_IN_ESENT (-1001)

INT_PTR WINAPI b7_no_function(void) { return refuse(ERROR_CALL_NOT_IMPLEMENTED); }

LONG WINAPI b7_no_service(void) { return ERROR_CALL_NOT_IMPLEMENTED; }

HRESULT WINAPI b7_no_interface(void) { return E_NOTIMPL; }

LONG WINAPI b7_no_key_storage(void) { return NOT_SUPPORTED_BY_CNG; }

LONG WINAPI b7_no_cipher(void) { return NOT_SUPPORTED_BY_NT; }

HRESULT WINAPI b7_no_direct3d(void) { return NOT_SUPPORTED_BY_DXGI; }

HRESULT WINAPI b7_no_direct3d9ex(void) { return NOT_AVAILABLE_IN_D3D9; }

LONG WINAPI b7_no_database(void) { return NOT_AVAILABLE_IN_ESENT; }

void WINAPI b7_nothing(void) {}
