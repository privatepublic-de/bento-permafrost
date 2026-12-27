// Behaviour tests and fuzz for the engine. Exit code 0 = all passed. Build with sanitizers.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../src/permafrost/permafrost_engine.h"
#include "../src/permafrost/permafrost_pause.h"
#include "../src/permafrost/permafrost_live.h"
static struct { pf_engine e; pf_mem m; } u, v;
static int fails, most;
static void check(int ok, const char *what, double got) { printf("%s %-58s %.3f\n", ok ? "ok  " : "FAIL", what, got); fails += !ok; }
static double T; static pf_engine *E = &u.e;
typedef void (*gen)(double t, float *l, float *r);
static double hz = 440, amp = 0.3; static unsigned rs = 1;
static float rnd(void) { rs = rs * 1664525u + 1013904223u; return (float)(int)rs / 2147483648.f; }
static void sine(double t, float *l, float *r) { *l = *r = (float)(amp * sin(2 * M_PI * hz * t)); }
static void anti(double t, float *l, float *r) { sine(t, l, r); *r = -*l; }
static void none(double t, float *l, float *r) { (void)t; *l = *r = 0; }
static void noise(double t, float *l, float *r) { (void)t; *l = .3f * rnd(); *r = .3f * rnd(); }
typedef struct { double rl, rr, corr, tone, late; } stat;   // levels in dB; tone at `probe`
static double probe = 440;
static double db(double x) { return 10 * log10(x + 1e-20); }
static stat run(gen g, double sec, int bs) {
  float l[512], r[512]; double sl = 0, sr = 0, x = 0, a = 0, b = 0, tp = 0, w = 2 * cos(2 * M_PI * probe / 48000); long n = (long)(sec * 48000), k = 0, seg = 0, nseg = 0; stat s;
  for (; k < n; k += bs) {
    for (int i = 0; i < bs; i++) { g(T, l + i, r + i); T += 1 / 48000.; }
    pf_process(E, l, r, l, r, bs);
    for (int i = 0; i < bs; i++) { sl += l[i]*l[i]; sr += r[i]*r[i]; x += l[i]*r[i]; double y = l[i] + w*a - b; b = a; a = y; }
    if ((seg += bs) >= 12000) { tp += (a*a + b*b - w*a*b) * 2 / ((double)seg*seg); a = b = 0; seg = 0; nseg++; }
  }
  s.rl = db(sl/k); s.rr = db(sr/k); s.corr = x / (sqrt(sl*sr) + 1e-20); s.tone = db(nseg ? tp / nseg : 0); s.late = E->c.forced; return s;
}
static void fresh(void) {
  memset(&u, 0xFF, sizeof u); pf_init(E, &u.m); T = 0;
  E->c.p = (pf_params){ .5f, .3f, .6f, 0, .8f, 0, 0, 1, 0 };
}
static void behaviour(void) {
  stat s;
  fresh(); hz = 440; run(sine, 4, 128); s = run(sine, 10, 128);
  check(fabs(s.rl + 13.5) < 2.5, "sine -13.5 dB comes out at about the same level (dB)", s.rl);
  check(fabs(s.rl - s.rr) < 2, "left and right balanced (dB)", s.rl - s.rr);
  check(s.late == 0, "all work fits its hop", s.late);
  { double low = 0, rest = 0; for (int i = 0; i < 14; i++) { fresh(); hz = 80 * pow(1.35, i); run(sine, 3, 128); stat q = run(sine, 3, 128); double d = fabs(q.rl - q.rr); if (hz < 240) low = fmax(low, d); else rest = fmax(rest, d); }
    check(rest < 3, "no tone above 240 Hz sits on one side (dB)", rest); 
    // where the centred bass meets the wide rest, single tones do lean; 0.1.0 panned snippets by up to 8.7 dB
    check(low < 10, "... bass tones by no more than about a panned snippet (dB)", low); hz = 440; fresh(); run(sine, 14, 128); }
  s = run(none, 1, 128); s = run(none, 1, 128); check(s.rl > -40, "tail lingers after the input stops (dB)", s.rl);
  run(none, 25, 128); s = run(none, 2, 128); check(s.rl < -80, "... and ends (dB)", s.rl);
  fresh(); run(noise, 4, 128); s = run(noise, 8, 128); check(fabs(s.rl + 15.2 + 6) < 4, "noise in both channels keeps its level (dB, 6 are above the range)", s.rl);
  check(fabs(s.corr) < 0.7, "stereo is decorrelated", s.corr);
  { E->c.p.spread = 0; run(noise, 3, 128); stat q = run(noise, 3, 128); check(q.corr > 0.99, "... unless Spread is 0", q.corr); }
  fresh(); run(anti, 4, 128); s = run(anti, 6, 128); check(s.rl > -17, "antiphase stereo does not cancel (dB)", s.rl);
  fresh(); run(sine, 6, 128); hz = 660; run(sine, 1, 128); probe = 660; s = run(sine, 1, 128); check(s.rl > -20, "a new note is followed within a second (dB)", s.rl);
  fresh(); hz = 440; run(sine, 5, 128); E->c.p.freeze = 1; run(none, 30, 128); s = run(none, 5, 128); check(s.rl > -18, "freeze holds for half a minute (dB)", s.rl);
  E->c.clear = 1; run(none, 1, 128); s = run(none, 1, 128); check(s.rl < -80, "clear silences it (dB)", s.rl);
  fresh(); E->c.p.mix = 0; { float l[96], r[96], a = 0; for (int k = 0; k < 500; k++) { float q[96]; for (int i = 0; i < 96; i++) q[i] = l[i] = r[i] = rnd(); pf_process(E, l, r, l, r, 96); for (int i = 0; i < 96; i++) a = fmaxf(a, fabsf(l[i] - q[i])); } check(a < 1e-6, "mix 0 passes the input through", a); }
  fresh(); E->c.p.shimmer = 1; hz = 440; run(sine, 5, 128); probe = 440 * 2.9966; s = run(sine, 20, 128); { probe = 440 * 2.7; E->c.p.freeze = 0; stat q = run(sine, 20, 128); check(s.tone - q.tone > 15, "shimmer fifth is in tune (dB over a neighbour)", s.tone - q.tone); }
  // block sizes must not matter
  fresh(); hz = 330; run(sine, 3, 128); double a1 = run(sine, 5, 128).rl; fresh(); run(sine, 3, 7); double a2 = run(sine, 5, 7).rl; check(fabs(a1 - a2) < 0.5, "block size 7 sounds like 128 (dB)", a1 - a2);
  // reset equals a fresh instance
  fresh(); run(noise, 3, 128); pf_reset(E); float mx = 0; memset(&v, 0x7F, sizeof v); pf_init(&v.e, &v.m); v.e.c.p = E->c.p;
  for (int k = 0; k < 2000; k++) { float l[128], r[128], l2[128], r2[128]; for (int i = 0; i < 128; i++) l[i] = l2[i] = r[i] = r2[i] = .3f * rnd(); pf_process(E, l, r, l, r, 128); pf_process(&v.e, l2, r2, l2, r2, 128); for (int i = 0; i < 128; i++) mx = fmaxf(mx, fabsf(l[i] - l2[i]) + fabsf(r[i] - r2[i])); }
  check(mx == 0, "reset is identical to a new instance", mx);
}
static void transform(void) {
  // the packed real FFT and its inverse, sliced exactly as in use, against the definition
  unsigned seen = 0; static unsigned char hit[PF_M]; for (unsigned k = 0; k < PF_M; k++) { seen += !hit[PF_BIN(k)]; hit[PF_BIN(k)] = 1; }
  check(seen == PF_M, "every bin has its place", seen);
  pf_core *c = &E->c; pf_pair *w = u.m.work; static float in[PF_N]; float z[32], re, im;
  for (int dir = -1; dir <= 1; dir += 2) {
    double err = 0, sig = 0;
    fresh(); for (int i = 0; i < PF_N; i++) in[i] = rnd();
    if (dir < 0) {
      for (int j = 0; j < 128; j++) { for (int m = 0; m < 16; m++) { z[2*m] = in[2*(128*m+j)]; z[2*m+1] = in[2*(128*m+j)+1]; } pf_outer_fwd(w, j, z); }
      for (int r = 0; r < 16; r++) pf_block_fwd(w + 128 * r);
    } else {
      for (int k = 0; k < PF_M; k++) w[PF_BIN(k)] = pf_put(in[2*k+1], in[2*k]);
      for (int r = 0; r < 16; r++) pf_block_inv(w + 128 * r);
    }
    for (int k = 0; k < PF_M; k += 13) {
      double a = 0, b = 0;
      for (int n = 0; n < PF_M; n++) { double t = dir * 2 * M_PI * ((long)k * n % PF_M) / PF_M; a += in[2*n] * cos(t) - in[2*n+1] * sin(t); b += in[2*n] * sin(t) + in[2*n+1] * cos(t); }
      if (dir < 0) pf_get(w[PF_BIN(k)], &re, &im); else { pf_outer_inv(w, k & 127, z); im = z[2*PF_P16(k>>7)]; re = z[2*PF_P16(k>>7)+1]; }
      err += (a - re) * (a - re) + (b - im) * (b - im); sig += a * a + b * b;
    }
    check(db(err / sig) < -65, dir < 0 ? "FFT matches the definition (error, dB)" : "inverse FFT matches the definition (error, dB)", db(err / sig));
  }
  double worst16 = 0; for (float x = 1e-9f; x < 6e4f; x *= 1.0007f) { pf_get(pf_put(x, -x), &re, &im); double d = fabs(re - x) - 3e-8; if (d / x > worst16) worst16 = d / x; if (re != -im) worst16 = 1; }
  check(worst16 < 5e-4, "16-bit floats round correctly", worst16);
  // a sine must be stored in its own band only
  fresh(); hz = 440; run(sine, 3, 128); double own = 0, other = 0; const float *eb = c->eb[c->order[0]];
  for (int b = 0; b < PF_NB; b++) { double lo = c->edge[b] * PF_RATE / PF_N, hi = c->edge[b+1] * PF_RATE / PF_N; if (lo <= 440 && 440 < hi) own += eb[b]; else other += eb[b]; }
  check(own > 1e4 * other, "a sine is stored in its own band only (dB)", db(own / (other + 1e-9)));
}
// Plays host as the Bento does: a note a second, 0.6 s long, with a release of 0.3 s. From then to the
// next note the input is zero and, for the first `muted` notes, nobody hears the output. After those
// the instrument sounds on. Returns the largest step heard from note `from` on.
static double gaps(int soft, int from, int muted, int tail, double *loud) {
  pp_state p; pp_reset(&p); fresh(); hz = 300; E->c.p.mix = 1; double most = 0, sum = 0; float prev = 0; long n = 0;
  for (int k = 0; k < 12; k++) for (int b = 0; b < 375; b++) {
    int end = 225 + 115 + k % 3, silent = b >= end && k < muted;                 // the end wobbles by a block or two
    float l[128], r[128];
    for (int i = 0; i < 128; i++) { sine(T, l + i, r + i); T += 1 / 48000.; if (k < muted && b >= 225) l[i] = r[i] *= (float)fmax(0, 1 - (b - 225 + i / 128.) / (end - 225)); }
    if (soft) { if (b == 0) pp_note(&p, 1, 60); if (b == 225) pp_note(&p, 0, 60); E->c.levelto = pp_level(&p, 128, silent, tail); }
    pf_process(E, l, r, l, r, 128);
    if (silent) for (int i = 0; i < 128; i++) l[i] = 0;
    for (int i = 0; i < 128; i++) { if (k >= from) { most = fmax(most, fabsf(l[i] - prev)); sum += l[i] * l[i]; n++; } prev = l[i]; }
  }
  if (loud) *loud = db(sum / n);
  return most;
}
static void pauses(void) {
  double full, a, b, c, d, step = 1.25 * gaps(0, 2, 0, 0, &full);      // what the sound itself does from sample to sample
  double hard = gaps(0, 2, 99, 0, &a), soft = gaps(1, 1, 99, 0, &b);
  check(hard > 3 * step, "muting clicks without the fades (step)", hard);
  check(soft < step, "... and not with them, from the second note on (step)", soft);
  check(fabs(b - a) < 1, "... which take little of the effect (dB)", b - a);
  double on = gaps(1, 9, 7, 0, &c); gaps(0, 9, 7, 0, &d);
  check(on < step && fabs(c - d) < 0.1, "an instrument that sounds on is left alone (dB)", c - d);
  gaps(1, 2, 0, 0, &c); check(c == full, "... also from the start (dB)", c - full);
  gaps(1, 2, 99, 1, &c); check(c == a, "Tail turns the fades off (dB)", c - a);
}
// The global version, played by a host: only called while touched or in its tail.
static pf_big big; static pl_state pl;
static void bigfresh(void) {
  memset(&big, 0xFF, sizeof big); pf_init_big(E, &big); pl_reset(&pl); T = 0;
  E->c.p = (pf_params){ .5f, .5f, .5f, .6f, .8f, 0, -.1f, .5f, 0 };
}
static stat live(gen g, double sec, int engaged, double *step) {   // what the effect adds to its input
  double sl = 0, sr = 0, x = 0; long n = (long)(sec * 375), k = 0; stat s; float prev = 0; double most_ = 0;
  for (; k < n; k++) {
    float l[128], r[128], a[128], b[128], top = 0;
    for (int i = 0; i < 128; i++) { g(T, a + i, b + i); l[i] = a[i]; r[i] = b[i]; T += 1 / 48000.; top = fmaxf(top, fabsf(a[i])); }
    E->c.levelto = pl_level(&pl, 128, engaged, top); E->c.p.freeze = pl.hold;
    pf_process(E, l, r, l, r, 128); if (E->c.sofar > most) most = E->c.sofar;
    for (int i = 0; i < 128; i++) { double p = l[i] - a[i], q = r[i] - b[i]; sl += p*p; sr += q*q; x += p*q; if (k) most_ = fmax(most_, fabs(p - prev)); prev = (float)p; }
  }
  k *= 128; s.rl = db(sl/k); s.rr = db(sr/k); s.corr = x / (sqrt(sl*sr) + 1e-20); s.tone = 0; s.late = E->c.forced; if (step) *step = most_; return s;
}
static void global(void) {
  stat s, q; double st, st2;
  bigfresh(); hz = 440; amp = .3; live(sine, 4, 1, 0); s = live(sine, 6, 1, &st);
  check(fabs(s.rl + 13.5 + 3) < 3, "live: a sine comes back 3 dB below itself (dB)", s.rl);
  live(none, 2, 1, 0); q = live(none, 60, 1, 0); q = live(none, 5, 1, 0);
  check(fabs(q.rl - s.rl) < 3, "live: held for a minute of silence (dB)", q.rl);
  for (int m = 0; m < 2; m++) { bigfresh(); E->c.p.memory = (float)m; live(sine, 6, 1, 0); live(none, 20, 1, 0); q = live(none, 5, 1, 0); check(q.rl > -24, m ? "live: ... with the longest memory (dB)" : "live: ... with the shortest memory (dB)", q.rl); }
  bigfresh(); live(sine, 6, 1, 0); live(none, 5, 1, 0); hz = 660; live(sine, 3, 1, 0); live(none, 1, 1, 0); q = live(none, 3, 1, 0);
  check(q.rl > -22, "live: goes on with new sound after silence (dB)", q.rl); hz = 440;
  bigfresh(); live(sine, 5, 1, &st); int n = 0; s = live(sine, 1, 0, &st2); while (pl.fade > 0 && n < 100) { double z; q = live(none, .1, 0, &z); st2 = fmax(st2, z); n++; }
  check(n > 40 && n < 60, "live: rings on for 6 s when let go (s)", 1 + n * .1); check(q.rl < -60, "live: ... and has faded by then (dB)", q.rl); check(st2 < 1.25 * st, "live: ... without a click (step)", st2);
  live(sine, 1, 1, &st2); check(st2 < 1.25 * st, "live: touched again without a click (step)", st2);
  // 30 s ago there was another tone; only a long memory can still play it
  for (int m = 0; m < 2; m++) { bigfresh(); E->c.p.follow = 0; E->c.p.memory = m ? 1 : .3f; hz = 440; live(sine, 8, 1, 0); hz = 1500; live(sine, 22, 1, 0);
    double a = 0, b = 0, w = 2 * cos(2 * M_PI * 440 / 48000), tp = 0; int seg = 0;
    for (int k = 0; k < 2250; k++) { float l[128], r[128], in[128]; for (int i = 0; i < 128; i++) { sine(T, l + i, r + i); in[i] = l[i]; T += 1 / 48000.; } pf_process(E, l, r, l, r, 128); for (int i = 0; i < 128; i++) { double y = l[i] - in[i] + w*a - b; b = a; a = y; } if (++seg == 94) { tp += (a*a + b*b - w*a*b) * 2 / (12032. * 12032); a = b = 0; seg = 0; } }
    double lev = db(tp / 23); check(m ? lev > -45 : lev < -60, m ? "live: ... full Memory still does (dB)" : "live: a short Memory drops a tone from 25 s ago (dB)", lev); }
  hz = 440; bigfresh(); live(noise, 60, 1, 0); check(E->c.forced == 0 && E->c.used >= E->c.slots - 1, "live: all work fits its hop, memory full (slots)", E->c.used);
}
static void fuzz(unsigned seed) {
  rs = seed * 2654435761u + 1;
  // fuzz: everything changes at random; sanitizers catch the rest
  if (seed & 1) fresh(); else bigfresh();       // even seeds: the global version
  float worst = 0; int bad = 0; unsigned forced = 0;
  for (int k = 0; k < 60000; k++) {
    float l[256], r[256], *p = &E->c.p.memory; int bs = 1 + (int)(127.9f * fabsf(rnd()));
    static float g = 1; if (k % 200 == 0) g = (float[]){ 0, .01f, .3f, 1, 8 }[(int)(4.99f * fabsf(rnd()))];
    if (k % 50 == 0) { int i = (int)(7.99f * fabsf(rnd())); p[i] = i == 5 || i == 6 ? rnd() : fabsf(rnd()); }
    if (k % 700 == 0) E->c.p.freeze = rnd() > 0; if (k % 900 == 0) E->c.grab = 1; if (k % 5000 == 0) E->c.clear = 1; if (k % 40000 == 39999) { forced += E->c.forced; pf_reset(E); }
    for (int i = 0; i < bs; i++) { l[i] = g * rnd(); r[i] = g * rnd(); }
    if (k % 3000 == 1500) l[0] = NAN;
    pf_process(E, l, r, l, r, bs); if (E->c.sofar > most) most = E->c.sofar;
    for (int i = 0; i < bs; i++) { if (!isfinite(l[i])) bad += !(k % 3000 == 1500 && i == 0); worst = fmaxf(worst, fabsf(l[i])); }
  }
  check(!bad, "fuzz: output stays finite (one NaN goes in now and then)", bad);
  check(forced + E->c.forced == 0, "fuzz: all work fits its hop", forced + E->c.forced);
}
int main(int n, char **a) {   // test            everything
  if (n > 1 && !strcmp(a[1], "fuzz")) fuzz(n > 2 ? (unsigned)atoi(a[2]) : 1);   // test fuzz SEED
  else if (n > 1 && !strcmp(a[1], "live")) global();                            // test live
  else if (n > 1) { transform(); behaviour(); pauses(); }                                 // test behaviour
  else { transform(); behaviour(); pauses(); global(); fuzz(1); fuzz(2); }
  printf("largest hop %d (usual: %d); engine %zu of %d bytes, %d memory slots\n", most, PF_TOTAL, sizeof(pf_mem), PF_BYTES, PF_SLOTS);
  return fails != 0;
}
