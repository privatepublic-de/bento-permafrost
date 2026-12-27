// Permafrost engine: a frozen, slowly shifting soundscape that follows a live signal.
// Plain C99, no SDK and no libm needed, so the desktop tests build exactly this code.
//
// Compact redesign of the Axoloti object ambient/permafrost (5 MB, worker thread) for a plugin
// that gets 64 KB and only runs inside the audio callback:
//   - runs at 12 kHz inside (a 4096 window is 341 ms, a hop 171 ms; sound up to 5.2 kHz)
//   - spectra are stored as 8-bit log magnitudes, coarser towards the top
//   - the memory thins out with age: old frames merge in pairs, band by band, the louder one wins
//   - each band keeps its own copy of the snippet it plays, so the memory can move on underneath
//   - one channel is made; the right one is that through an allpass, which only turns the phases
//   - on the Bento every 32 bytes from the buffer cost more than 200 cycles, so the transforms work
//     on 16-bit floats and pass through the buffer only twice
//   - the work of a hop is cut into small steps and spread over the audio blocks
#ifndef PERMAFROST_ENGINE_H
#define PERMAFROST_ENGINE_H
#if defined(__arm__) && defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("O3", "no-math-errno", "no-sched-pressure")
// A third less load than with the SDK's -O2, for 10 KB more code. The last one keeps the compiler from
// lining up additions so that each has to wait for the one before.
#endif
#include <stdint.h>
#include <string.h>
#include "permafrost_tables.h"

#define PF_BYTES   65536          // everything, must stay within a track insert's buffer
#ifndef PF_DECIM
#define PF_DECIM   4              // 3: 16 kHz inside, 256 ms window, up to 7 kHz. 4: 12 kHz, 341 ms, 5.2 kHz
#endif
#define PF_RATE    (48000.0f / PF_DECIM)
#define PF_N       4096           // window
#define PF_H       (PF_N / 2)     // hop
#define PF_M       (PF_N / 2)     // complex FFT size (real signals are packed)
#define PF_BINS    1792           // 7/16 of the rate
#define PF_CELLS   896            // stored values per spectrum
#define PF_NB      (18 - PF_DECIM)             // half-octave bands, so an octave is exactly 2 bands
#define PF_RING    (PF_N + 512)
#define PF_DTAPS   (PF_DECIM == 3 ? 16 : 24)           // decimator
#define PF_DELAY   331            // stereo delay at the inner rate, 28 ms
#define PF_UTAPS   6              // interpolator, per phase
#define PF_HOPSEC  (PF_H / PF_RATE)
#define PF_GATE    0.12f          // band energy below this counts as silence

enum { PF_UNISON, PF_OCT_DOWN, PF_OCT_UP, PF_FIFTH, PF_SEVENTH, PF_NINTH };
static const float pf_ratio[6] = { 1.0f, 0.5f, 2.0f, 2.9966142f, 3.5635949f, 4.4898482f };
static const float pf_bands_up[6] = { 0, -2.0f, 2.0f, 3.1666667f, 3.6666667f, 4.3333333f };

typedef struct { float g, e; int iv; } pf_grain;
typedef struct { pf_grain cur, nxt; float xf, xinc, hold; int sel; } pf_band;   // sel: latch of cur
typedef union { float f; uint32_t u; } pf_pair;   // a complex number as two 16-bit floats

typedef struct {   // memory, grain, follow, focus, spread, mix: 0..1; shimmer, tone: -1..1
  float memory, grain, follow, focus, spread, shimmer, tone, mix;
  int freeze;
} pf_params;

// The buffer: big, slow, and full of rubbish when the plugin starts. The SDK forbids clearing it in
// one go, so everything here is written before it is read (see `filled`, `live`, `tailok`, `used`).
typedef struct {
  pf_pair work[PF_M];
  // 256 bytes between work and the rest: the outer transforms use 16 stretches of work and of a
  // signal at once, which must not compete for the same few places in the data cache.
  float gap[64];
  int16_t ring[PF_RING];
  int16_t out[2][PF_H], tail[PF_H], del[512];
  uint8_t latch[2][PF_M];             // the spectra being played: current and next, all bands; see PF_AT
  pf_band band[PF_NB];
  uint8_t order[32]; uint16_t span[32];   // memory slots, newest first; how many hops each stands for
} pf_fixed;

#define PF_SLOTSIZE (PF_CELLS + PF_NB * sizeof(float))
#define PF_SLOTS    ((PF_BYTES - (int)sizeof(pf_fixed)) / (int)PF_SLOTSIZE)

typedef struct {
  pf_pair work[PF_M];                   // same members as pf_fixed, then as many slots as fit
  float gap[64];
  int16_t ring[PF_RING];
  int16_t out[2][PF_H], tail[PF_H], del[512];
  uint8_t latch[2][PF_M];
  pf_band band[PF_NB];
  uint8_t order[32]; uint16_t span[32];
  float eb[PF_SLOTS][PF_NB];
  uint8_t hist[PF_SLOTS][PF_CELLS];
} pf_mem;

// The same with more slots, for a Live FX, which gets four times the buffer. order and span move to the end.
#define PF_BIGBYTES 262144
#define PF_BIGSLOTS ((PF_BIGBYTES - (int)sizeof(pf_fixed)) / ((int)PF_SLOTSIZE + 3))
typedef struct {
  pf_fixed fixed;
  float eb[PF_BIGSLOTS][PF_NB];
  uint8_t hist[PF_BIGSLOTS][PF_CELLS];
  uint16_t span[PF_BIGSLOTS];
  uint8_t order[PF_BIGSLOTS];
} pf_big;
typedef char pf_bigfits[sizeof(pf_big) <= PF_BIGBYTES && PF_BIGSLOTS <= 255 ? 1 : -1];
typedef char pf_fits[sizeof(pf_mem) <= PF_BYTES && PF_SLOTS >= 10 && PF_SLOTS <= 32 ? 1 : -1];

// The state: small and fast. Everything touched for every sample lives here.
typedef struct {
  pf_mem *m;                          // work to span; the slots are found through these:
  float (*eb)[PF_NB]; uint8_t (*hist)[PF_CELLS]; uint8_t *order; uint16_t *span;
  int slots;
  float range;                        // Memory reaches back 0.17 s to 2^range times that
  int keep;                           // 1: the input stays at full level, mix is that of the effect alone
  pf_params p;
  float dcoef[PF_DECIM][6], ucoef[PF_DECIM][PF_UTAPS];
  float dsum[6], ul[PF_UTAPS], ur[PF_UTAPS];   // ul, ur: the last output at the inner rate, oldest first
  float corr, power, side, comp;      // how the input channels relate, and how they are added
  float width, turn, low;             // stereo: how much, allpass coefficient, low-passed output
  float mixs;
  float level, levelto;               // of the effect: now, and at the end of the next block
  float gain[PF_NB][2];               // of a band, for each latch
  int16_t edge[PF_NB + 1];            // first bin of each band
  int phase, dp, dfill;
  int wpos, pos, play;                // ring write position, position in the hop, outl being played
  int filled;                         // samples in the ring that are really ours
  int started, live, tailok;                  // out and tail hold sound
  int spent, sofar, from, left, at;                          // cost of the irregular work in the current step
  int task, i, l, b, done, frozen, grab, clear, all;
  int loadat, skip, reach, used;
  uint32_t rng;
  uint32_t forced;                    // steps that did not fit in their hop (tests want 0)
} pf_core;
typedef struct { pf_core c; } pf_engine;
typedef char pf_small[sizeof(pf_engine) <= 1024 ? 1 : -1];

// ---- small maths ------------------------------------------------------------------------------

typedef union { float f; int32_t i; } pf_bits;

static inline float pf_sqrt(float x) { return __builtin_sqrtf(x); }
static inline float pf_sq(float x) { return x * x; }
static inline float pf_clamp(float x, float a, float b) { return __builtin_fminf(__builtin_fmaxf(x, a), b); }   // NaN gives a

static float pf_exp2(float x) {
  int i = (int)x; if (x < (float)i) i--;
  float t = (x - (float)i) * 0.69314718f;
  float p = 1.0f + t * (1.0f + t * (0.5f + t * (0.16666667f + t * (0.041666667f + t * 0.0083333333f))));
  pf_bits u; u.i = (i + 127) << 23;
  return p * u.f;
}

static uint32_t pf_next(uint32_t *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }
static float pf_frnd(pf_core *c) { return (float)(pf_next(&c->rng) >> 8) * (1.0f / 16777216.0f); }

static inline void pf_sincos(const float *t, unsigned p, float *s, float *co) {   // p: 4096 per turn
  unsigned i = p & 1023, odd = 0u - ((p >> 10) & 1u);       // no branches: the phases are random
  unsigned j = (i & ~odd) | ((1024u - i) & odd);
  pf_bits a, b; a.f = t[j]; b.f = t[1024u - j];
  a.i ^= (int32_t)((p << 20) & 0x80000000u);
  b.i ^= (int32_t)(((p + 1024u) << 20) & 0x80000000u);
  *s = a.f; *co = b.f;
}

static float pf_sine(const float *t, float turns) {   // any phase, interpolated
  turns -= (float)(int)turns; if (turns < 0) turns += 1.0f;
  float x = turns * 4096.0f; unsigned i = (unsigned)x; float f = x - (float)i, s0, s1, d;
  pf_sincos(t, i, &s0, &d); pf_sincos(t, i + 1, &s1, &d);
  return s0 + f * (s1 - s0);
}

// ---- stored spectra ---------------------------------------------------------------------------

// Bins below 1.75 kHz are kept one by one, then in pairs, above 3.5 kHz in fours.
static inline int pf_cell(int k) { return k < 448 ? k : k < 896 ? 448 + ((k - 448) >> 1) : 672 + ((k - 896) >> 2); }
static inline int pf_width(int k) { return k < 448 ? 1 : k < 896 ? 2 : 4; }

// Where bin k is kept in the latches and in the magnitudes: bins 16 apart are neighbours, because
// that is how the transforms read them.
#define PF_AT(k) (((k) & 15) * 128 + ((k) >> 4))

static inline uint8_t pf_encode(float power) {   // 8 steps an octave, 0.38 dB; 0 is silence
  pf_bits u; u.f = power;
  int v = ((u.i >> 23) - 115) * 8 + pf_eighths[(u.i >> 17) & 63];
  return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}
static inline float pf_decode(unsigned v) { return pf_level[v]; }   // magnitude

// ---- memory -----------------------------------------------------------------------------------

// Returns a free slot. The memory keeps its newest frames as they are; further back, neighbours
// merge into frames that stand for 2, 4, 8... hops. A merged frame takes each band from whichever
// was louder, so short notes survive.
static int pf_slot(pf_engine *e) {
  pf_core *c = &e->c;
  if (c->used < c->slots) return c->used;       // slots fill up in order
  int n = c->used, at = -1;
  for (int i = 0; i < n && at < 0; ) {          // first generation with more than 3 members
    int j = i; while (j < n && c->span[j] == c->span[i]) j++;
    if (j - i > 3 && c->span[i] < 64) at = j - 2;
    i = j;
  }
  int s;
  if (at < 0) { s = c->order[n - 1]; }          // full: forget the oldest
  else {
    int keep = c->order[at]; s = c->order[at + 1];
    for (int b = 0; b < PF_NB; b++) if (e->c.eb[s][b] > e->c.eb[keep][b]) {
      int c0 = pf_cell(c->edge[b]), c1 = pf_cell(c->edge[b + 1]);
      memcpy(&e->c.hist[keep][c0], &e->c.hist[s][c0], (size_t)(c1 - c0));
      e->c.eb[keep][b] = e->c.eb[s][b];
    }
    c->span[at] = (uint16_t)(2 * c->span[at]);
    for (int i = at + 1; i < n - 1; i++) { c->order[i] = c->order[i + 1]; c->span[i] = c->span[i + 1]; }
  }
  c->used = n - 1;
  return s;
}

static void pf_push(pf_core *c, int slot) {
  for (int i = c->used; i > 0; i--) { c->order[i] = c->order[i - 1]; c->span[i] = c->span[i - 1]; }
  c->order[0] = (uint8_t)slot; c->span[0] = 1; c->used++;
}

// Energy a snippet for band b would draw on. Intervals that aren't whole octaves read across two bands.
static float pf_energy(const float *e, int b, int iv) {
  float p = (float)b - pf_bands_up[iv];
  if (p < 0 || p > (float)(PF_NB - 1)) return 0;
  int i = (int)p; float fr = p - (float)i;
  return fr > 0 ? (1.0f - fr) * e[i] + fr * e[i + 1] : e[i];
}

// ---- choosing snippets ------------------------------------------------------------------------

static float pf_ramp(float x, float a, float b) { return x <= a ? 0.0f : x >= b ? 1.0f : (x - a) / (b - a); }

// Shimmer to the right: octaves over the first quarter, then 5ths, 7ths and 9ths join in, one per
// quarter. To the left: octaves down. Each interval also fades in by level.
static int pf_interval(pf_core *c, int b, float *level) {
  float sh = c->p.shimmer;
  *level = 1.0f;
  if (sh < 0) {
    if (pf_frnd(c) >= -0.75f * sh || b < 1 || b + 2 >= PF_NB) return PF_UNISON;
    *level = 0.2f + 0.8f * pf_ramp(-sh, 0, 0.5f);
    return PF_OCT_DOWN;
  }
  float w[4] = { pf_ramp(sh, 0, 0.25f), pf_ramp(sh, 0.25f, 0.5f), 0.8f * pf_ramp(sh, 0.5f, 0.75f), 0.8f * pf_ramp(sh, 0.75f, 1.0f) };
  if (pf_frnd(c) >= 0.5f * w[0] + 0.3f * pf_ramp(sh, 0.25f, 1.0f)) return PF_UNISON;
  float x = pf_frnd(c) * (w[0] + w[1] + w[2] + w[3]);
  int i = 0;
  while (i < 3 && x >= w[i]) { x -= w[i]; i++; }
  int iv = PF_OCT_UP + i;
  if (b < 4 || (float)b - pf_bands_up[iv] < 1.0f) return PF_UNISON;
  *level = 0.2f + 0.8f * w[i];
  return iv;
}


// Copies band b of a stored spectrum to where it is played from, moving every peak to ratio x its
// frequency (peaks keep their width; stretching would blur the higher intervals).
static void pf_latch(pf_core *c, const uint8_t *h, int b, int iv, uint8_t *dst) {
  int e0 = c->edge[b], e1 = c->edge[b + 1];
  int n = e1 - e0;   // lines written, in up to 16 rows; lines read
  c->spent += 1500 + 9 * n + 345 * (n < 16 ? n : 16) * (1 + (n >> 9)) + 230 * (1 + (n >> 5));
  if (iv == PF_UNISON) { for (int k = e0; k < e1; k++) dst[PF_AT(k)] = h[pf_cell(k)]; return; }
  for (int k = e0; k < e1; k++) dst[PF_AT(k)] = 0;
  float ratio = pf_ratio[iv], inv = 1.0f / ratio;
  int i0 = (int)((float)(e0 - 3) * inv) - 1, i1 = (int)((float)(e1 + 3) * inv) + 2;
  if (i0 < 2) i0 = 2;
  if (i1 > PF_BINS - 3) i1 = PF_BINS - 3;
  c->spent += 26 * (i1 - i0 + 1);
  uint8_t m[5];
  for (int j = 0; j < 4; j++) m[j + 1] = h[pf_cell(i0 - 2 + j)];
  for (int i = i0; i <= i1; i++) {
    m[0] = m[1]; m[1] = m[2]; m[2] = m[3]; m[3] = m[4]; m[4] = h[pf_cell(i + 2)];
    if (!(m[2] > m[1] && m[2] >= m[3])) continue;
    c->spent += 110;
    float a = (float)m[1], p = (float)m[2], z = (float)m[3];   // parabola through the log values
    float d = 0.5f * (a - z) / (a - 2.0f * p + z);
    int j = (int)(((float)i + d) * ratio - d + 0.5f) - 2;
    for (int o = 0; o < 5; o++) if (j + o >= e0 && j + o < e1) {
      int wd = pf_width(j + o), k = (j + o) & ~(wd - 1);
      if (m[o] > dst[PF_AT(k)]) for (int n = 0; n < wd; n++) dst[PF_AT(k + n)] = m[o];
    }
  }
}

static void pf_pick(pf_engine *e, int b, int newest) {
  pf_core *c = &e->c; pf_band *B = &c->m->band[b]; pf_grain *g = &B->nxt;
  g->g = g->e = 0; g->iv = 0;
  if (!c->used) return;
  float level;
  g->iv = pf_interval(c, b, &level);
  int s = c->order[0];
  if (!newest) {
    // Best of 3 random moments, leaning to the recent past. Taking the loudest skips the gaps
    // between notes, so the cloud only thins out once the whole memory span is quiet.
    float best = -1.0f;
    for (int t = 0; t < 3; t++) {
      float r = pf_frnd(c);
      int age = (int)((float)c->reach * r * pf_sqrt(r) + 0.5f), i = 0;
      while (i < c->used - 1 && age >= c->span[i]) { age -= c->span[i]; i++; }
      float en = pf_energy(e->c.eb[c->order[i]], b, g->iv) * (1.0f - 0.5f * r);
      if (en > best) { best = en; s = c->order[i]; }
    }
  }
  g->g = level * pf_exp2((pf_frnd(c) - 0.5f) * c->p.spread);     // +-3 dB
  g->e = pf_energy(e->c.eb[s], b, g->iv);
  pf_latch(c, e->c.hist[s], b, g->iv, c->m->latch[1 - B->sel]);
}

static void pf_promote(pf_core *c, int b) {   // next becomes current
  c->m->band[b].cur = c->m->band[b].nxt;
  c->m->band[b].sel ^= 1;
}

static void pf_schedule(pf_engine *e, int b) {
  pf_core *c = &e->c; pf_band *B = &c->m->band[b];
  float dur = 0.35f * pf_exp2(c->p.grain * 5.0f) / PF_HOPSEC, fo = c->p.follow;
  if (B->xinc > 0) {
    B->xf += B->xinc;
    if (B->xf >= 1.0f) { pf_promote(c, b); B->xf = 0; B->xinc = 0; }
  } else B->hold -= 1.0f;

  int jump = c->all;
  if (!c->frozen && fo > 0.02f && c->used) {
    // compare in the band the snippet was taken from, or a transposed one would retrigger forever
    float thr = pf_exp2((2.0f + 22.0f * (1.0f - fo)) * 0.33219281f);
    float now = pf_energy(e->c.eb[c->order[0]], b, B->cur.iv);
    float have = B->cur.e * pf_sq(1.0f - B->xf) + (B->xinc > 0 ? B->nxt.e * pf_sq(B->xf) : 0.0f);
    if (now > PF_GATE && now > thr * have) jump = 1;
  }
  if (jump) {
    pf_pick(e, b, 1);
    pf_promote(c, b); B->xf = 0; B->xinc = 0;     // the overlapping windows do the fade
    B->hold = dur * (0.5f + 0.5f * pf_frnd(c));
  } else if (B->xinc == 0 && B->hold <= 0) {
    float d = dur * (0.6f + 0.8f * pf_frnd(c));
    pf_pick(e, b, 0);
    B->xf = 0; B->xinc = d > 2.0f ? 2.0f / d : 1.0f;
    B->hold = d * 0.5f;
    // a silent band must not sit through a long fade or hold: it would miss the next sound
    if (B->cur.e < PF_GATE) B->xinc = 1.0f;
    if (B->nxt.e < PF_GATE) B->hold = 0;
  }
}

// ---- transform --------------------------------------------------------------------------------

// 16-bit floats: the noise they add is 70 dB below the signal, whatever its level.
#if defined(__arm__)
static inline void pf_get(pf_pair x, float *a, float *b) {
  __asm__("vcvtb.f32.f16 %0, %1" : "=t"(*a) : "t"(x.f));
  __asm__("vcvtt.f32.f16 %0, %1" : "=t"(*b) : "t"(x.f));
}
static inline pf_pair pf_put(float a, float b) {
  pf_pair x;
  __asm__("vcvtb.f16.f32 %0, %1\n\tvcvtt.f16.f32 %0, %2" : "=&t"(x.f) : "t"(a), "t"(b));
  return x;
}
#else
static inline float pf_from16(uint32_t h) {
  pf_bits u; uint32_t e = h & 0x7c00;
  if (e == 0) u.f = (float)(h & 0x3ff) * (1.0f / 16777216.0f);
  else u.i = (int32_t)(((h & 0x7fff) << 13) + (e == 0x7c00 ? 224u << 23 : 112u << 23));
  u.i = (int32_t)((uint32_t)u.i | (h & 0x8000) << 16);
  return u.f;
}
static inline uint32_t pf_to16(float x) {   // rounds to the nearest, ties to even
  pf_bits u; u.f = x; uint32_t i = (uint32_t)u.i, sign = i >> 16 & 0x8000; i &= 0x7fffffff;
  if (i > 0x7f800000) return sign | 0x7e00;
  if (i >= 0x477ff000) return sign | 0x7c00;
  if (i < 0x38800000) { u.i = (int32_t)i; u.f += 0.5f; return sign | ((uint32_t)u.i - 0x3f000000u); }
  i -= 112u << 23;
  return sign | ((i + 0xfff + (i >> 13 & 1)) >> 13);
}
static inline void pf_get(pf_pair x, float *a, float *b) { *a = pf_from16(x.u & 0xffff); *b = pf_from16(x.u >> 16); }
static inline pf_pair pf_put(float a, float b) { pf_pair x; x.u = pf_to16(a) | pf_to16(b) << 16; return x; }
#endif

// The transform of PF_M = 16 * 128 complex values, with bin k = r + 16 k', time n = 128 m + j:
//   forward   for each j, 16 points over m, turned by j r / 2048; then for each r a block of 128 over j
//   inverse   for each r a block of 128 over k'; then for each j, 16 points over r
// Each half is one sweep through work[]. A block is 512 bytes and is itself done as 16 * 8 points.
// Bin k is at work[PF_BIN(k)] in between. The inverse is the forward transform with real and
// imaginary parts swapped, which happens on the way into and out of work[].
#define PF_IN(kk) (8 * ((kk) & 15) + ((kk) >> 4))          // bin k' within its block
#define PF_BIN(k) (128 * ((k) & 15) + PF_IN((k) >> 4))
#define PF_P16(r) ((((r) & 3) << 2) | ((r) >> 2))          // where pf_dft16 leaves result r

// (a + i b) (c - i s): turned back by the angle of (c, s)
#define PF_TURN(a, b, c, s) { float a_ = a; a = a_ * (c) + b * (s); b = b * (c) - a_ * (s); }
// (c, s) one step of (c1, s1) further round
#define PF_NEXT(c, s, c1, s1) { float c_ = c; c = c_ * (c1) - s * (s1); s = s * (c1) + c_ * (s1); }

static inline void pf_four(float *a, float *b, float *c, float *d) {   // 4 points, results in order
  float pr = a[0] + c[0], pi = a[1] + c[1], qr = a[0] - c[0], qi = a[1] - c[1];
  float ur = b[0] + d[0], ui = b[1] + d[1], vr = b[1] - d[1], vi = d[0] - b[0];
  a[0] = pr + ur; a[1] = pi + ui; b[0] = qr + vr; b[1] = qi + vi;
  c[0] = pr - ur; c[1] = pi - ui; d[0] = qr - vr; d[1] = qi - vi;
}

static void pf_dft16(float *z) {
  const float h = 0.70710678f, c1 = 0.92387953f, s1 = 0.38268343f;
  pf_four(z, z + 8, z + 16, z + 24); pf_four(z + 2, z + 10, z + 18, z + 26);
  pf_four(z + 4, z + 12, z + 20, z + 28); pf_four(z + 6, z + 14, z + 22, z + 30);
#define PF_W(n, c, s) { float *q = z + 2 * (n), a = q[0], b = q[1]; q[0] = a * (c) + b * (s); q[1] = b * (c) - a * (s); }
#define PF_W45(n) { float *q = z + 2 * (n), a = q[0], b = q[1]; q[0] = h * (a + b); q[1] = h * (b - a); }
#define PF_W135(n) { float *q = z + 2 * (n), a = q[0], b = q[1]; q[0] = h * (b - a); q[1] = -h * (a + b); }
  PF_W(5, c1, s1) PF_W45(6) PF_W(7, s1, c1)
  PF_W45(9) { float a = z[20]; z[20] = z[21]; z[21] = -a; } PF_W135(11)
  PF_W(13, s1, c1) PF_W135(14) PF_W(15, -c1, -s1)
#undef PF_W
  pf_four(z, z + 2, z + 4, z + 6); pf_four(z + 8, z + 10, z + 12, z + 14);
  pf_four(z + 16, z + 18, z + 20, z + 22); pf_four(z + 24, z + 26, z + 28, z + 30);
}

static inline void pf_dft8(float *z) {      // results in order 0 2 4 6 1 3 5 7
  const float h = 0.70710678f;
  for (int i = 0; i < 8; i += 2) {
    float a = z[i], b = z[i + 1], c = z[i + 8], d = z[i + 9];
    z[i] = a + c; z[i + 1] = b + d; z[i + 8] = a - c; z[i + 9] = b - d;
  }
  PF_W45(5) { float a = z[12]; z[12] = z[13]; z[13] = -a; } PF_W135(7)
#undef PF_W45
#undef PF_W135
  pf_four(z, z + 2, z + 4, z + 6); pf_four(z + 8, z + 10, z + 12, z + 14);
}

// Reads 16 values `step` apart; the second one turns value r by r (c1, s1).
static inline void pf_read16(const pf_pair *w, int step, float *z) {
  for (float *end = z + 32; z < end; z += 4, w += 2 * step) { pf_get(w[0], z, z + 1); pf_get(w[step], z + 2, z + 3); }
}
static inline void pf_read16_turned(const pf_pair *w, int step, float *z, float c1, float s1) {
  float c = 1, s = 0;
  for (float *end = z + 32; z < end; z += 2, w += step) {
    float a, b; pf_get(*w, &a, &b);
    PF_TURN(a, b, c, s) z[0] = a; z[1] = b;
    PF_NEXT(c, s, c1, s1)
  }
}
// The other way: results of pf_dft16, in order, turned or not.
static inline void pf_write16(pf_pair *w, int step, const float *z) {
  for (int i = 0; i < 4; i++, z += 2, w += 4 * step) {
    w[0] = pf_put(z[0], z[1]); w[step] = pf_put(z[8], z[9]); w[2 * step] = pf_put(z[16], z[17]); w[3 * step] = pf_put(z[24], z[25]);
  }
}
static inline void pf_write16_turned(pf_pair *w, int step, const float *z, float c1, float s1) {
  float c = 1, s = 0;
  for (int i = 0; i < 4; i++, z -= 30) for (int k = 0; k < 4; k++, z += 8, w += step) {
    float a = z[0], b = z[1];
    PF_TURN(a, b, c, s) *w = pf_put(a, b);
    PF_NEXT(c, s, c1, s1)
  }
}

static void pf_block_fwd(pf_pair *w) {      // 128 points, time in order, bins as in PF_IN
  float z[32];
  for (int j = 0; j < 8; j++) {
    pf_read16(w + j, 8, z);
    pf_dft16(z);
    pf_write16_turned(w + j, 8, z, pf_sin_q[1024 - 32 * j], pf_sin_q[32 * j]);
  }
  for (int r = 0; r < 16; r++, w += 8) {
    for (int j = 0; j < 8; j++) pf_get(w[j], z + 2 * j, z + 2 * j + 1);
    pf_dft8(z);
    for (int k = 0; k < 4; k++) { w[2 * k] = pf_put(z[2 * k], z[2 * k + 1]); w[2 * k + 1] = pf_put(z[2 * k + 8], z[2 * k + 9]); }
  }
}

static void pf_block_inv(pf_pair *w) {      // the other way round: bins as in PF_IN, time in order
  float z[32]; pf_pair *v = w;
  for (int r = 0; r < 16; r++, v += 8) {
    float c1 = pf_sin_q[1024 - 32 * r], s1 = pf_sin_q[32 * r], c = 1, s = 0;
    for (int k = 0; k < 8; k++) pf_get(v[k], z + 2 * k, z + 2 * k + 1);
    pf_dft8(z);
    for (int j = 0; j < 4; j++) {
      float a = z[2 * j], b = z[2 * j + 1];
      PF_TURN(a, b, c, s) v[2 * j] = pf_put(a, b);
      PF_NEXT(c, s, c1, s1)
      a = z[2 * j + 8]; b = z[2 * j + 9];
      PF_TURN(a, b, c, s) v[2 * j + 1] = pf_put(a, b);
      PF_NEXT(c, s, c1, s1)
    }
  }
  for (int j = 0; j < 8; j++) {
    pf_read16(w + j, 8, z);
    pf_dft16(z);
    pf_write16(w + j, 8, z);
  }
}

// The outer 16 points. Forward: z holds times 128 m + j; writes column j of all blocks.
static inline void pf_outer_fwd(pf_pair *w, int j, float *z) {
  pf_dft16(z);
  pf_write16_turned(w + j, 128, z, pf_sin_q[1024 - 2 * j], pf_sin_q[2 * j]);
}
// Inverse: reads column j; time 128 m + j ends up at z + 2 * PF_P16(m).
static inline void pf_outer_inv(const pf_pair *w, int j, float *z) {
  pf_read16_turned(w + j, 128, z, pf_sin_q[1024 - 2 * j], pf_sin_q[2 * j]);
  pf_dft16(z);
}

// e^(i pi k / PF_M)
static inline void pf_twist(int k, float *s, float *co) {
  *s = pf_sin_q[k]; *co = pf_sin_q[1024 - k];
}

static inline int16_t pf_clip(float x) {   // soft saturation: random-phase peaks reach 4x RMS
  x = pf_clamp(x, -1.5f, 1.5f);
  return (int16_t)(32767.0f * x * (1.0f - 0.14814815f * x * x));
}

// ---- the work of one hop, in small steps --------------------------------------------------------

enum { PF_LOAD, PF_FWD, PF_STORE, PF_ENERGY, PF_PLAN, PF_SYN, PF_OUT, PF_IDLE };
// Costs are cycles on the Bento, about: see tools/m7bench.py. See tools/m7bench.py. PF_TOTAL is a usual hop: PF_PLAN
// varies, and what follows it (PF_REST, exactly) shares the time that is left.
#define PF_TOTAL 2050000
#define PF_REST  800000

static void pf_goto(pf_core *c, int task) { c->task = task; c->i = 0; c->b = 0; }

static void pf_gains(pf_core *c) {
  float tn = c->p.tone;
  for (int b = 0; b < PF_NB; b++) {
    const pf_band *B = &c->m->band[b];
    float db = (float)(b - 7) * tn * (tn < 0 ? 3.0f : 1.5f);
    if (db > 12.0f) db = 12.0f;
    // sqrt(8/3) undoes the Hann analysis window's power loss, sqrt(1/2) the sum of two channels
    float g = 1.6329932f * 0.70710678f / (float)PF_N * pf_exp2(db * 0.16609640f);
    float g1 = g * (1.0f - B->xf), g2 = B->xinc > 0 ? g * B->xf : 0.0f;
    c->gain[b][B->sel] = g1 * B->cur.g; c->gain[b][1 - B->sel] = g2 * B->nxt.g;
  }
}

static inline uint32_t pf_lcg(uint32_t r) { return r * 1664525u + 1013904223u; }

// The bins r, r + 16, r + 32... of the new spectrum: stored magnitudes, random phases.
static void pf_fill(pf_core *c, int r) {
  const uint8_t *h0 = c->m->latch[0] + 128 * r, *h1 = c->m->latch[1] + 128 * r;
  pf_pair *w = c->m->work + 128 * r;
  uint32_t x = c->rng, a16 = 1, c16 = 0;
  for (int i = 0; i < 16; i++) { c16 = pf_lcg(c16); a16 *= 1664525u; }     // 16 draws in one
  for (int i = 1; i < (r ? r : 16); i++) x = pf_lcg(x);
  int kk = 0, b = 0, last = (PF_BINS - 1 - r) >> 4;
  if (r < 2) { w[0] = pf_put(0, 0); kk = 1; if (r) x = x * a16 + c16; }     // bins 0 and 1
  while (kk <= last) {
    int k = r + 16 * kk;
    while (k >= c->edge[b + 1]) b++;
    int end = (c->edge[b + 1] - r + 15) >> 4;
    float g0 = c->gain[b][0], g1 = c->gain[b][1];
    for (; kk < end; kk++) {
      float m = 0, s, co;
      if (g0 > 0) m = g0 * pf_decode(h0[kk]);
      if (g1 > 0) m += g1 * pf_decode(h1[kk]);
      pf_sincos(pf_sin_q, x >> 20, &s, &co);
      w[PF_IN(kk)] = pf_put(m * co, m * s);
      x = x * a16 + c16;
    }
  }
  for (; kk < 128; kk++) w[PF_IN(kk)] = pf_put(0, 0);
}

// Packs the real signal's spectrum into a half-size complex one: bins r + 16 k' and their mirror images.
static void pf_join(pf_pair *work, int r) {
  int self = (r & 7) == 0;
  pf_pair *v = work + 128 * r, *y = work + 128 * ((16 - r) & 15);
  for (int kk = r ? 0 : 1; kk < (self ? 64 + (r == 0) : 128); kk++) {
    int k = r + 16 * kk;
    pf_pair *p = v + PF_IN(kk), *q = y + PF_IN(r ? 127 - kk : 128 - kk);
    if (k > PF_M / 2) { pf_pair *t = p; p = q; q = t; k = PF_M - k; }
    float p0, p1, q0, q1, s, co;
    pf_get(*p, &p0, &p1); pf_get(*q, &q0, &q1); pf_twist(k, &s, &co);
    float ar = p0 + q0, ai = p1 - q1, dr = p0 - q0, di = p1 + q1;
    float tr = -(dr * s + di * co), ti = dr * co - di * s;        // i e^(i t) (dr + i di)
    *p = pf_put(ai + ti, ar + tr);                                // swapped: the inverse follows
    *q = pf_put(ti - ai, ar - tr);
  }
}

// Unpacks the same pairs of bins of the analysis into magnitudes, kept as the upper half of a float.
static void pf_split(const pf_pair *work, uint16_t *mg, int r) {
  int self = (r & 7) == 0;
  const pf_pair *v = work + 128 * r, *y = work + 128 * ((16 - r) & 15);
  for (int kk = r ? 0 : 1; kk < (self ? 64 + (r == 0) : 128); kk++) {
    int k = r + 16 * kk, o = PF_M - k;
    pf_pair p = v[PF_IN(kk)], q = y[PF_IN(r ? 127 - kk : 128 - kk)];
    if (k > o) { pf_pair t = p; p = q; q = t; int n = k; k = o; o = n; }
    float p0, p1, q0, q1, s, co;
    pf_get(p, &p0, &p1); pf_get(q, &q0, &q1); pf_twist(k, &s, &co);
    float er = 0.5f * (p0 + q0), ei = 0.5f * (p1 - q1), or_ = 0.5f * (p0 - q0), oi = 0.5f * (p1 + q1);
    float tr = oi * co - or_ * s, ti = -(or_ * co + oi * s);      // -i e^(-i t) (or + i oi)
    pf_bits a, z;
    a.f = pf_sqrt(pf_sq(er + tr) + pf_sq(ei + ti)); z.f = pf_sqrt(pf_sq(er - tr) + pf_sq(ei - ti));
    mg[PF_AT(k)] = (uint16_t)(a.i >> 15); mg[PF_AT(o)] = (uint16_t)(z.i >> 15);
  }
  if (r == 0) mg[0] = 0;
}

static int pf_step(pf_engine *e) {   // returns its cost, 0 = nothing to do right now
  pf_core *c = &e->c; pf_pair *w = c->m->work;
  int cost = 1700;
  switch (c->task) {
    case PF_LOAD: {
      // Hann window, 1/2 - 1/2 cos, straight from the quarter wave; then the outer 16 points.
      const int16_t *x[16]; float half = 0.5f / 16384.0f; int mask = 0;
      for (int m = 0; m < 16; m++) {
        int n = 256 * m + 2 * c->i, r = c->loadat + n; if (r >= PF_RING) r -= PF_RING;
        x[m] = c->m->ring + r;
        if (n < c->skip || r + 16 > PF_RING) mask |= 1 << m;      // not all of it is there, in a row
      }
      for (int j = c->i; j < c->i + 8; j++) {
        float z[32];
        if (!mask) {
          for (int m = 0, o = 2 * (j - c->i); m < 4; m++) {        // m, m + 4, m + 8, m + 12: same place in the four quarters
            int at = 256 * m + 2 * j; const float *u = pf_sin_q + at, *t = pf_sin_q + 1024 - at;
            float a = half * t[0], b = half * t[-1], d = half * u[0], f = half * u[1], *y = z + 2 * m;
            y[0] = (half - a) * (float)x[m][o]; y[1] = (half - b) * (float)x[m][o + 1];
            y[8] = (half + d) * (float)x[m + 4][o]; y[9] = (half + f) * (float)x[m + 4][o + 1];
            y[16] = (half + a) * (float)x[m + 8][o]; y[17] = (half + b) * (float)x[m + 8][o + 1];
            y[24] = (half - d) * (float)x[m + 12][o]; y[25] = (half - f) * (float)x[m + 12][o + 1];
          }
        } else for (int m = 0; m < 16; m++) {
          int n = 256 * m + 2 * j, at = n & 1023, a = m >> 2;
          const float *t = a & 1 ? pf_sin_q + at : pf_sin_q + 1024 - at;
          float k = a == 0 || a == 3 ? -half : half, x0, x1;
          int r = c->loadat + n, r1 = r + 1; if (r >= PF_RING) r -= PF_RING; if (r1 >= PF_RING) r1 -= PF_RING;
          x0 = n < c->skip ? 0.0f : (float)c->m->ring[r]; x1 = n + 1 < c->skip ? 0.0f : (float)c->m->ring[r1];
          z[2 * m] = (half + k * t[0]) * x0;
          z[2 * m + 1] = (half + k * (a & 1 ? t[1] : t[-1])) * x1;
        }
        pf_outer_fwd(w, j, z);
      }
      cost = 21500;
      if ((c->i += 8) == 128) pf_goto(c, PF_FWD);
      break;
    }
    case PF_FWD: {
      // Blocks r and 16 - r, then the magnitudes of the bins in them: those are each other's mirror
      // images. They go where the output will be written later.
      int r = c->b, i = c->i++;
      if (i == 1 && (r & 7) == 0) i = c->i++;      // 0 and 8 are their own mirror images
      if (i < 2) { pf_block_fwd(w + 128 * (i ? 16 - r : r)); cost = 13000; break; }
      uint16_t *mg = (uint16_t *)c->m->out[1 - c->play];
      pf_split(w, mg, r);
      cost = (r & 7) == 0 ? 9000 : 18000;
      c->i = 0;
      if (++c->b > 8) {
        pf_goto(c, PF_STORE);
        c->l = -1;
      }
      break;
    }
    case PF_STORE: {
      if (c->l < 0) {      // merging two frames copies up to one spectrum
        cost = c->used < c->slots ? 4000 : 30000 + 40 * c->slots;
        c->l = pf_slot(e);
        break;
      }
      // focus: bins that don't stand out of their +-35 Hz neighbourhood (noise) are pushed down
      const uint16_t *mg = (const uint16_t *)c->m->out[1 - c->play];
      enum { R = 3 * PF_DECIM };
      float fo = c->p.focus, a[32 + 2 * R + 1], av[32], sum = 0;
      int k = c->i, wd = pf_width(k);
      for (int n = 0; n <= 32 + 2 * R; n++) {        // a[R + 1 + n] is bin k + n
        int q = k - R - 1 + n; pf_bits v; v.i = q < 0 ? 0 : mg[PF_AT(q)] << 15; a[n] = v.f;
      }
      for (int n = 0; n < 2 * R + 1; n++) sum += a[n];
      for (int n = 0; n < 32; n++) { sum += a[n + 2 * R + 1] - a[n]; av[n] = sum * (1.6f / (float)(2 * R + 1)); }
      for (int n = 0; n < 32; n++) {
        // g = r / (1 + r) with r = (m / average)^2; 1 / q by two Newton steps, as the divider is slow
        float m = a[R + 1 + n], mm = m * m, q = mm + av[n] * av[n] + 1e-12f; pf_bits y; y.f = q; y.i = 0x7ef311c7 - y.i;
        y.f *= 2.0f - q * y.f; y.f *= 2.0f - q * y.f;
        float g = mm * y.f; m *= 1.0f - fo + fo * g * g;
        av[n] = m * m;
      }
      uint8_t *h = &e->c.hist[c->l][pf_cell(k)];
      if (wd == 1) for (int n = 0; n < 32; n++) h[n] = pf_encode(av[n]);
      else if (wd == 2) for (int n = 0; n < 16; n++) h[n] = pf_encode((av[2 * n] + av[2 * n + 1]) * 0.5f);
      else for (int n = 0; n < 8; n++) h[n] = pf_encode((av[4 * n] + av[4 * n + 1] + av[4 * n + 2] + av[4 * n + 3]) * 0.25f);
      c->i += 32;
      cost = 5500;
      if (c->i >= PF_BINS) { c->task = PF_ENERGY; c->i = 0; c->b = 0; }
      break;
    }
    case PF_ENERGY: {
        // band energies come from what was stored, so they match what will be played
        int s = c->l;
        int b = c->b++;
          float en = 0;
          for (int k = c->edge[b]; k < c->edge[b + 1]; k += pf_width(k)) en += (float)pf_width(k) * pf_sq(pf_decode(e->c.hist[s][pf_cell(k)]));
          e->c.eb[s][b] = en;
        cost = 400 + 32 * (pf_cell(c->edge[b + 1]) - pf_cell(c->edge[b]));
        if (c->b >= PF_NB) { cost += 40 * c->used; pf_push(c, s); pf_goto(c, PF_PLAN); }
      break;
    }
    case PF_PLAN:
      if (c->b == 0) {
        c->all = c->grab; c->grab = 0;
        if (c->clear) {
          c->clear = 0; c->used = 0; c->all = 0;
          for (int b = 0; b < PF_NB; b++) { memset(&c->m->band[b].cur, 0, sizeof(pf_grain)); c->m->band[b].nxt = c->m->band[b].cur; c->m->band[b].xf = c->m->band[b].xinc = c->m->band[b].hold = 0; }
        }
        int total = 0; for (int i = 0; i < c->used; i++) total += c->span[i];
        float reach = 0.17f * pf_exp2(c->p.memory * c->range) / PF_HOPSEC;
        c->reach = reach < (float)(total - 1) ? (int)(reach + 0.5f) : total > 0 ? total - 1 : 0;
      }
      c->spent = 3000 + 12 * c->reach;
      pf_schedule(e, c->b);
      cost = c->spent;
      if (++c->b >= PF_NB) {
        c->rng = c->rng * 1664525u + 1013904223u; if (!c->rng) c->rng = 1;
        pf_gains(c);
        cost += 10000;
        pf_goto(c, PF_SYN);
        // From here on the work is known, so share out exactly that.
        c->from = c->done + cost; c->left = PF_REST; c->at = c->pos;
      }
      break;
    case PF_SYN: {
      // A pair of mirrored blocks at a time: make the bins, pack them, transform the blocks.
      int r = c->b, i = c->i++;
      if ((r & 7) == 0 && (i == 1 || i == 4)) i = c->i++;
      if (i < 2) { pf_fill(c, i ? 16 - r : r); cost = 14000; }
      else if (i == 2) { pf_join(w, r); cost = (r & 7) == 0 ? 5000 : 10000; }
      else if (i < 5) { pf_block_inv(w + 128 * (i == 4 ? 16 - r : r)); cost = 10000; }
      if (c->i > 4 || ((r & 7) == 0 && c->i > 3)) { c->i = 0; if (++c->b > 8) pf_goto(c, c->task + 1); }
      break;
    }
    case PF_OUT: {
      int16_t *o = c->m->out[1 - c->play], *t = c->m->tail;
      // sine windows at 50% overlap: random-phase frames add in power, and sin^2 + cos^2 = 1
      const float *si = pf_sin_q; float old = c->tailok ? 1.0f / 8192.0f : 0.0f;
      for (int j = c->i; j < c->i + 8; j++) {
        float z[32];
        pf_outer_inv(w, j, z);
        for (int m = 0; m < 8; m++) {
          int h = 128 * m + j, n = 2 * h; const float *a = z + 2 * PF_P16(m), *b = z + 2 * PF_P16(m + 8);
          float s0 = si[h], s1 = 0.5f * (s0 + si[h + 1]), c0 = si[1024 - h], c1 = 0.5f * (c0 + si[1023 - h]);
          o[n] = pf_clip((float)t[n] * old + s0 * a[1]);          // still swapped
          o[n + 1] = pf_clip((float)t[n + 1] * old + s1 * a[0]);
          t[n] = (int16_t)pf_clamp(c0 * b[1] * 8192.0f, -32767.0f, 32767.0f);
          t[n + 1] = (int16_t)pf_clamp(c1 * b[0] * 8192.0f, -32767.0f, 32767.0f);
        }
      }
      cost = 21000;
      if ((c->i += 8) == 128) pf_goto(c, c->task + 1);
      break;
    }
    default: return 0;
  }
  return cost;
}

static void pf_hop(pf_engine *e) {
  pf_core *c = &e->c;
  while (c->task != PF_IDLE) { c->forced++; int k = pf_step(e); if (!k) break; c->done += k; }
  if (c->started) c->live = c->tailok = 1;
  c->started = 1;
  c->play = 1 - c->play;
  c->sofar = c->done; c->pos = 0; c->done = 0;
  c->from = c->at = 0; c->left = PF_TOTAL;
  c->frozen = c->p.freeze;
  c->loadat = c->wpos - PF_N; if (c->loadat < 0) c->loadat += PF_RING;
  c->skip = PF_N - c->filled;
  pf_goto(c, c->frozen ? PF_PLAN : PF_LOAD);
}

// ---- audio ------------------------------------------------------------------------------------

static void pf_reset(pf_engine *e) {   // forget all sound, keep tables and parameters
  pf_core *c = &e->c;
  memset(c->dsum, 0, sizeof c->dsum); memset(c->ul, 0, sizeof c->ul); memset(c->ur, 0, sizeof c->ur);
  c->corr = c->power = 0; c->side = 1.0f; c->comp = 0.70710678f; c->width = -1.0f; c->turn = c->low = 0;
  memset(c->m->band, 0, sizeof c->m->band);
  c->phase = c->dp = c->dfill = 0;
  c->wpos = c->pos = c->play = 0; c->done = 0; c->frozen = 0; c->grab = c->clear = c->all = 0;
  c->filled = c->started = c->live = c->tailok = c->used = 0;
  c->rng = 0x1234567; c->mixs = -1.0f; c->level = c->levelto = 1.0f; c->forced = 0;
  pf_goto(c, PF_IDLE);
}

static void pf_setup(pf_engine *e) {
  pf_core *c = &e->c;
  c->edge[0] = 2;   // skip DC
  for (int b = 1; b <= PF_NB; b++) {
    int k = (int)(60.0f * pf_exp2((float)(b - 1) * 0.5f) * ((float)PF_N / PF_RATE));
    if (k > PF_BINS) k = PF_BINS;
    c->edge[b] = k & ~(pf_width(k < PF_BINS ? k : PF_BINS - 1) - 1);
  }
  // Hann-windowed sinc low-passes just below half the inner rate
  float sum = 0, us[PF_DECIM] = { 0 };
  for (int pass = 0; pass < 2; pass++) {
    int len = pass ? PF_DECIM * PF_UTAPS : PF_DTAPS;
    for (int i = 0; i < len; i++) {
      float x = (float)i - 0.5f * (float)(len - 1), u = ((float)i + 0.5f) / (float)len;
      float win = 0.5f - 0.5f * pf_sine(pf_sin_q, u + 0.25f);
      float v = win * pf_sine(pf_sin_q, x * (0.46f / PF_DECIM)) / x;
      if (pass) { c->ucoef[i % PF_DECIM][PF_UTAPS - 1 - i / PF_DECIM] = v; us[i % PF_DECIM] += v; }
      else { c->dcoef[(PF_DECIM - i % PF_DECIM) % PF_DECIM][i / PF_DECIM] = v; sum += v; }
    }
  }
  for (int i = 0; i < 6 * PF_DECIM; i++) c->dcoef[i / 6][i % 6] /= sum;
  for (int k = 0; k < PF_DECIM; k++) for (int i = 0; i < PF_UTAPS; i++) c->ucoef[k][i] /= us[k];
  pf_reset(e);
}

static void pf_init(pf_engine *e, pf_mem *m) {
  pf_core *c = &e->c;
  memset(e, 0, sizeof *e);
  c->m = m; c->eb = m->eb; c->hist = m->hist; c->order = m->order; c->span = m->span; c->slots = PF_SLOTS; c->range = 5.0f;
  pf_setup(e);
}

static void pf_init_big(pf_engine *e, pf_big *m) {   // Memory up to 38 s, and the input is left alone
  pf_core *c = &e->c;
  memset(e, 0, sizeof *e);
  c->m = (pf_mem *)(void *)&m->fixed; c->eb = m->eb; c->hist = m->hist; c->order = m->order; c->span = m->span; c->slots = PF_BIGSLOTS; c->range = 7.8f;
  c->keep = 1;
  pf_setup(e);
}

// Up to 8 samples at the inner rate, not across a multiple of 8: takes the filtered input, hands out
// what was made a hop ago. lr and pw are sums of 2 l r and l^2 + r^2 over the unfiltered input at
// those moments, good enough to tell how the channels relate.
static void pf_inner(pf_engine *e, int n, const float *in, float lr, float pw, float *ol, float *or_) {
  pf_core *c = &e->c;
  if ((c->wpos & 7) == 0) {          // things that change slowly
    // The input is left plus side * right. side is 1, but turns to -1 for channels in antiphase, which
    // would cancel; comp keeps the level, whether the channels are alike or not.
    float k = c->corr / (c->power + 1e-9f), to = k < -0.3f ? -1.0f : k > -0.1f ? 1.0f : c->side < 0 ? -1.0f : 1.0f;
    c->corr *= 1.0f - 0.0016f * PF_DECIM; c->power *= 1.0f - 0.0016f * PF_DECIM;       // 0.1 s
    c->side += pf_clamp(to - c->side, -0.02f * PF_DECIM, 0.02f * PF_DECIM);
    k = pf_clamp(k * c->side, 0, 1.0f);
    c->comp = (1.0f - k * (0.46f - 0.167f * k)) * 16384.0f;      // 1 / sqrt(1 + k); half scale, for two channels
    c->width = c->width < 0 ? c->p.spread : c->width + (c->p.spread - c->width) * 0.016f;
    c->turn = 0.9f - 0.85f * c->width;
  }
  c->corr += pf_clamp(lr, -1e6f, 1e6f); c->power += pf_clamp(pw, 0, 1e6f);             // no NaN
  int16_t *ring = c->m->ring + c->wpos, *del = c->m->del; const int16_t *out = c->m->out[c->play] + c->pos;
  float comp = c->comp, a = c->turn, w = pf_clamp(5.0f * c->width, 0, 1.0f), low = c->low;
  int dp = c->dp, live = c->live;
  for (int i = 0; i < n; i++) {
    ring[i] = (int16_t)pf_clamp(in[i] * comp, -32767.0f, 32767.0f);
    // The right channel's phases are turned by an allpass with a long delay: every partial is as loud
    // as on the left, but comes from elsewhere. The bass stays in the middle.
    float x = live ? (float)out[i] * (1.0f / 32768.0f) : 0.0f;
    low += (x - low) * (0.01f * PF_DECIM);
    float d = c->dfill >= PF_DELAY ? (float)del[(dp - PF_DELAY) & 511] * (1.0f / 8192.0f) : 0.0f;
    float h = x - low, v = h - a * d;
    del[dp] = (int16_t)pf_clamp(v * 8192.0f, -32767.0f, 32767.0f);
    dp = (dp + 1) & 511;
    ol[i] = x;
    or_[i] = x + w * (a * v + d - h);
    if (c->dfill < PF_DELAY) c->dfill++;
  }
  c->low = low; c->dp = dp;
  c->wpos += n; if (c->wpos == PF_RING) c->wpos = 0;
  c->filled += n; if (c->filled > PF_N) c->filled = PF_N;
  if ((c->pos += n) == PF_H) pf_hop(e);
}

static void pf_process(pf_engine *e, const float *il, const float *ir, float *ol, float *or_, int frames) {
  pf_core *c = &e->c;
  if (frames <= 0) return;
  float mix = c->p.mix;
  if (c->mixs < 0) c->mixs = mix;
  float dry = c->keep ? 1.0f : pf_sqrt(1.0f - c->mixs), wet = pf_sqrt(c->mixs) * c->level;
  c->mixs += (mix - c->mixs) * ((float)frames / (2000.0f + (float)frames));
  float inv = 1.0f / (float)frames;
  float ddry = c->keep ? 0 : (pf_sqrt(1.0f - c->mixs) - dry) * inv, dwet = (pf_sqrt(c->mixs) * c->levelto - wet) * inv;
  c->level = c->levelto;
  // Input and output may be the same buffers, so every piece reads its input before it writes.
  float yl[PF_UTAPS + 8], yr[PF_UTAPS + 8], in[8];
  for (int i = 0; i < frames; ) {
    float *A = c->dsum, side = c->side; int n = 8 - (c->wpos & 7);
    if (c->phase == 0 && frames - i >= PF_DECIM * n) {
      // The usual case: n samples at the inner rate. Input filter: each sample is added to the six
      // inner samples it belongs to.
      float a0 = A[0], a1 = A[1], a2 = A[2], a3 = A[3], a4 = A[4], a5 = A[5], lr = 0, pw = 0;
      const float *l = il + i, *r = ir + i;
      for (int k = 0; k < n; k++, l += PF_DECIM, r += PF_DECIM) {
        const float *h = c->dcoef[0]; float x = l[0] + side * r[0];
        lr += 2.0f * l[0] * r[0]; pw += l[0] * l[0] + r[0] * r[0];
        in[k] = a0 + h[0] * x;
        a0 = a1 + h[1] * x; a1 = a2 + h[2] * x; a2 = a3 + h[3] * x; a3 = a4 + h[4] * x; a4 = a5 + h[5] * x;
        x = l[1] + side * r[1];
        a0 += h[6] * x; a1 += h[7] * x; a2 += h[8] * x; a3 += h[9] * x; a4 += h[10] * x; a5 = h[11] * x;
        x = l[2] + side * r[2];
        a0 += h[12] * x; a1 += h[13] * x; a2 += h[14] * x; a3 += h[15] * x; a4 += h[16] * x; a5 += h[17] * x;
#if PF_DECIM == 4
        x = l[3] + side * r[3];
        a0 += h[18] * x; a1 += h[19] * x; a2 += h[20] * x; a3 += h[21] * x; a4 += h[22] * x; a5 += h[23] * x;
#endif
      }
      // a NaN must not stay in the sums
      A[0] = pf_clamp(a0, -9, 9); A[1] = pf_clamp(a1, -9, 9); A[2] = pf_clamp(a2, -9, 9); A[3] = pf_clamp(a3, -9, 9); A[4] = pf_clamp(a4, -9, 9); A[5] = pf_clamp(a5, -9, 9);
      for (int k = 0; k < PF_UTAPS; k++) { yl[k] = c->ul[k]; yr[k] = c->ur[k]; }
      pf_inner(e, n, in, lr, pw, yl + PF_UTAPS, yr + PF_UTAPS);
      const float *y = yl + 1, *z = yr + 1; float *o = ol + i, *q = or_ + i;
      l = il + i; r = ir + i;
      for (int k = 0; k < n; k++, y++, z++) {
        const float *h = c->ucoef[0];
        float y0 = y[0], y1 = y[1], y2 = y[2], y3 = y[3], y4 = y[4], y5 = y[5];
        float z0 = z[0], z1 = z[1], z2 = z[2], z3 = z[3], z4 = z[4], z5 = z[5];
        // Two samples side by side: four sums, so that none has to wait for its last addition.
#define PF_UP2(t) { const float *f = h + 6 * (t), *g = f + 6; \
          float a = f[0], b = g[0], u0 = a * y0, v0 = a * z0, u1 = b * y0, v1 = b * z0; \
          a = f[1]; b = g[1]; u0 += a * y1; v0 += a * z1; u1 += b * y1; v1 += b * z1; \
          a = f[2]; b = g[2]; u0 += a * y2; v0 += a * z2; u1 += b * y2; v1 += b * z2; \
          a = f[3]; b = g[3]; u0 += a * y3; v0 += a * z3; u1 += b * y3; v1 += b * z3; \
          a = f[4]; b = g[4]; u0 += a * y4; v0 += a * z4; u1 += b * y4; v1 += b * z4; \
          a = f[5]; b = g[5]; u0 += a * y5; v0 += a * z5; u1 += b * y5; v1 += b * z5; \
          u0 = wet * u0 + dry * l[t]; v0 = wet * v0 + dry * r[t]; u1 = wet * u1 + dry * l[(t) + 1]; v1 = wet * v1 + dry * r[(t) + 1]; \
          o[t] = u0; q[t] = v0; o[(t) + 1] = u1; q[(t) + 1] = v1; }
        PF_UP2(0)
        dry += 2.0f * ddry; wet += 2.0f * dwet;      // the fades move every other sample
#if PF_DECIM == 4
        PF_UP2(2)
        dry += 2.0f * ddry; wet += 2.0f * dwet;
#else
        h += 12;
        { float u = h[0] * y0, v = h[0] * z0; u += h[1] * y1; v += h[1] * z1; u += h[2] * y2; v += h[2] * z2;
          u += h[3] * y3; v += h[3] * z3; u += h[4] * y4; v += h[4] * z4; u += h[5] * y5; v += h[5] * z5;
          u = wet * u + dry * l[2]; v = wet * v + dry * r[2]; o[2] = u; q[2] = v; dry += ddry; wet += dwet; }
#endif
        l += PF_DECIM; r += PF_DECIM; o += PF_DECIM; q += PF_DECIM;
      }
      for (int k = 0; k < PF_UTAPS; k++) { c->ul[k] = yl[n + k]; c->ur[k] = yr[n + k]; }
      i += PF_DECIM * n;
      continue;
    }
    // Any other block size: the same, sample by sample.
    float l = il[i], r = ir[i], x = l + side * r; const float *h = c->dcoef[c->phase];
    for (int k = 0; k < 6; k++) A[k] = pf_clamp(A[k] + h[k] * x, -9, 9);
    if (c->phase == 0) {
      in[0] = A[0];
      for (int k = 0; k < 5; k++) { A[k] = A[k + 1]; c->ul[k] = c->ul[k + 1]; c->ur[k] = c->ur[k + 1]; }
      A[5] = 0;
      pf_inner(e, 1, in, 2.0f * l * r, l * l + r * r, c->ul + 5, c->ur + 5);
    }
    h = c->ucoef[c->phase];
    float u = 0, v = 0;
    for (int k = 0; k < PF_UTAPS; k++) { u += h[k] * c->ul[k]; v += h[k] * c->ur[k]; }
    ol[i] = dry * l + wet * u; or_[i] = dry * r + wet * v;
    dry += ddry; wet += dwet;
    if (++c->phase == PF_DECIM) c->phase = 0;
    i++;
  }
  // keep the hop's work level with the clock, a little ahead so that nothing is left at the end
  int due = c->from + (int)((float)(c->pos - c->at) * (float)c->left / (0.97f * (float)PF_H - (float)c->at));
  while (c->done < due) { int k = pf_step(e); if (!k) break; c->done += k; }
}

#endif
