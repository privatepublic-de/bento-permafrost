// Permafrost Live: when the global version listens, holds and fades. It runs on the main mix, but only
// while the X-Y pad is touched or held.
//   - Touched: the frozen sound joins the mix, which itself stays as it is.
//   - The mix falls silent: hold what is there, until something plays again.
//   - Let go: hold as well, and fade out. The host keeps the plugin running that long.
// No dependencies, so the tests can play host.
#ifndef PERMAFROST_LIVE_H
#define PERMAFROST_LIVE_H

#define PL_IN      960.0f      // samples to fade in, 20 ms
#define PL_OUT     288000.0f   // samples to fade out, 6 s; the SDK allows 10 s
#define PL_QUIET   0.002f      // input peaks below this are silence, -54 dB
#define PL_LOUD    0.004f      // above this something plays again
#define PL_WAIT    2400        // silence has to last 50 ms

typedef struct { float fade; int quiet, hold; } pl_state;

static void pl_reset(pl_state *s) { s->fade = 0; s->quiet = s->hold = 0; }

// Once per block: returns the level of the effect at its end, and sets hold when nothing new may enter.
static float pl_level(pl_state *s, int frames, int engaged, float peak) {
  if (engaged) {
    s->fade += (float)frames * (1.0f / PL_IN); if (s->fade > 1.0f) s->fade = 1.0f;
    if (peak > PL_LOUD) s->quiet = s->hold = 0;
    else if (peak > PL_QUIET) s->quiet = 0;
    else if (s->quiet < PL_WAIT) s->quiet += frames;
    if (s->quiet >= PL_WAIT) s->hold = 1;
  } else {
    s->fade -= (float)frames * (1.0f / PL_OUT); if (s->fade < 0) s->fade = 0;
    s->hold = 1;
  }
  return s->fade * s->fade;
}
#endif
