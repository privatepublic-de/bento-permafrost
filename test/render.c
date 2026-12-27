// Renders a raw file (s16 stereo 48 kHz) through the engine.
// render in.raw out.raw [name=value[@seconds]]...   names: memory grain follow focus spread shimmer tone mix freeze grab clear
#include <stdio.h>
#include <stdlib.h>
#include "../src/permafrost/permafrost_engine.h"
static struct { pf_engine e; pf_mem m; } u;
int main(int n, char **v) {
  if (n < 3) return fprintf(stderr, "usage: render in.raw out.raw [name=value[@seconds]]...\n"), 2;
  static const char *names[] = { "memory", "grain", "follow", "focus", "spread", "shimmer", "tone", "mix" };
  pf_engine *e = &u.e; FILE *in = fopen(v[1], "rb"), *out = fopen(v[2], "wb");
  if (!in || !out) return perror("open"), 1;
  pf_init(e, &u.m);
  float *p = &e->c.p.memory;
  static const float def[] = { .5f, .45f, .6f, .5f, .8f, .25f, -.1f, .75f };
  memcpy(p, def, sizeof def);
  short s[256]; float l[128], r[128]; long t = 0; size_t got; float peak = 0;
  while ((got = fread(s, 4, 128, in)) > 0) {
    for (int a = 3; a < n; a++) {
      char *eq = strchr(v[a], '='), *at = strchr(v[a], '@'); if (!eq) continue;
      long when = at ? (long)(atof(at + 1) * 48000) : 0;
      if (when < t || when >= t + (long)got) continue;
      float x = (float)atof(eq + 1); size_t len = (size_t)(eq - v[a]);
      if (!strncmp(v[a], "freeze", len)) e->c.p.freeze = x > 0; else if (!strncmp(v[a], "grab", len)) e->c.grab = 1;
      else if (!strncmp(v[a], "clear", len)) e->c.clear = 1;
      else for (int i = 0; i < 8; i++) if (len == strlen(names[i]) && !strncmp(v[a], names[i], len)) p[i] = x;
    }
    for (size_t i = 0; i < got; i++) { l[i] = s[2*i] / 32768.f; r[i] = s[2*i+1] / 32768.f; }
    pf_process(e, l, r, l, r, (int)got);   // in place, as the host may do
    for (size_t i = 0; i < got; i++) for (int ch = 0; ch < 2; ch++) {
      float x = ch ? r[i] : l[i]; if (x > peak) peak = x; if (-x > peak) peak = -x;
      s[2*i+ch] = (short)(32767.f * pf_clamp(x, -1, 1));
    }
    fwrite(s, 4, got, out); t += (long)got;
  }
  fprintf(stderr, "peak %.3f, forced steps %u, slots %d, engine %zu bytes\n", peak, e->c.forced, PF_SLOTS, sizeof(pf_mem));
  return fclose(out);
}
