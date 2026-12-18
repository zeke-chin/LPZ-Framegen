# Subtitle client sources

Imported from [zeke-chin/gta6-subs-ps5 at dec397d](https://github.com/zeke-chin/gta6-subs-ps5/tree/dec397d07e0aa383c7e59ef51f6705b4810bfa0f).
Paths match upstream. The combined work is GPL-3.0-only. Preserve each file's
SPDX terms, including GPL-3.0-or-later for the original overlay code. For
HearBridge see ps5/third_party/hearbridge/{UPSTREAM.txt,LICENSE,NOTICE}.

The G6SP header, layer parser, tile packing, lyric math, bilinear sampling,
equalizer, radio and audio sources are unchanged from that revision.

Local adaptations are confined to these files.

- `ps5/common/game_build.h` also recognizes LPZ's reflection setting.
- `ps5/report/main.c` removes the separate pool patch, overlay loader and
  launch watcher. It ties verified reporting to the active LPZ output,
  negotiates features per build, and handles initialization and safe stop
  for the embedded worker and the diagnostic process.
- `ps5/report/net.c` and `net.h` add a nonblocking version check before
  publication, atomic connection state and a joinable network thread.
  `util.h` allows the host tests to select a temporary data directory.
  `util.c` flushes the report log to disk after each line.
- `ps5/overlay/subs_blend_cs.ll` and its GLSL reference `subs_blend.comp`
  read the LPZ frame pair's latched job table and animation time and
  respect the XRS Sync rewrite gate.
