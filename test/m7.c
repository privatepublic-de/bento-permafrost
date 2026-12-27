// The engine under stress, for tools/m7bench.py: runs in the Cortex-M7 emulator, and natively as
// the reference. Loud bursts with new notes, short grains, all intervals, Grab four times a second.
#include "../src/permafrost/permafrost_engine.h"
static struct { pf_engine e; } u;
#ifndef LIVE
#define LIVE 0     // 1: the global version, with its memory full
#endif
#if LIVE
pf_big sdram __attribute__((aligned(32)));
#define pf_init pf_init_big
#else
pf_mem sdram __attribute__((aligned(32)));
#endif
float il[128], ir[128];
static uint32_t seed, blocks;
#ifndef SILENT
#define SILENT 0   // 1: nothing comes in, the settings a new instance has
#endif
__attribute__((used)) void m7_init(void) {
  pf_init(&u.e, &sdram); seed = 1; blocks = 0;
  u.e.c.p = (pf_params){ 1.0f, 0.1f, 0.9f, 0.5f, 0.8f, 1.0f, -.1f, .75f, 0 };
#if LIVE
  // every slot in use, so that the search is as long as it gets
  u.e.c.p.mix = .5f; u.e.c.used = PF_BIGSLOTS;
  for (int i = 0; i < PF_BIGSLOTS; i++) { sdram.order[i] = (uint8_t)i; sdram.span[i] = 1; }
#endif
  if (SILENT) u.e.c.p = (pf_params){ 0.5f, 0.45f, 0.6f, 0.5f, 0.8f, 0.25f, -.1f, .75f, 0 };
}
__attribute__((used)) void m7_block(void) {
  const float *t = pf_sin_q; uint32_t b = blocks++;
  float on = !SILENT && b % 70 < 40 ? 0.25f : 0.0f, f = (float)(1 + b / 70 % 5) * 0.0031f;
  for (int i = 0; i < 128; i++) {
    float n = (float)(int32_t)pf_next(&seed) * 5e-11f, x = pf_sine(t, f * (float)((b % 70) * 128 + (uint32_t)i));
    il[i] = on * (x + n); ir[i] = on * (x - n);
  }
  if (!SILENT && b % 94 == 93) u.e.c.grab = 1;
}
__attribute__((used)) void m7_process(void) { pf_process(&u.e, il, ir, il, ir, 128); }
__attribute__((used)) int m7_task(void) { return u.e.c.task; }
// One hop's steps, one at a time, to compare what each claims to cost with what it does.
__attribute__((used)) void m7_hop(void) { pf_hop(&u.e); }
__attribute__((used)) int m7_step(void) { return pf_step(&u.e); }
#ifdef __arm__
void *memset(void *d, int c, size_t n) { uint32_t *p = d; uint32_t w = (uint8_t)c * 0x01010101u; for (; n >= 4; n -= 4) *p++ = w; uint8_t *q = (uint8_t *)p; while (n--) { *q++ = (uint8_t)c; __asm__(""); } return d; }
void *memcpy(void *d, const void *s, size_t n) { uint8_t *p = d; const uint8_t *q = s; while (n--) { *p++ = *q++; __asm__(""); } return d; }
void *memmove(void *d, const void *s, size_t n) { uint8_t *p = d; const uint8_t *q = s; if (p < q) return memcpy(d, s, n); while (n--) { p[n] = q[n]; __asm__(""); } return d; }
#else
#include <stdio.h>
#include <stdlib.h>
int main(int n, char **v) { m7_init(); for (int k = n > 1 ? atoi(v[1]) : 0; k > 0; k--) { m7_block(); m7_process(); fwrite(il, 4, 128, stdout); fwrite(ir, 4, 128, stdout); } return 0; }
#endif
