#include <stdio.h>
#include <string.h>

typedef void (BRIDGE_MS* filter_float_fn)(unsigned int, unsigned int, float);
typedef void (BRIDGE_MS* filter_int_fn)(unsigned int, unsigned int, int);
typedef void (BRIDGE_MS* filter_one_fn)(unsigned int);
typedef void (BRIDGE_MS* filter_two_fn)(unsigned int, unsigned int);
typedef void (BRIDGE_MS* filter_get_fn)(unsigned int, float*);

#define FILTER_TEXTURES 65536
#define FILTER_UNITS 96

static struct {
  filter_float_fn tex_f, sampler_f;
  filter_int_fn tex_i, sampler_i;
  filter_one_fn active;
  filter_two_fn bind;
  unsigned long long set[18], sampler_set[18], min_filter[6], binds[18], never_binds, both, float_calls, int_calls;
  unsigned int unit, bound[FILTER_UNITS][4];
  unsigned int frame;
  struct {
    unsigned char value, mixed;
    unsigned int high, low;
  } tex[FILTER_TEXTURES];
} g_filter = {.frame = 1};

static int filter_target(unsigned int target) {
  return target == 0x0DE1 ? 0 : target == 0x806F ? 1 : target == 0x8513 ? 2 : target == 0x8C1A ? 3 : -1;
}

static void filter_note(unsigned int target, unsigned int name, int value) {
  if (name == 0x2801) {
    const int at = value == 0x2600 ? 0 : value == 0x2601 ? 1 : value >= 0x2700 && value <= 0x2703 ? 2 + value - 0x2700 : -1;
    if (at >= 0) g_filter.min_filter[at]++;
  }
  if (name != 0x84FE) return;
  const int v = value < 0 ? 0 : value > 17 ? 17 : value;
  g_filter.set[v]++;
  const int kind = filter_target(target);
  if (kind < 0 || g_filter.unit >= FILTER_UNITS) return;
  const unsigned int t = g_filter.bound[g_filter.unit][kind];
  if (!t || t >= FILTER_TEXTURES) return;
  if (v > 1) g_filter.tex[t].high = g_filter.frame;
  else g_filter.tex[t].low = g_filter.frame;
  if (g_filter.tex[t].high == g_filter.tex[t].low) {
    g_filter.both++;
    g_filter.tex[t].mixed = 1;
  }
  g_filter.tex[t].value = (unsigned char)v;
}

static void BRIDGE_MS filter_tex_f(unsigned int target, unsigned int name, float value) {
  g_filter.float_calls++;
  filter_note(target, name, (int)value);
  g_filter.tex_f(target, name, value);
}

static void BRIDGE_MS filter_tex_i(unsigned int target, unsigned int name, int value) {
  g_filter.int_calls++;
  filter_note(target, name, value);
  g_filter.tex_i(target, name, value);
}

static void BRIDGE_MS filter_sampler_f(unsigned int sampler, unsigned int name, float value) {
  if (name == 0x84FE) g_filter.sampler_set[value < 0 ? 0 : value > 17 ? 17 : (int)value]++;
  g_filter.sampler_f(sampler, name, value);
}

static void BRIDGE_MS filter_sampler_i(unsigned int sampler, unsigned int name, int value) {
  if (name == 0x84FE) g_filter.sampler_set[value < 0 ? 0 : value > 17 ? 17 : value]++;
  g_filter.sampler_i(sampler, name, value);
}

static void BRIDGE_MS filter_active(unsigned int unit) {
  g_filter.unit = unit - 0x84C0;
  g_filter.active(unit);
}

static void BRIDGE_MS filter_bind(unsigned int target, unsigned int texture) {
  const int kind = filter_target(target);
  if (kind >= 0 && g_filter.unit < FILTER_UNITS) g_filter.bound[g_filter.unit][kind] = texture;
  if (texture && texture < FILTER_TEXTURES) {
    if (g_filter.tex[texture].value) g_filter.binds[g_filter.tex[texture].value]++;
    else g_filter.never_binds++;
  }
  g_filter.bind(target, texture);
}

static void* filter_lookup(const char* name) {
  void* const found = lookup_gl(name);
  if (!found) return found;
#define FILTER_TAKE(which, slot, type, mine) \
  if (!strcmp(name, which)) {                \
    g_filter.slot = (type)found;             \
    return (void*)mine;                      \
  }
  FILTER_TAKE("glTexParameterf", tex_f, filter_float_fn, filter_tex_f)
  FILTER_TAKE("glTexParameteri", tex_i, filter_int_fn, filter_tex_i)
  FILTER_TAKE("glSamplerParameterf", sampler_f, filter_float_fn, filter_sampler_f)
  FILTER_TAKE("glSamplerParameteri", sampler_i, filter_int_fn, filter_sampler_i)
  FILTER_TAKE("glActiveTexture", active, filter_one_fn, filter_active)
  FILTER_TAKE("glBindTexture", bind, filter_two_fn, filter_bind)
#undef FILTER_TAKE
  return found;
}

static void filter_after_swap(void) {
  if (g_filter.frame++ % 900 != 0) return;
  static float most;
  filter_get_fn get = (filter_get_fn)lookup_gl("glGetFloatv");
  if (!most && get) get(0x84FF, &most);
  char sets[256] = "", samplers[128] = "", binds[256] = "";
  unsigned int at8 = 0, at1 = 0, mixed = 0;
  for (int v = 0; v < 18; v++) {
    const size_t a = strlen(sets), b = strlen(samplers), c = strlen(binds);
    if (g_filter.set[v]) snprintf(sets + a, sizeof sets - a, " %d:%llu", v, g_filter.set[v]);
    if (g_filter.sampler_set[v]) snprintf(samplers + b, sizeof samplers - b, " %d:%llu", v, g_filter.sampler_set[v]);
    if (g_filter.binds[v]) snprintf(binds + c, sizeof binds - c, " %d:%llu", v, g_filter.binds[v]);
  }
  for (unsigned int t = 0; t < FILTER_TEXTURES; t++) {
    at8 += g_filter.tex[t].value > 1;
    at1 += g_filter.tex[t].value == 1;
    mixed += g_filter.tex[t].mixed;
  }
  fprintf(stderr,
          "  [gl filter] frame %u: the driver's most %g; TEXTURE_MAX_ANISOTROPY set on textures%s, on samplers%s; textures left above 1: %u, at 1: %u; "
          "set both above 1 and to 1 within a frame: %llu times on %u textures; binds by the texture's value%s, never set: %llu; min filter nearest "
          "%llu linear %llu mip nn %llu ln %llu nl %llu ll %llu; glTexParameterf seen %llu times in all, glTexParameteri %llu\n",
          g_filter.frame - 1, most, sets[0] ? sets : " never", samplers[0] ? samplers : " never", at8, at1, g_filter.both, mixed,
          binds[0] ? binds : " none", g_filter.never_binds, g_filter.min_filter[0], g_filter.min_filter[1], g_filter.min_filter[2],
          g_filter.min_filter[3], g_filter.min_filter[4], g_filter.min_filter[5], g_filter.float_calls, g_filter.int_calls);
}
