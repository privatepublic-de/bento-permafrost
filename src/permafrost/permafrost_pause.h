// Softens the gaps the Bento cuts into a track insert.
//
// Firmware 1.7.7 mutes a multisample track, insert included, while its instrument has no voice left.
// The plugin keeps running and is not told, but nobody hears it: its sound is cut off in full swing
// and comes back just as suddenly with the next note, two clicks per note. What gives a gap away is
// the input: it is exactly zero then. (Seen with recordings and a log on the device, 2026-12-27.)
//   - During a gap the level is 0, so that the effect fades in when the instrument starts again.
//   - The gap comes a fixed time after the last note is released (the instrument's release). Once
//     that time is known, fade out just before it.
//   - If the instrument sounds on after that time, fade in again and forget it.
// The price: on a track that is not muted, this ends the effect's tail. The parameter Tail turns it off.
// No dependencies, so the tests can play host.
#ifndef PERMAFROST_PAUSE_H
#define PERMAFROST_PAUSE_H
#include <stdint.h>

#define PP_IN      960.0f    // samples to fade in, 20 ms
#define PP_OUT     1920.0f   // samples to fade out, 40 ms
#define PP_EARLY   512       // be silent this long before the expected gap
#define PP_LATE    1920      // no gap this long after the expected time: it is not coming

typedef struct {
  uint32_t held[4];          // notes that are down
  int quiet;                 // samples since the last note was released; -1: one is down, or none came yet
  int known;                 // that time when the input fell silent; 0: not known
  int silent;                // the last block was
  float level;
} pp_state;

static void pp_reset(pp_state *s) {
  s->held[0] = s->held[1] = s->held[2] = s->held[3] = 0;
  s->quiet = -1; s->known = 0; s->silent = 0; s->level = 1.0f;
}

static void pp_note(pp_state *s, int on, unsigned note) {
  uint32_t bit = 1u << (note & 31), *h = &s->held[(note >> 5) & 3];
  if (on) { *h |= bit; s->quiet = -1; return; }
  if (!(*h & bit)) return;
  *h &= ~bit;
  if (!(s->held[0] | s->held[1] | s->held[2] | s->held[3])) s->quiet = 0;
}

// Once per block, after its notes: the level of the effect at the end of the block. silent: the whole
// input is exactly zero and no note starts. tail: leave the effect alone.
static float pp_level(pp_state *s, int frames, int silent, int tail) {
  float to = 1.0f, up = s->level + (float)frames * (1.0f / PP_IN);
  if (silent) {
    if (!s->silent && s->quiet > 0) s->known = s->quiet;
    to = 0;
  } else if (s->quiet >= 0) {
    if (s->quiet > s->known + PP_LATE) s->known = 0;
    if (s->known) to = (float)(s->known - PP_EARLY - s->quiet - frames) * (1.0f / PP_OUT);
    to = to < 0 ? 0 : to > 1.0f ? 1.0f : to;
  }
  if (s->quiet >= 0 && s->quiet < 1 << 28) s->quiet += frames;
  s->silent = silent;
  if (tail) to = 1.0f;
  return s->level = up < to ? up : to;
}
#endif
