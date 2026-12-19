// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — GPU renderer: drawing on the SDL2 renderer.
// Uses only SDL_RenderCopy/Ex, render targets, SDL_CreateTexture/UpdateTexture,
// the standard blend modes, SDL_RenderFillRect, SDL_RenderSetClipRect and
// (affine only, later) SDL_RenderGeometry.
#ifndef PORT_GPU_RENDER_H
#define PORT_GPU_RENDER_H

#include <SDL2/SDL.h>

#include <vector>

#include "gpu.h"

namespace gpu {

// Three native-resolution targets (width x 160): the frame being drawn, the
// current picture and the one before it (frame blending mixes those two).
// Draw and UploadSoftware only ever write the pending target; Publish makes it
// the current picture once the host accepts the frame, so a failed draw or a
// skipped presentation never replaces a good picture.

// Draws the planned bands into the pending target, the 240 pixel GBA picture at
// column `origin` of a `width` wide frame (the columns outside it keep what the
// target holds: for a widescreen frame the caller first puts the CPU-composed
// pillars there with UploadSoftware): the backdrop, then the text
// BG layers by priority from cached per-layer textures. `corrupt` is the oracle's
// test hook: the output is deliberately wrong. Returns false on any renderer
// error (the frame then falls back to the software picture). Leaves the
// renderer's target unset.
bool Draw(SDL_Renderer* renderer, int width, int origin, const GpuSnapshot& snapshot, const GpuPlan& plan, bool corrupt);

// Why the last Draw returned false: GPU_FB_SPRITE_ORDER or GPU_FB_RENDERER.
int DrawFallbackReason();

// Puts the software frame into the pending target instead (a frame the GPU
// path does not draw but that must live in the targets: frame blending and the
// oracle's exact fallback check). Replaces a failed Draw of the same frame.
bool UploadSoftware(SDL_Renderer* renderer, int width, const uint32_t* abgr);

// The pending target becomes the current picture and the current one the
// previous. Only after a successful Draw or UploadSoftware.
void Publish();

// The current picture and the one before it (null until published).
SDL_Texture* Target();
SDL_Texture* Previous();

// Reads the pending target (the last Draw/UploadSoftware) back as ABGR8888
// (width x 160) for the oracle.
bool ReadBack(SDL_Renderer* renderer, std::vector<uint32_t>* pixels, int* width);

void Shutdown();

}  // namespace gpu

#endif
