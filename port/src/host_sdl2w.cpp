// SPDX-License-Identifier: GPL-3.0-or-later
// sdl2w host (docs/DESIGN-SDL2W-PORT.md), phase 1: the build foundation. Opens
// an sdl2w window (GPU mode) and shows the software PPU's frame; every
// Port_Host* function is implemented minimally. Input, audio, the options
// menu, save states and the scenario harness come in later phases.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

#include "lib/sdl2w/Store.h"
#include "lib/sdl2w/Window.h"

extern "C" {
#include "port.h"
}

namespace {

constexpr int kWindowScale = 3;

std::unique_ptr<sdl2w::Store> sStore;
std::unique_ptr<sdl2w::Window> sWindow;
SDL_Renderer* sRenderer;
SDL_Texture* sTexture;
int sTexW, sTexH;
bool sInitialized;

std::string sRomPath = "fe8_" FE8_ROM_REGION_LOWER ".gba";
std::string sSavePath = "fe8_" FE8_ROM_REGION_LOWER ".sav";
uint64_t sMaxFrames; // 0 = run until the window is closed
uint64_t sPresented;
bool sSkipIntro;
uint64_t sComboAt; // test aid: hold A+B+Start+Select from this frame on (0 = off)
std::vector<uint32_t> sFrame; // the frame Port_RunFrame produced during this step
int sFrameW, sFrameH;
bool sFrameFresh;

void DrawFrame()
{
    if (sFrame.empty())
        return;
    if (!sTexture || sTexW != sFrameW || sTexH != sFrameH) {
        if (sTexture)
            SDL_DestroyTexture(sTexture);
        sTexture = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING,
                                     sFrameW, sFrameH);
        if (!sTexture)
            return;
        sTexW = sFrameW;
        sTexH = sFrameH;
    }
    if (sFrameFresh) {
        SDL_UpdateTexture(sTexture, nullptr, sFrame.data(), sFrameW * (int)sizeof(uint32_t));
        sFrameFresh = false;
    }
    int outW, outH;
    SDL_GetRendererOutputSize(sRenderer, &outW, &outH);
    int scale = outH / sFrameH < outW / sFrameW ? outH / sFrameH : outW / sFrameW;
    if (scale < 1)
        scale = 1;
    const SDL_Rect dst = { (outW - sFrameW * scale) / 2, (outH - sFrameH * scale) / 2, sFrameW * scale,
                           sFrameH * scale };
    SDL_SetRenderDrawColor(sRenderer, 0, 0, 0, 255);
    SDL_RenderClear(sRenderer);
    SDL_RenderCopy(sRenderer, sTexture, nullptr, &dst);
}

} // namespace

extern "C" {

int Port_HostSkipIntro(void)
{
    return sSkipIntro;
}

bool Port_HostInit(const PortHostConfig* cfg)
{
    for (int i = 1; i < cfg->argc; i++) {
        const std::string a = cfg->argv[i];
        if (a == "--frames" && i + 1 < cfg->argc)
            sMaxFrames = strtoull(cfg->argv[++i], nullptr, 10);
        else if (a == "--skip-intro")
            sSkipIntro = true;
        else if (a == "--combo-at" && i + 1 < cfg->argc)
            sComboAt = strtoull(cfg->argv[++i], nullptr, 10);
        else if (a == "--save" && i + 1 < cfg->argc)
            sSavePath = cfg->argv[++i];
        else if (a == "--rom" && i + 1 < cfg->argc)
            sRomPath = cfg->argv[++i];
        else if (a.rfind("--", 0) != 0)
            sRomPath = a;
    }
    try {
        sdl2w::Window::init();
        sStore = std::make_unique<sdl2w::Store>();
        sWindow = std::make_unique<sdl2w::Window>(
            *sStore, sdl2w::Window2Params{ .mode = sdl2w::DrawMode::GPU,
                                           .title = "Super Sacred Stones",
                                           .w = GBA_SCREEN_WIDTH * kWindowScale,
                                           .h = GBA_SCREEN_HEIGHT * kWindowScale,
                                           .x = SDL_WINDOWPOS_CENTERED,
                                           .y = SDL_WINDOWPOS_CENTERED,
                                           .renderW = GBA_SCREEN_WIDTH,
                                           .renderH = GBA_SCREEN_HEIGHT,
                                           .controllerAsKeys = false,
                                           .resizable = true,
                                           .windowSizedIntermediate = true,
                                           .useIntermediate = false });
    } catch (const std::exception& e) {
        Port_Log("sdl2w: init failed: %s", e.what());
        return false;
    }
    sRenderer = sWindow->getDraw().getSdlRenderer();
    if (!sRenderer) {
        Port_Log("sdl2w: no renderer");
        return false;
    }
    sInitialized = true;
    return true;
}

void Port_HostRunLoop(void)
{
    sWindow->setInitTimeMax(0);
    sWindow->startRenderLoop([] { return true; }, [] {}, [] {
        if (!Port_GameStep())
            return false;
        DrawFrame();
        // Frame limit applied after drawing, so the last frame is presented.
        return !(sMaxFrames && sPresented >= sMaxFrames);
    });
}

void Port_HostShutdown(void)
{
    if (sTexture)
        SDL_DestroyTexture(sTexture);
    sTexture = nullptr;
    sWindow.reset();
    sStore.reset();
    if (sInitialized)
        sdl2w::Window::unInit();
    sInitialized = false;
}

bool Port_HostPresent(const uint32_t* abgr, int width, int height)
{
    // Only records the frame: the loop callback draws it (sdl2w presents).
    sFrame.assign(abgr, abgr + (size_t)width * (size_t)height);
    sFrameW = width;
    sFrameH = height;
    sFrameFresh = true;
    ++sPresented;
    return true;
}

uint16_t Port_HostPollKeys(void)
{
    const Uint8* k = SDL_GetKeyboardState(nullptr);
    uint16_t keys = 0;
    if (k[SDL_SCANCODE_X]) keys |= PORT_KEY_A;
    if (k[SDL_SCANCODE_Z]) keys |= PORT_KEY_B;
    if (k[SDL_SCANCODE_BACKSPACE]) keys |= PORT_KEY_SELECT;
    if (k[SDL_SCANCODE_RETURN]) keys |= PORT_KEY_START;
    if (k[SDL_SCANCODE_RIGHT]) keys |= PORT_KEY_RIGHT;
    if (k[SDL_SCANCODE_LEFT]) keys |= PORT_KEY_LEFT;
    if (k[SDL_SCANCODE_UP]) keys |= PORT_KEY_UP;
    if (k[SDL_SCANCODE_DOWN]) keys |= PORT_KEY_DOWN;
    if (k[SDL_SCANCODE_S]) keys |= PORT_KEY_R;
    if (k[SDL_SCANCODE_A]) keys |= PORT_KEY_L;
    if (sComboAt && Port_FrameCount() >= sComboAt && Port_FrameCount() < sComboAt + 10)
        keys |= PORT_KEY_A | PORT_KEY_B | PORT_KEY_START | PORT_KEY_SELECT;
    return keys;
}

void Port_HostQueueAudio(const int16_t* samples, int frames)
{
    (void)samples;
    (void)frames;
}

void Port_HostWaitFrame(void)
{
    // The renderer's VSync paces the frame in Port_HostPresent.
}

void Port_HostRumble(float low, float high, float pulse, int pulseMs)
{
    (void)low;
    (void)high;
    (void)pulse;
    (void)pulseMs;
}

void Port_HostFrameBoundary(void)
{
}

uint8_t* Port_HostLoadRom(size_t* size, const char* error)
{
    if (error) // no picker yet: nobody to ask for another file
        return nullptr;
    FILE* f = fopen(sRomPath.c_str(), "rb");
    if (!f) {
        Port_Log("can't open ROM %s (pass it as an argument)", sRomPath.c_str());
        return nullptr;
    }
    constexpr long kMaxRomSize = 32 * 1024 * 1024; // GBA cartridge address space
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return nullptr;
    }
    const long len = ftell(f);
    if (len <= 0 || len > kMaxRomSize || fseek(f, 0, SEEK_SET) != 0) {
        Port_Log("bad ROM size for %s", sRomPath.c_str());
        fclose(f);
        return nullptr;
    }
    uint8_t* data = (uint8_t*)malloc((size_t)len);
    if (!data || fread(data, 1, (size_t)len, f) != (size_t)len) {
        fclose(f);
        free(data);
        return nullptr;
    }
    fclose(f);
    *size = (size_t)len;
    return data;
}

void Port_HostRomAccepted(const uint8_t* rom, size_t size)
{
    (void)rom;
    (void)size;
}

void Port_HostLoadSave(uint8_t* data, size_t size)
{
    FILE* f = fopen(sSavePath.c_str(), "rb");
    if (!f)
        return;
    if (fread(data, 1, size, f) != size)
        Port_Log("save file %s is short", sSavePath.c_str());
    fclose(f);
}

void Port_HostWriteSave(const uint8_t* data, size_t size)
{
    FILE* f = fopen(sSavePath.c_str(), "wb");
    if (!f)
        return;
    fwrite(data, 1, size, f);
    fclose(f);
}

} // extern "C"

int main(int argc, char** argv)
{
    return Port_Main(argc, argv);
}
