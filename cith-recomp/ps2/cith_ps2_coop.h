#pragma once

#include "ps2_runtime.h"

#include <cstdint>

namespace cith
{
    using CallGuest4Fn = uint32_t (*)(PS2Runtime &, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    using HostReadyCallback = void (*)(uint8_t *rdram, PS2Runtime *runtime);
    using QueueCaptionFn = void (*)(uint8_t *rdram, const char *text, int16_t x, int16_t y,
                                    float scale, uint8_t r, uint8_t g, uint8_t b, uint8_t a);

    void coopInit();
    void coopShutdown();

    bool coopIsSessionActive();
    int coopRole(); // 0=none, 1=host, 2=guest
    int coopLocalSeat();

    void coopBindEeContext(uint8_t *rdram, PS2Runtime *runtime, CallGuest4Fn callGuest4Fn);
    void coopSetHostReadyCallback(HostReadyCallback cb);
    int coopPollSessionAttachment(uint8_t *rdram, PS2Runtime *runtime);
    void coopLeaveToMenu();
    void coopPublishFrontendStart(uint32_t mode);
    bool coopGuestFrontendEntering();
    uint32_t coopGuestStartMode();

    // Win32-compatible modal text input bridge for shared coop/pal-nickname.c & coop/pal-join-address.c
    void coopSetTextInputState(uint32_t menuKeys, bool ctrlDown, bool shiftDown, bool tabDown, const char *clipboard);
    bool coopDispatchTextEvent(uint32_t msg, uint32_t wp, uint32_t lp);

    // EE guest thread hooks (called from cith_ps2_overrides.cpp)
    void coopOnFrontendFrame(uint8_t *rdram, PS2Runtime *runtime, CallGuest4Fn callGuest4Fn);
    void coopOnMainRender(uint8_t *rdram, PS2Runtime *runtime, CallGuest4Fn callGuest4Fn);
    void coopBeginMainRenderCamera(uint8_t *rdram);
    void coopEndMainRenderCamera(uint8_t *rdram);
    // True while the bonus spectator camera replaced this frame's camera (the object QA preview then waits).
    bool coopSpectatorCameraActive();
    void coopOnPlayerRender(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                            PS2Runtime::RecompiledFunction origPlayerRender, CallGuest4Fn callGuest4Fn);
    void coopOnAnimRender(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                          PS2Runtime::RecompiledFunction origAnimRender);
    void coopOnAnimRenderListItem(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                                  PS2Runtime::RecompiledFunction origAnimRenderListItem, CallGuest4Fn callGuest4Fn);
    void coopOnVif1Mark(PS2Runtime &runtime, uint32_t tbp0);
    void coopAfterSpritesRender(uint8_t *rdram, PS2Runtime *runtime, CallGuest4Fn callGuest4Fn);
    void coopDrawLobbyNotices(uint8_t *rdram, QueueCaptionFn queueCaptionFn);
    bool coopHubIsGuestAtHostNode(uint8_t *rdram);
    // Xbox read_host_location (peer connected, valid record) and the `consumed` / `sent` visit counters.
    bool coopReadHostLocation(unsigned &seq, unsigned &level, unsigned &room);
    bool coopHostStartedInLevel();
    bool coopTakePendingClipboard(std::string &out);
    uint32_t coopGuestConsumedVisit();
    void coopGuestConsumeVisit(uint32_t seq);
    uint32_t coopHostHouseVisit();
} // namespace cith

extern "C" void pal_lobby_notice_push(const char *message, uint32_t accent_argb, uint32_t duration_ms);
