# Sound chip sources

The files here are unmodified copies of the following upstream revisions.

- [ymfm](https://github.com/aaronsgiles/ymfm/tree/7c14828549bcfc0fde5347aa32518eb25386d68b)
  by Aaron Giles, [BSD 3-Clause](ymfm/LICENSE). The OPN translation unit
  provides YM2612 and shares code with other OPN chips, so it also needs
  the FM, SSG and ADPCM sources. Other chip families and examples are omitted.
- [emu76489](https://github.com/digital-sound-antiques/emu76489/tree/bf4ac14ac580d6276341b3b821636d2c1d1b3c52)
  by Mitsutaka Okazaki, [MIT](emu76489/LICENSE). Only the C core and its
  header are used. The wrapper handles data bytes following non-tone latches.

Keep the corresponding license files with binary distributions.
