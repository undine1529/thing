# Changes from your original files

Renderer.cpp / Renderer.hpp
- Screen-space (through-mode) draws: UVs are now scaled to texels. GE through mode doesn't use 0..1 UVs.
  If sprites look wrong in PPSSPP, this is the first thing to flip (remove uScale/vScale in issue()).
- Textures stored as 4444 by default (half the RAM). Define TH14_TEX_8888 for full quality.
- LRU texture eviction above TEX_BUDGET (12 MB, tune on device). Runs only after sceGuSync, never evicts this frame's textures.
- upload(): column spans precomputed (no per-pixel 64-bit divides).
- Separate log_once flags for clear/copy/resample/arena-full so each prints once.
- commit(): frames with no draws still wait for vblank (no busy spin).
- release() keeps the texture byte counter correct.

main.cpp
- Square -> Ctrl (0x1d) for dialogue skip.

New: Makefile (starter, runtime sources still to be added).

Still not done: render-to-texture/copy/resample, audio, line/point topologies, texture swizzle/VRAM, PARAM.SFO icon.
Nothing here has been compiled or run.
