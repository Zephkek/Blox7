#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FN(name, body)                                                                                         \
  __asm__(".text\n.globl " #name "\n.hidden " #name "\n.type " #name ",@function\n" #name ":\n.cfi_startproc\n" \
          body "\n.cfi_endproc\n.size " #name ",.-" #name "\nud2\n")

#define SITE(name) ".globl " #name "_site\n.hidden " #name "_site\n" #name "_site:\n"

FN(isa_pminsd, "movd %edi, %xmm0\nmovd %esi, %xmm1\n" SITE(isa_pminsd) "pminsd %xmm1, %xmm0\nmovd %xmm0, %eax\nret");
FN(isa_pminsd_dead, "movdqu (%rdi), %xmm0\nmovdqu (%rsi), %xmm1\n" SITE(isa_pminsd_dead)
                    "pminsd %xmm1, %xmm0\npxor %xmm6, %xmm6\npxor %xmm7, %xmm7\nmovdqu %xmm0, (%rdx)\nret");
FN(isa_pshufb_dead, "movdqu (%rdi), %xmm0\nmovdqu (%rsi), %xmm1\n" SITE(isa_pshufb_dead)
                    "pshufb %xmm1, %xmm0\npxor %xmm7, %xmm7\nxor %ecx, %ecx\nxor %r8d, %r8d\n"
                    "movdqu %xmm0, (%rdx)\nret");
FN(isa_popcnt_moved, SITE(isa_popcnt_moved) "popcnt %edi, %eax\nadd $3, %eax\nret");
FN(isa_popcnt_chained, SITE(isa_popcnt_chained) "popcnt %edi, %eax\npopcnt %esi, %ecx\nadd %ecx, %eax\nret");
FN(isa_popcnt_hop,
   SITE(isa_popcnt_hop) "popcnt %edi, %eax\njmp 1f\n.byte 0x0f, 0x1f, 0x44, 0x00, 0x00\n1:\nadd $5, %eax\nret");
FN(isa_popcnt_hops,
   SITE(isa_popcnt_hops) "popcnt %edi, %eax\njmp 1f\n.byte 0x0f, 0x1f, 0x80, 0, 0, 0, 0, 0x0f, 0x1f, 0x44, 0, 0\n1:\n"
   SITE(isa_popcnt_hops2) "popcnt %esi, %ecx\nadd %ecx, %eax\nret");
FN(isa_popcnt_rip, SITE(isa_popcnt_rip) "popcnt %edi, %eax\nmov isa_rip_value(%rip), %ecx\nadd %ecx, %eax\nret");
FN(isa_popcnt_guard, SITE(isa_popcnt_guard)
                     "popcnt %edi, %eax\n.byte 0x64, 0x48, 0x8b, 0x0c, 0x25, 0x28, 0, 0, 0\ncmp %rsi, %rcx\nsete %cl\n"
                     "movzbl %cl, %ecx\nadd %ecx, %eax\nret");
FN(isa_guard, ".byte 0x64, 0x48, 0x8b, 0x04, 0x25, 0x28, 0, 0, 0\nret");
__asm__(".section .rodata\n.p2align 2\nisa_rip_value:\n.long 1000\n.text\n");

int isa_pminsd(int, int);
void isa_pminsd_dead(const void*, const void*, void*);
void isa_pshufb_dead(const void*, const void*, void*);
int isa_popcnt_moved(unsigned);
int isa_popcnt_chained(unsigned, unsigned);
int isa_popcnt_hop(unsigned);
int isa_popcnt_hops(unsigned, unsigned);
int isa_popcnt_rip(unsigned);
int isa_popcnt_guard(unsigned, uint64_t);
uint64_t isa_guard(void);
extern const uint8_t isa_pminsd_site[], isa_pminsd_dead_site[], isa_pshufb_dead_site[], isa_popcnt_moved_site[],
    isa_popcnt_chained_site[], isa_popcnt_hop_site[], isa_popcnt_hops_site[], isa_popcnt_hops2_site[],
    isa_popcnt_rip_site[], isa_popcnt_guard_site[];

extern const char __ehdr_start[];

enum { SSSE3 = 1, SSE41 = 2, POPCNT = 8 };

typedef struct {
  const char* name;
  const uint8_t* site;
  int group, hop, nlen, chain;
} site_info;

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static long g_checks, g_wrong;

static uint32_t rnd(void) {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 7;
  g_rng ^= g_rng << 17;
  return (uint32_t)(g_rng >> 16);
}

static int bits(uint32_t v) {
  int n = 0;
  for (; v; v >>= 1) n += (int)(v & 1);
  return n;
}

static void expect(int ok, const char* what, uint32_t a, uint32_t b) {
  g_checks++;
  if (ok) return;
  if (++g_wrong <= 8) printf("  wrong: %s for %08x %08x\n", what, a, b);
}

static int patched(const uint8_t* site) { return site[0] == 0xE9 || site[0] == 0xEB; }

static int saved_wrong(const site_info* sites, size_t count, int missing) {
  static uint8_t file[65536];
  FILE* f = fopen("/.scans/isaplans.isa", "rb");
  size_t size = 0, expected = 0;
  uint64_t plans = 0;
  uint32_t functions = 0;
  int wrong = 0;
  if (f) {
    size = fread(file, 1, sizeof file, f);
    fclose(f);
  }
  if (size >= 112) {
    memcpy(&functions, file + 68, 4);
    memcpy(&plans, file + 96, 8);
  }
  if (size < 112 || memcmp(file, "blox7isa", 8) || size != 112 + plans * 28 + (functions + 7) / 8) {
    printf("  the saved decisions are missing or not in the expected form (%zu bytes)\n", size);
    return 1;
  }
  for (size_t i = 0; i < count; i++) {
    const uint32_t site = (uint32_t)(sites[i].site - (const uint8_t*)__ehdr_start);
    const uint8_t* p = NULL;
    int32_t hop = 0;
    if (!(missing & sites[i].group)) continue;
    expected++;
    for (uint64_t j = 0; j < plans && !p; j++)
      if (!memcmp(file + 112 + 28 * j, &site, 4)) p = file + 112 + 28 * j;
    if (p) memcpy(&hop, p + 4, 4);
    if (!p || hop != sites[i].hop || p[9] != sites[i].nlen || p[10] != sites[i].chain) {
      printf("  %s: %s\n", sites[i].name, p ? "saved with another decision" : "no saved decision");
      wrong++;
    }
  }
  if (plans != expected) {
    printf("  %llu saved decisions, %zu expected\n", (unsigned long long)plans, expected);
    wrong++;
  }
  return wrong;
}

int main(int argc, char** argv) {
  const char* profile = argc > 1 ? argv[1] : "-";
  int missing = !strcmp(profile, "p") ? SSE41 | POPCNT
                : !strcmp(profile, "k") ? SSSE3 | SSE41
                : !strcmp(profile, "n") ? SSSE3 | SSE41 | POPCNT
                                        : 0;
  const site_info sites[] = {
      {"pminsd", isa_pminsd_site, SSE41, 0, 0, 0},
      {"pminsd with dead registers", isa_pminsd_dead_site, SSE41, 0, 0, 0},
      {"pshufb with dead registers", isa_pshufb_dead_site, SSSE3, 0, 0, 0},
      {"popcnt moving the next instruction", isa_popcnt_moved_site, POPCNT, 0, 3, 0},
      {"popcnt chained with the next popcnt", isa_popcnt_chained_site, POPCNT, 0, 4, 1},
      {"popcnt through padding", isa_popcnt_hop_site, POPCNT, 6, 0, 0},
      {"popcnt through shared padding", isa_popcnt_hops_site, POPCNT, 6, 0, 0},
      {"popcnt back through shared padding", isa_popcnt_hops2_site, POPCNT, -7, 0, 0},
      {"popcnt moving a rip-relative load", isa_popcnt_rip_site, POPCNT, 0, 6, 0},
      {"popcnt moving an fs read", isa_popcnt_guard_site, POPCNT, 0, 9, 0},
  };
  const size_t count = sizeof sites / sizeof sites[0];
  const uint64_t guard = isa_guard();
  int wrong_sites = 0, wrong_saved;
  for (size_t i = 0; i < count; i++)
    if (patched(sites[i].site) != !!(missing & sites[i].group)) {
      printf("  %s is %s\n", sites[i].name, patched(sites[i].site) ? "patched, it should not be" : "not patched");
      wrong_sites++;
    }
  for (int r = 0; r < 20000; r++) {
    uint32_t a = rnd(), b = rnd();
    int32_t x[4], y[4], z[4];
    uint8_t p[16], q[16], o[16];
    expect(isa_pminsd((int)a, (int)b) == ((int)a < (int)b ? (int)a : (int)b), "pminsd", a, b);
    for (int k = 0; k < 4; k++) {
      x[k] = (int32_t)rnd();
      y[k] = (int32_t)rnd();
    }
    isa_pminsd_dead(x, y, z);
    for (int k = 0; k < 4; k++) expect(z[k] == (x[k] < y[k] ? x[k] : y[k]), "pminsd with dead registers", a, b);
    for (int k = 0; k < 16; k++) {
      p[k] = (uint8_t)rnd();
      q[k] = (uint8_t)rnd();
    }
    isa_pshufb_dead(p, q, o);
    for (int k = 0; k < 16; k++)
      expect(o[k] == (q[k] & 0x80 ? 0 : p[q[k] & 15]), "pshufb with dead registers", a, b);
    expect(isa_popcnt_moved(a) == bits(a) + 3, "popcnt moving the next instruction", a, b);
    expect(isa_popcnt_chained(a, b) == bits(a) + bits(b), "popcnt chained with the next popcnt", a, b);
    expect(isa_popcnt_hop(a) == bits(a) + 5, "popcnt through padding", a, b);
    expect(isa_popcnt_hops(a, b) == bits(a) + bits(b), "popcnt through shared padding", a, b);
    expect(isa_popcnt_rip(a) == bits(a) + 1000, "popcnt moving a rip-relative load", a, b);
    expect(isa_popcnt_guard(a, guard) == bits(a) + 1, "popcnt moving an fs read", a, b);
  }
  wrong_saved = missing ? saved_wrong(sites, count, missing) : 0;
  printf("isaplans %s: %ld checks, %ld wrong, %d sites not as expected, %d saved decisions wrong\n", profile, g_checks,
         g_wrong, wrong_sites, wrong_saved);
  return g_wrong || wrong_sites || wrong_saved;
}
