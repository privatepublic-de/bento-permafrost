# Permafrost for the 1010music Bento

Two effects that turn what you play into a slowly shifting, frozen soundscape, and keep following it. Think
PaulStretch, but live.

- **Permafrost** is a Track FX. It follows one instrument, with every control on the knobs.
- **Permafrost Live** is a Live FX on the main mix. It follows everything that plays, with two controls on the X-Y pad,
  and keeps sounding when the instruments are silent.

The input is analysed all the time into a memory of spectra. Fourteen half-octave bands each play their own short
snippet from that memory, at their own moment and length, and crossfade to another one. Random phases remove the
attacks and leave the colour.

**Status: 0.2.0, early.** Both run on a Bento with firmware 1.7.7. A plugin may use 5% of its CPU: Permafrost takes
about 3% on average there, and Permafrost Live peaked at 4.7%, so the Bento may show "near limit". That is
harmless: it only turns a plugin off after four blocks in a row over the limit.

**Which one?** Firmware 1.7.7 mutes a multisample track, Track FX included, soon after its last note has ended. The
Track FX then falls silent too, and fades in again with the next note. For sound that carries on, use Permafrost
Live, or keep a very quiet note sounding on the track.

## Controls

### Permafrost

| Control | What it does |
|---|---|
| Memory | How far back snippets come from, from 0.17 s up to several seconds. Also how long the sound lingers |
| Grain | Length of a snippet, 0.35 to 11 s |
| Follow | How easily a new, louder sound takes over (0 = never) |
| Focus | Pushes down noise between the partials, for a glassier sound |
| Spread | Stereo width, and level differences between bands. The bass stays near the middle |
| Shimmer | Right: octaves, then fifths, sevenths and ninths join in. Left: an octave down |
| Tone | Darker or brighter |
| Mix | Dry / wet |
| Freeze | The memory takes in nothing new; the bands keep wandering through it |
| Grab | All bands jump to the present moment |
| Clear | Forgets everything |
| Tail | Off: fade out when the instrument falls silent, which avoids clicks on tracks the Bento mutes. On: ring on, for tracks it does not mute |

### Permafrost Live

| Pad | |
|---|---|
| X | Memory: how far back it reaches, from 0.2 to 38 seconds |
| Y | Shimmer: up for octaves, fifths, sevenths and ninths, down for an octave below, off in the middle |

- It only listens while the pad is touched or held, so it starts empty. What it heard before is kept for the next time.
- The mix stays at full level; the frozen sound is added to it.
- When the mix falls silent, it holds the frozen sound until something plays again.
- When the pad is let go, it stops listening and fades out over 6 seconds.
- The Bento does not save the pad's position with the project.

## Install

Needs firmware 1.7.7 or later.

1. Copy `plugin.elf` to `/Plugins/privatepublic/permafrost/` on the microSD card. Get it from the
   [releases](../../releases), where the zip already has these folders, or build it (below).
2. Switch on **Plugins** in Global Settings and restart the Bento.
3. For the Track FX: select the track on the Mixer, tap **Track FX**, choose Permafrost and tap **Load**.
4. For the Live FX: on the X/Y screen (FX), tap the A or B effect button under the pad, choose Permafrost Live and tap
   **Load**. Touch the pad, or turn on Hold to let it play on.

Project menu > **Plugins** shows load errors, and CPU use on its Developer tab.

## Develop

Requirements: macOS or Linux, a C compiler, Python 3. For the plugin also the Arm GNU Toolchain
(`arm-none-eabi-gcc` with newlib) and the 1010music Plugin SDK 1.3, which 1010music shares on its Discord.
The SDK stays outside this repository.

```
make -j6 test                         # behaviour tests and fuzz with sanitizers, no SDK needed
make venv && make bench               # Cortex-M7 load, and ARM against desktop output
make render IN=loop.wav ARGS='memory=.8 shimmer=.6 mix=1 freeze=1@10'   # listen (needs ffmpeg)
export BENTO_SDK=/path/to/sdk
make plugin                           # SDK checks and build
make deploy CARD=/Volumes/NAME        # build and copy to the card
```

`DECIM=4` (default) runs at 12 kHz inside: sound up to 5.2 kHz and the original's 341 ms window. `DECIM=3`
runs at 16 kHz: up to 7 kHz, a 256 ms window, more CPU. It works with every target.

### CPU load

The Bento gives a plugin 64,000 cycles per 128-frame block (5% of its CPU), marks it "near limit" from 80%,
and turns it off when it goes over in four blocks in a row. `make bench` estimates the load under stress
input: it runs the plugin in an emulated Cortex-M7, times it with a small model of that processor
(`tools/m7time.py`) and adds 230 cycles for every 32 bytes from the plugin's buffer, which is slow memory. Two
measurements on a Bento set the scale. CPU use in the four blocks that got each version turned off:

| | measured | model |
|---|---|---|
| 0.1.1 | 5.7 5.5 5.2 6.7% | 5.4 5.6 5.6 6.5% |
| 0.1.2 | 5.2 6.3 5.6 5.0% | 5.0 6.6 5.8 5.6% |

What the model says, as a share of the 5% a plugin may use:

| | average | worst four blocks in a row |
|---|---|---|
| 0.1.2, turned off on the device | 93% | 116% |
| `DECIM=4` | 62% | 64% |
| `DECIM=3` | 79% | 87% |
| Permafrost Live, memory full | 61% | 69% |

The real numbers are on the Bento's Developer tab.

### Files

| File | |
|---|---|
| `src/permafrost/permafrost_engine.h` | The sound. Plain C99 without SDK or libm |
| `src/permafrost/permafrost_pause.h` | Fades around the gaps in which the Bento mutes the track |
| `src/permafrost/permafrost_live.h` | When Permafrost Live listens, holds and fades |
| `src/permafrost/permafrost.c` | Connects it to the SDK: parameters, buttons, descriptor |
| `src/permafrost/permafrost_tables.h` | Sine and level tables, made by `tools/mktables.py` |
| `test/`, `tools/` | Tests, offline renderer, CPU load model, card deployment |

### How it fits

The original is an Axoloti object with 5 MB of memory and a background thread. A track insert
gets 64 KB, and everything has to run inside the audio callback. So this version stores
spectra as 8-bit log magnitudes, merges older frames in pairs (each band keeps the louder one), gives
every band its own copy of the snippet it plays, and cuts each hop's work into about 180 small steps spread
over the audio blocks.

What is lost against the original: everything above 5.2 (or 7) kHz, memory beyond about 5 seconds and the
finer detail of older moments (31 stored spectra in place of 200; Permafrost Live has 237 and reaches back 38 s), the slow creep inside a snippet,
and a stereo position for every snippet: one channel is made, and an allpass turns it into the other.

## License

BSD 2-Clause, see [LICENSE](LICENSE). Not made or endorsed by 1010music.
