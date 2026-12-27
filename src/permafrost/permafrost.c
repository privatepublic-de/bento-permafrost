// Permafrost for the 1010music Bento: one plugin for tracks (audio insert), one for the main mix (Live FX).
// Needs the 1010music Plugin SDK 1.3.
// The sound is made in permafrost_engine.h; this file only connects it to the host.
#include "1010music_plugin.h"
#include "permafrost_engine.h"
#include "permafrost_pause.h"
#include "permafrost_live.h"

// Once projects are saved with this plugin, its id and the parameter keys must never change.
enum { kMemory, kGrain, kFollow, kFocus, kSpread, kShimmer, kTone, kMix, kFreeze, kGrab, kClear, kTail, kParamCount };

static const mp_param_desc k_params[kParamCount] = {
  { "memory",  "Memory",   0.0f, 1.0f, 0.5f,   mp_unit_percent, mp_curve_linear },
  { "grain",   "Grain",    0.0f, 1.0f, 0.45f,  mp_unit_percent, mp_curve_linear },
  { "follow",  "Follow",   0.0f, 1.0f, 0.6f,   mp_unit_percent, mp_curve_linear },
  { "focus",   "Focus",    0.0f, 1.0f, 0.5f,   mp_unit_percent, mp_curve_linear },
  { "spread",  "Spread",   0.0f, 1.0f, 0.8f,   mp_unit_percent, mp_curve_linear },
  { "shimmer", "Shimmer", -1.0f, 1.0f, 0.25f,  mp_unit_percent, mp_curve_linear },
  { "tone",    "Tone",    -1.0f, 1.0f, -0.1f,  mp_unit_percent, mp_curve_linear },
  { "mix",     "Mix",      0.0f, 1.0f, 0.75f,  mp_unit_percent, mp_curve_linear },
  { "freeze",  "Freeze",   0.0f, 1.0f, 0.0f,   mp_unit_toggle,  mp_curve_linear },
  { "grab",    "Grab",     0.0f, 1.0f, 0.0f,   mp_unit_button,  mp_curve_linear },
  { "clear",   "Clear",    0.0f, 1.0f, 0.0f,   mp_unit_button,  mp_curve_linear },
  { "tail",    "Tail",     0.0f, 1.0f, 0.0f,   mp_unit_toggle,  mp_curve_linear },   // see permafrost_pause.h
};
static const char *const *const k_choices[kParamCount] = { 0 };

typedef struct { pf_engine engine; pp_state pause; int grab, clear; } permafrost_state;

static void permafrost_reset(void *state) {
  permafrost_state *s = (permafrost_state *)state;
  s->grab = s->clear = 0;
  pf_reset(&s->engine);
  pp_reset(&s->pause);
}

static void permafrost_init(void *state, const mp_init_info *info) {
  permafrost_state *s = (permafrost_state *)state;
  pf_init(&s->engine, (pf_mem *)info->buffer);
  pp_reset(&s->pause);
  s->grab = s->clear = 0;
}

static void permafrost_process(void *state, const mp_fx_block *blk) {
  permafrost_state *s = (permafrost_state *)state;
  pf_core *c = &s->engine.c; const float *p = blk->params;
  c->p.memory = pf_clamp(p[kMemory], 0, 1); c->p.grain = pf_clamp(p[kGrain], 0, 1);
  c->p.follow = pf_clamp(p[kFollow], 0, 1); c->p.focus = pf_clamp(p[kFocus], 0, 1);
  c->p.spread = pf_clamp(p[kSpread], 0, 1); c->p.mix = pf_clamp(p[kMix], 0, 1);
  c->p.shimmer = pf_clamp(p[kShimmer], -1, 1); c->p.tone = pf_clamp(p[kTone], -1, 1);
  c->p.freeze = p[kFreeze] > 0.5f;
  int grab = p[kGrab] > 0.5f, clear = p[kClear] > 0.5f;
  if (grab && !s->grab) c->grab = 1;
  if (clear && !s->clear) c->clear = 1;
  s->grab = grab; s->clear = clear;
  int silent = 1;
  for (unsigned i = 0; i < blk->note_count; i++) {
    int on = blk->notes[i].type == MP_NOTE_ON;
    pp_note(&s->pause, on, blk->notes[i].note);
    if (on) silent = 0;
  }
  if (silent) for (unsigned i = 0; i < blk->frames; i++) if (blk->in_l[i] != 0 || blk->in_r[i] != 0) { silent = 0; break; }
  c->levelto = pp_level(&s->pause, (int)blk->frames, silent, p[kTail] > 0.5f);
  pf_process(&s->engine, blk->in_l, blk->in_r, blk->out_l, blk->out_r, (int)blk->frames);
}

const mp_fx_desc mp_permafrost_desc = {
  MP_ABI_VERSION, "de.privatepublic.permafrost", "Permafrost", MP_VERSION(0, 2, 0),
  kParamCount, k_params, -1, -1,                 // no X/Y pad: track insert only
  sizeof(permafrost_state), sizeof(pf_mem),
  permafrost_init, permafrost_reset, permafrost_process, 0,   // tails are for Live FX
  MP_FX_CONTEXT_INSERT, k_choices, "privatepublic", MP_CATEGORY_REVERB,
};

// ---- the global version: X is Memory, Y is Shimmer, everything else is fixed ---------------------

static const mp_param_desc k_live_params[2] = {      // the pad rests in the middle
  { "memory",  "Memory",   0.0f, 1.0f, 0.5f, mp_unit_percent, mp_curve_linear },
  { "shimmer", "Shimmer", -1.0f, 1.0f, 0.0f, mp_unit_percent, mp_curve_linear },
};
static const char *const *const k_live_choices[2] = { 0 };

typedef struct { pf_engine engine; pl_state live; } live_state;

static void live_reset(void *state) {
  live_state *s = (live_state *)state;
  pf_reset(&s->engine);
  pl_reset(&s->live);
}

static void live_init(void *state, const mp_init_info *info) {
  live_state *s = (live_state *)state;
  pf_init_big(&s->engine, (pf_big *)info->buffer);
  s->engine.c.p = (pf_params){ 0.5f, 0.5f, 0.5f, 0.6f, 0.8f, 0, -0.1f, 0.5f, 0 };
  pl_reset(&s->live);
}

static void live_process(void *state, const mp_fx_block *blk) {
  live_state *s = (live_state *)state;
  pf_core *c = &s->engine.c; float peak = 0;
  if (blk->engaged) {              // the pad jumps back to the middle when it is let go: ignore that
    c->p.memory = pf_clamp(blk->params[0], 0, 1);
    c->p.shimmer = pf_clamp(blk->params[1], -1, 1);
  }
  for (unsigned i = 0; i < blk->frames; i += 2) peak = __builtin_fmaxf(peak, __builtin_fmaxf(__builtin_fabsf(blk->in_l[i]), __builtin_fabsf(blk->in_r[i])));
  c->levelto = pl_level(&s->live, (int)blk->frames, (int)blk->engaged, peak);
  c->p.freeze = s->live.hold;
  pf_process(&s->engine, blk->in_l, blk->in_r, blk->out_l, blk->out_r, (int)blk->frames);
}

static unsigned live_tail(void *state) { return ((live_state *)state)->live.fade > 0; }

const mp_fx_desc mp_permafrost_live_desc = {
  MP_ABI_VERSION, "de.privatepublic.permafrost.live", "Permafrost Live", MP_VERSION(0, 2, 0),
  2, k_live_params, 0, 1,
  sizeof(live_state), sizeof(pf_big),
  live_init, live_reset, live_process, live_tail,
  MP_FX_CONTEXT_LIVE, k_live_choices, "privatepublic", MP_CATEGORY_REVERB,
};
MP_FX_LIST(&mp_permafrost_desc, &mp_permafrost_live_desc);
