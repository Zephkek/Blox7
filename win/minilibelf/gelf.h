#ifndef BLOX7_WIN_GELF_H_
#define BLOX7_WIN_GELF_H_

#include "libelf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef Elf64_Ehdr GElf_Ehdr;
typedef Elf64_Shdr GElf_Shdr;
typedef Elf64_Phdr GElf_Phdr;
typedef Elf64_Sym GElf_Sym;
typedef Elf64_Nhdr GElf_Nhdr;

#define GELF_ST_BIND ELF64_ST_BIND
#define GELF_ST_TYPE ELF64_ST_TYPE

int gelf_getclass(Elf* elf);
GElf_Ehdr* gelf_getehdr(Elf* elf, GElf_Ehdr* out);
GElf_Shdr* gelf_getshdr(Elf_Scn* scn, GElf_Shdr* out);
GElf_Phdr* gelf_getphdr(Elf* elf, int index, GElf_Phdr* out);
GElf_Sym* gelf_getsym(Elf_Data* data, int index, GElf_Sym* out);
size_t gelf_getnote(Elf_Data* data, size_t offset, GElf_Nhdr* note, size_t* name_offset, size_t* desc_offset);

#ifdef __cplusplus
}
#endif

#endif
