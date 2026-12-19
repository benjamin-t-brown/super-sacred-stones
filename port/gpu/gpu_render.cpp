// SPDX-License-Identifier: GPL-3.0-or-later
// fire-emblem-ss-recomp — GPU renderer: drawing on the SDL2 renderer.
// See gpu_render.h and docs/DESIGN-SDL2W-PORT.md section 4.
#include "gpu_render.h"

namespace gpu {

namespace {

// Three native-resolution targets (see gpu_render.h): roles rotate on Publish.
SDL_Texture* sTarget[3];
int sPending, sCurrent = 1, sPrevious = 2;
int sPublished;  // 0, 1 or 2+: how many of current/previous hold a picture
bool sPendingDrawn;
int sTargetW;
SDL_Texture* sStaging;  // software frame upload for UploadSoftware
int sStagingW;

void DestroyTargets()
{
    for (SDL_Texture*& t : sTarget) {
        if (t)
            SDL_DestroyTexture(t);
        t = nullptr;
    }
    sTargetW = 0;
    sPending = 0;
    sCurrent = 1;
    sPrevious = 2;
    sPublished = 0;
    sPendingDrawn = false;
}

bool EnsureTargets(SDL_Renderer* renderer, int width)
{
    if (sTarget[0] && sTarget[1] && sTarget[2] && sTargetW == width)
        return true;
    DestroyTargets();
    for (SDL_Texture*& t : sTarget) {
        t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, width, GPU_LINES);
        if (!t) {
            DestroyTargets();
            return false;
        }
    }
    sTargetW = width;
    return true;
}

// Renders into the pending target (the current and previous pictures stay).
bool Begin(SDL_Renderer* renderer, int width)
{
    sPendingDrawn = false;
    if (!EnsureTargets(renderer, width))
        return false;
    return SDL_SetRenderTarget(renderer, sTarget[sPending]) == 0;
}

// Leaves the renderer in its default state; true when the frame is good.
bool End(SDL_Renderer* renderer, bool ok)
{
    ok = SDL_RenderSetClipRect(renderer, nullptr) == 0 && ok;
    ok = SDL_SetRenderTarget(renderer, nullptr) == 0 && ok;
    sPendingDrawn = ok;
    return ok;
}

}  // namespace

bool Draw(SDL_Renderer* renderer, int width, const GpuPlan& plan, bool corrupt)
{
    if (!Begin(renderer, width))
        return false;
    bool ok = SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE) == 0;

    // A band is drawn inside the clip rectangle of its lines. (Vita phase: the
    // clip rectangle and, later, SDL_RenderGeometry are the calls to check on
    // the Vita's renderer.)
    for (int i = 0; i < plan.bandCount && ok; i++) {
        const GpuBand& band = plan.band[i];
        const SDL_Rect clip = { 0, band.first, width, band.count };
        ok = SDL_RenderSetClipRect(renderer, &clip) == 0;  // Vita phase: per-band clip rectangle

        // Backdrop colour first; layers and sprites go over it in later tasks.
        uint32_t c = plan.backdrop[i];
        if (corrupt)
            c ^= 0x00FF00FFu;  // test hook: visibly wrong output
        const SDL_Rect fill = { 0, band.first, width, band.count };
        ok = ok && SDL_SetRenderDrawColor(renderer, (Uint8)c, (Uint8)(c >> 8), (Uint8)(c >> 16), 255) == 0;
        ok = ok && SDL_RenderFillRect(renderer, &fill) == 0;
    }
    return End(renderer, ok);
}

bool UploadSoftware(SDL_Renderer* renderer, int width, const uint32_t* abgr)
{
    if (!sStaging || sStagingW != width) {
        if (sStaging)
            SDL_DestroyTexture(sStaging);
        sStaging = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, width, GPU_LINES);
        sStagingW = sStaging ? width : 0;
        if (!sStaging)
            return false;
        SDL_SetTextureBlendMode(sStaging, SDL_BLENDMODE_NONE);
    }
    if (SDL_UpdateTexture(sStaging, nullptr, abgr, width * 4) != 0 || !Begin(renderer, width))
        return false;
    bool ok = SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE) == 0;
    ok = ok && SDL_RenderCopy(renderer, sStaging, nullptr, nullptr) == 0;
    return End(renderer, ok);
}

void Publish()
{
    if (!sPendingDrawn)
        return;
    const int freed = sPrevious;
    sPrevious = sCurrent;
    sCurrent = sPending;
    sPending = freed;
    sPendingDrawn = false;
    if (sPublished < 2)
        sPublished++;
}

SDL_Texture* Target()
{
    return sPublished >= 1 ? sTarget[sCurrent] : nullptr;
}

SDL_Texture* Previous()
{
    return sPublished >= 2 ? sTarget[sPrevious] : nullptr;
}

bool ReadBack(SDL_Renderer* renderer, std::vector<uint32_t>* pixels, int* width)
{
    if (!sPendingDrawn || !sTarget[sPending] || SDL_SetRenderTarget(renderer, sTarget[sPending]) != 0)
        return false;
    pixels->assign((size_t)sTargetW * GPU_LINES, 0);
    const int rc = SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_ABGR8888, pixels->data(), sTargetW * 4);
    const bool restored = SDL_SetRenderTarget(renderer, nullptr) == 0;
    *width = sTargetW;
    return rc == 0 && restored;
}

void Shutdown()
{
    DestroyTargets();
    if (sStaging)
        SDL_DestroyTexture(sStaging);
    sStaging = nullptr;
    sStagingW = 0;
}

}  // namespace gpu
