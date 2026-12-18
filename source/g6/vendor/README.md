# Subtitle client sources

Imported from [zeke-chin/gta6-subs-ps5 at f3a7e4a](https://github.com/zeke-chin/gta6-subs-ps5/tree/f3a7e4ab0a6a39072337e734afe99b419b850e24).
Paths match upstream. GPL-3.0-only for the combined work. Preserve each file's
SPDX terms, including GPL-3.0-or-later for the original overlay code. For
HearBridge see ps5/third_party/hearbridge/{UPSTREAM.txt,LICENSE,NOTICE}.

Local changes to ps5/report/main.c remove the pool patch, overlay loader and
launcher thread, select the LPZ transport, tie verified reporting and audio
to the active 4K output, and add a thread entry for the combined build. The server protocol, game verification and tile packing stay
upstream. The GPU entry point is adapted for LPZ in ps5/overlay/subs_blend_cs.ll
and its GLSL reference ps5/overlay/subs_blend.comp.
