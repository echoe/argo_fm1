# GEN: Tessera styles and generated tracks

Set the arp's MODE to GEN. **ARP > GEN** has DENS, CHORD, EVOLVE, STYLE. The next tap, **GEN 2**, has
SHAPE. STYLE lists Argo's eight styles, then these:

| Style | What it does | SHAPE | DENS | EVOLVE |
|---|---|---|---|---|
| TURING | looping shift register | loop length 2..16 (middle: 8) | thins | chance a bit flips |
| EUC-SEQ | 16-step Euclidean | rotation | hits | mutates |
| MARKOV | chain of chance | tension (leaps) | density | mutates |
| MORPH | crossfades two rhythms | A to B | thins | mutates |
| ATLAS | Grids drum map | map X | fill | chaos |
| BALLS | bouncing balls | angle | thins | mutates |
| FALL | falling leaves | wind | thins | mutates |
| AWAKE | two loops of different lengths | length A | chance | mutates |
| POLY | four clock dividers | divider set (8) | thins | mutates |
| QUAD | four-cell row | direction | chance | mutates |
| STARS | scrolling star field | crosshair height | stars | unlocks the loop |
| SERIES | infinity series | start point | thins | mutates |
| CHORDS | progressions | which progression | HOLD / BEAT / STEP | mutates |
| CELLS | cellular automaton | rule | how full a sown row is | mutates |
| GROW | L-system plant | plant | thins | mutates |

Not ported: ANSWER (tied to Tessera's sequencer), ATLAS's genre banks, the second-page settings of each
generator, QUAD's links between tracks, and GENERATE (Tessera's whole-project roll).

The generators are Tessera's `gen.c`, `gen.h` and `gen_grids.h` (v3.7.8), unchanged, in
`firmware/src/tessera/`. Copyright (C) 2026 Theo Dainis, GPL-3.0-only. See
<https://github.com/Rastapopolix/tessera> for the sources each generator is adapted from.
