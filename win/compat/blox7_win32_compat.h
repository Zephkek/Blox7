// boringssl cosplaying as openssl 3
#pragma once

#ifdef __cplusplus
#include <sys/types.h>

#define EVP_MD_get_size EVP_MD_size
#define evp_md_ctx_st env_md_ctx_st
#endif
