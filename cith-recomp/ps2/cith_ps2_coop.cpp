#include "cith_ps2_coop.h"
#include "cith_ps2_addrs.h"
#include "cith_ps2_gl_gs.h"
#include "cith_ps2_pal_bridge.h"
#include "cith_settings.h"
#include "ps2_runtime.h"
#include "../shared/cith_guest_abi.h"

extern "C" {
#include "pal-avatar-fade.h"
#include "pal-bonus-sync.h"
#include "pal-camera.h"
#include "pal-gpu-tint.h"
#include "pal-lobby-notice.h"
#include "pal-lobby.h"
#include "pal-menu-paint.h"
#include "pal-motion.h"
#include "pal-net.h"
#include "pal-online-ui.h"
#include "pal-pause.h"
#include "pal-platform.h"
#include "pal-player-stock.h"
#include "pal-player-tint.h"
#include "pal-player.h"
#include "pal-profile-preview.h"
#include "pal-seat-inbox.h"
#include "pal-spectator.h"
#include "pal-sprite.h"
#include "pal-store.h"
#include "pal-world-text.h"
#include "pal-bubble-visual.h"
#include "pal-gpu-tint.h"
#include "pal-player-tint.h"
#include "pal-sprite.h"
#include "pal-team.h"
}
#include "cith_ps2_stock_sync.h"
#include "cith_settings.h"

namespace
{
    uint64_t g_peerWaitStartMs = 0u;
    bool g_rescueShaderActive = false;
    bool g_reviveHintPending = false;
    float g_reviveHintView[3]{};
}

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace cith
{
    namespace
    {
        using namespace cith_ps2_addrs;

        enum
        {
            kPartBody = 0,
            kPartHat = 1,
            kPartUmbrella = 2,
            kPartCount = 3,

            kModelSize = 0xA0,
            kModelResource = 0x04,
            kModelClip = 0x08,
            kModelBlendFlags = 0x10,
            kModelOverrides = 0x48,
            kModelFraction = 0x54,
            kModelFrame = 0x5C,

            kResourceClips = 0x0C,
            kResourceClipCount = 0x10,
            kResourceMeshes = 0x2C,
            kClipFrameCount = 0x24,

            kHouseLevel = 1,
            kWaveClip = 1,
            kWaveSamplesPerSecond = 30,
            kPreviewHeightPx = 480,

            // Actor / FSM / traversal bubble offsets (1:1 with coop/pal-player-stock.c)
            kActorTypeOff = 0x50,
            kActorModelOff = 0x100,
            kHookModelSize = 0x9C,
            kRocketType = 12,
            kHookType = 7,
            kFsmStateCountOff = 0x04,
            kFsmStateCurrentOff = 0x0C,
            kZiplineState = 6,
            kPlayerBubbleWidthOff = 0x24,
            kPlayerBubbleHeightOff = 0x28,
            kPlayerBubbleFlagsOff = 0x34,
        };

        struct GuestPart
        {
            uint8_t model[kModelSize];
            float matrix[16];
        };
        static_assert(sizeof(GuestPart) == 0xE0, "PS2 GuestPart size");

        // Untouched EE RAM scratch region above LEVEL.REL (0x01EA5000..0x01EA6FFF):
        //   0x01EA5000..0x01EA64FF : 8 * 3 retained GuestPart structs (Body, Hat, Umbrella per seat)
        //   0x01EA6500..0x01EA679F : 3 retained preview GuestPart structs (Body, Hat, Umbrella)
        //   0x01EA6800..0x01EA68FF : Scratch 4x4 matrices for ANIM_GetMarker
        //   0x01EA6900..0x01EA6FFF : 8 retained mount GuestPart structs (Rocket / Hook per seat)
        constexpr uint32_t kCoopGuestPartsBase   = 0x01EA5000u;
        constexpr uint32_t kCoopPreviewPartsBase = 0x01EA6500u;
        constexpr uint32_t kCoopScratchMatVa     = 0x01EA6800u;
        constexpr uint32_t kCoopGuestMountsBase  = 0x01EA6900u;

        // Active EE guest thread context for synchronous extern "C" callbacks
        uint8_t *g_eeRdram = nullptr;
        PS2Runtime *g_eeRuntime = nullptr;
        CallGuest4Fn g_eeCallGuest4 = nullptr;
        HostReadyCallback g_hostReadyCb = nullptr;

        bool g_coopInited = false;
        bool g_coopEnteredGameplay = false;

        // Host <-> Guest location synchronization (<CITH_SESSION_DIR>/p1.location)
        uint32_t g_locSessionEpoch = 0u;
        uint32_t g_publishedLevel = 0xFFFFFFFFu;
        uint32_t g_publishedRoom = 0xFFFFFFFFu;
        uint32_t g_hostLocSeq = 0u;
        uint32_t g_guestAppliedSeq = 0u; // Xbox `consumed`: the newest host visit this guest has entered
        bool g_hostLocationSeen = false;
        bool g_hostStartedInLevel = false;
        uint64_t g_guestNextLocReadMs = 0u;
        uint64_t g_guestNextStartReadMs = 0u;
        uint64_t g_guestCampaignDeadlineMs = 0u;
        uint64_t g_guestStartDeadlineMs = 0u;
        uint64_t g_guestTitleRetryAtMs = 0u;
        uint32_t g_guestAppliedLevel = 0u;
        uint32_t g_guestAppliedRoom = 0u;
        uint32_t g_startSeqSent = 0u;
        uint32_t g_guestStartSeq = 0u;
        uint32_t g_guestStartMode = 0u;
        bool g_guestFrontendEntering = false;

        // Per-frame Cat pose capture & render tracking (matches coop/pal-player-stock.c 1:1)
        bool g_capturingLocalPlayer = false;
        bool g_capturingHouseCat = false;
        PalPlayerPose g_capturedLocal{};
        struct
        {
            unsigned visible = 0u;
            PalPlayerPart parts[kPartCount]{};
        } g_houseCapture{};

        struct
        {
            uint32_t level = 0u;
            uint32_t room = 0u;
            unsigned visible = 0u;
            unsigned hats = 0u;
            unsigned traversalVisible = 0u;
            float position[PAL_PLAYER_SEATS + 1][3]{};
            float hat[PAL_PLAYER_SEATS + 1][3]{};
            PalTraversalShell traversal[PAL_PLAYER_SEATS + 1]{};
        } g_bodyDraws{};

        struct
        {
            unsigned valid = 0u;
            uint64_t epoch = 0u;
            float pos[PAL_PLAYER_SEATS + 1][3]{};
        } g_houseSquad{};

        bool g_houseHostTagVisible = false;
        float g_houseHostTagAnchor[3]{};
        unsigned g_houseCompanionTags = 0u;
        float g_houseCompanionAnchors[PAL_PLAYER_SEATS + 1][3]{};

        // Preview Cat state
        struct
        {
            uint32_t modelVa = 0u;
            unsigned part = 0u;
            unsigned palette = 0u;
        } g_previewPart{};

        // Active procedural Cat coat material section state during ANIM_RenderListItem
        struct ActiveCatDrawState
        {
            bool active = false;
            unsigned palette = 0u;
            unsigned part = 0u;
            unsigned nextSection = 0u;
        };
        ActiveCatDrawState g_activeCatDraw{};

        struct PlayerRenderFrame
        {
            uint32_t savedRa = 0u;
            bool isHouse = false;
            bool syncOn = false;
            bool restorePlayerMat = false;
            uint32_t curLvl = 0u;
            uint32_t curRoom = 0u;
            float savedPlayerMat[16]{};
        };
        struct AnimRenderFrame
        {
            uint32_t savedRa = 0u;
            bool capture = false;
            uint32_t modelVa = 0u;
            uint32_t matrixVa = 0u;
        };
        struct AnimItemFrame
        {
            uint32_t savedRa = 0u;
            bool wantCoatOrFade = false;
            ActiveCatDrawState prevActive{};
        };
        std::vector<PlayerRenderFrame> g_playerRenderFrames;
        std::vector<AnimRenderFrame> g_animRenderFrames;
        std::vector<AnimItemFrame> g_animItemFrames;

        // Modal Win32 text-input hook bridge state (shared across UI thread & EE thread)
        std::atomic<int (*)(uint32_t, uint32_t, uint32_t)> g_win32TextHook{nullptr};
        std::atomic<uint32_t> g_modalMenuKeys{0u};
        std::atomic<bool> g_modalCtrlDown{false};
        std::atomic<bool> g_modalShiftDown{false};
        std::atomic<bool> g_modalTabDown{false};
        std::mutex g_clipboardMutex;
        std::string g_clipboardCache;
        std::string g_pendingSetClipboard;

        // Native BMPFONT + pal_menu_paint_draw Lobby Notices (matches coop/pal-spectator-hint.c:120-205 1:1)
        constexpr unsigned kMaxNotices = 3u;
        constexpr int kNoticeTopY = 18;
        constexpr int kNoticeHeight = 26;
        constexpr int kNoticeStep = 31;
        constexpr float kNoticePadX = 14.0f;

        struct LobbyNotice
        {
            char text[96]{};
            uint32_t accent = 0xFFDAB667u;
            uint64_t expiresMs = 0u;
        };
        std::mutex g_noticeMutex;
        std::array<LobbyNotice, kMaxNotices> g_notices{};
        unsigned g_noticeCount = 0u;

        // Bonus spectator camera state (1:1 port of coop/pal-session.c:1459-1561)
        unsigned g_spectatedSeat = 0u;
        unsigned g_spectatorTargets = 0u;
        int g_spectatorDirection = 0;
        bool g_spectatorCameraSaved = false;
        float g_savedSpectatorView[16]{};
        float g_savedSpectatorWorld[16]{};

        inline uint32_t rd32(const uint8_t *rdram, uint32_t va)
        {
            uint32_t v = 0u;
            std::memcpy(&v, rdram + (va & PS2_RAM_MASK), 4);
            return v;
        }

        inline uint16_t rd16(const uint8_t *rdram, uint32_t va)
        {
            uint16_t v = 0u;
            std::memcpy(&v, rdram + (va & PS2_RAM_MASK), 2);
            return v;
        }

        inline void wr32(uint8_t *rdram, uint32_t va, uint32_t v)
        {
            std::memcpy(rdram + (va & PS2_RAM_MASK), &v, 4);
        }

        inline void wr16(uint8_t *rdram, uint32_t va, uint16_t v)
        {
            std::memcpy(rdram + (va & PS2_RAM_MASK), &v, 2);
        }

        bool finiteMatrix(const float m[16])
        {
            for (int i = 0; i < 16; ++i)
            {
                if (!std::isfinite(m[i]))
                    return false;
            }
            return (std::fabs(m[0]) + std::fabs(m[5]) + std::fabs(m[10])) > 1e-4f;
        }

        float clampFraction(float v)
        {
            if (!std::isfinite(v) || v < 0.0f)
                return 0.0f;
            return v > 1.0f ? 1.0f : v;
        }

        // Column-major 4x4 multiplication: out = a * b
        void mulMat4ColMajor(float out[16], const float a[16], const float b[16])
        {
            float r[16];
            for (int col = 0; col < 4; ++col)
            {
                for (int row = 0; row < 4; ++row)
                {
                    r[col * 4 + row] = a[0 * 4 + row] * b[col * 4 + 0] +
                                       a[1 * 4 + row] * b[col * 4 + 1] +
                                       a[2 * 4 + row] * b[col * 4 + 2] +
                                       a[3 * 4 + row] * b[col * 4 + 3];
                }
            }
            std::memcpy(out, r, sizeof(r));
        }

        // General 4x4 matrix inverse (column-major) for reconstructing model-local position in cith_coat
        bool invertMat4ColMajor(const float m[16], float invOut[16])
        {
            float inv[16];
            inv[0] = m[5]  * m[10] * m[15] - m[5]  * m[11] * m[14] - m[9]  * m[6]  * m[15] +
                     m[9]  * m[7]  * m[14] + m[13] * m[6]  * m[11] - m[13] * m[7]  * m[10];
            inv[4] = -m[4]  * m[10] * m[15] + m[4]  * m[11] * m[14] + m[8]  * m[6]  * m[15] -
                      m[8]  * m[7]  * m[14] - m[12] * m[6]  * m[11] + m[12] * m[7]  * m[10];
            inv[8] = m[4]  * m[9]  * m[15] - m[4]  * m[11] * m[13] - m[8]  * m[5]  * m[15] +
                     m[8]  * m[7]  * m[13] + m[12] * m[5]  * m[11] - m[12] * m[7]  * m[9];
            inv[12] = -m[4]  * m[9]  * m[14] + m[4]  * m[10] * m[13] + m[8]  * m[5]  * m[14] -
                       m[8]  * m[6]  * m[13] - m[12] * m[5]  * m[10] + m[12] * m[6]  * m[9];
            inv[1] = -m[1]  * m[10] * m[15] + m[1]  * m[11] * m[14] + m[9]  * m[2]  * m[15] -
                      m[9]  * m[3]  * m[14] - m[13] * m[2]  * m[11] + m[13] * m[3]  * m[10];
            inv[5] = m[0]  * m[10] * m[15] - m[0]  * m[11] * m[14] - m[8]  * m[2]  * m[15] +
                     m[8]  * m[3]  * m[14] + m[12] * m[2]  * m[11] - m[12] * m[3]  * m[10];
            inv[9] = -m[0]  * m[9]  * m[15] + m[0]  * m[11] * m[13] + m[8]  * m[1]  * m[15] -
                      m[8]  * m[3]  * m[13] - m[12] * m[1]  * m[11] + m[12] * m[3]  * m[9];
            inv[13] = m[0]  * m[9]  * m[14] - m[0]  * m[10] * m[13] - m[8]  * m[1]  * m[14] +
                      m[8]  * m[2]  * m[13] + m[12] * m[1]  * m[10] - m[12] * m[2]  * m[9];
            inv[2] = m[1]  * m[6]  * m[15] - m[1]  * m[7]  * m[14] - m[5]  * m[2]  * m[15] +
                     m[5]  * m[3]  * m[14] + m[13] * m[2]  * m[7]  - m[13] * m[3]  * m[6];
            inv[6] = -m[0]  * m[6]  * m[15] + m[0]  * m[7]  * m[14] + m[4]  * m[2]  * m[15] -
                      m[4]  * m[3]  * m[14] - m[12] * m[2]  * m[7]  + m[12] * m[3]  * m[6];
            inv[10] = m[0]  * m[5]  * m[15] - m[0]  * m[7]  * m[13] - m[4]  * m[1]  * m[15] +
                      m[4]  * m[3]  * m[13] + m[12] * m[1]  * m[7]  - m[12] * m[3]  * m[5];
            inv[14] = -m[0]  * m[5]  * m[14] + m[0]  * m[6]  * m[13] + m[4]  * m[1]  * m[14] -
                       m[4]  * m[2]  * m[13] - m[12] * m[1]  * m[6]  + m[12] * m[2]  * m[5];
            inv[3] = -m[1]  * m[6]  * m[11] + m[1]  * m[7]  * m[10] + m[5]  * m[2]  * m[11] -
                      m[5]  * m[3]  * m[10] - m[9]  * m[2]  * m[7]  + m[9]  * m[3]  * m[6];
            inv[7] = m[0]  * m[6]  * m[11] - m[0]  * m[7]  * m[10] - m[4]  * m[2]  * m[11] +
                     m[4]  * m[3]  * m[10] + m[8]  * m[2]  * m[7]  - m[8]  * m[3]  * m[6];
            inv[11] = -m[0]  * m[5]  * m[11] + m[0]  * m[7]  * m[9]  + m[4]  * m[1]  * m[11] -
                       m[4]  * m[3]  * m[9]  - m[8]  * m[1]  * m[7]  + m[8]  * m[3]  * m[5];
            inv[15] = m[0]  * m[5]  * m[10] - m[0]  * m[6]  * m[9]  - m[4]  * m[1]  * m[10] +
                      m[4]  * m[2]  * m[9]  + m[8]  * m[1]  * m[6]  - m[8]  * m[2]  * m[5];

            const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
            if (!std::isfinite(det) || std::fabs(det) < 1e-12f)
                return false;
            const float invDet = 1.0f / det;
            for (int i = 0; i < 16; ++i)
                invOut[i] = inv[i] * invDet;
            return true;
        }

        uint32_t stockModelVa(unsigned part)
        {
            switch (part)
            {
            case kPartBody:     return (kVa_Player != 0u) ? (kVa_Player + 0x100u) : 0u;
            case kPartHat:      return kVa_PLAYER_Hat_ad;
            case kPartUmbrella: return kVa_PLAYER_Umbrella_ad;
            default:            return 0u;
            }
        }

        bool isCatBodyResource(uint32_t resourceVa)
        {
            return resourceVa != 0u && (kVa_PLAYER_ae == 0u || resourceVa == kVa_PLAYER_ae);
        }

        bool validActorVa(uint32_t va)
        {
            return va >= 0x00100000u && va < PS2_RAM_SIZE - 0x200u;
        }

        bool ridingZipline(const uint8_t *rdram)
        {
            if (kVa_DYNAMSTATE_pFSM == 0u)
                return false;
            const uint32_t states = rd32(rdram, kVa_DYNAMSTATE_pFSM);
            if (states < 0x00100000u || states >= PS2_RAM_SIZE - 0x10u)
                return false;
            return rd32(rdram, states + kFsmStateCountOff) > kZiplineState &&
                   rd32(rdram, states + kFsmStateCurrentOff) == kZiplineState;
        }

        void captureMount(const uint8_t *rdram, PalPlayerPose &local)
        {
            const uint32_t rocket = (kVa_ROCKET_pActiveRocket != 0u) ? rd32(rdram, kVa_ROCKET_pActiveRocket) : 0u;
            if (validActorVa(rocket) && rd16(rdram, rocket + kActorTypeOff) == kRocketType)
            {
                const uint32_t model = rocket + kActorModelOff;
                std::memcpy(local.mount, rdram + (rocket & PS2_RAM_MASK), sizeof(local.mount));
                local.mount_kind = PAL_MOUNT_ROCKET;
                local.mount_clip = rd16(rdram, model + kModelClip);
                local.mount_frame = rd16(rdram, model + kModelFrame);
                std::memcpy(&local.mount_fraction, rdram + ((model + kModelFraction) & PS2_RAM_MASK),
                            sizeof(local.mount_fraction));
                local.mount_fraction = clampFraction(local.mount_fraction);
                return;
            }
            if (ridingZipline(rdram) && kVa_HOOKLINE_pHeldHookLine != 0u)
            {
                const uint32_t hook = rd32(rdram, kVa_HOOKLINE_pHeldHookLine);
                if (validActorVa(hook) && rd16(rdram, hook + kActorTypeOff) == kHookType)
                {
                    std::memcpy(local.mount, rdram + (hook & PS2_RAM_MASK), sizeof(local.mount));
                    local.mount_kind = PAL_MOUNT_HOOK;
                }
            }
        }

        uint16_t clipFrames(const uint8_t *rdram, uint32_t resourceVa, uint16_t clip)
        {
            if (resourceVa < 0x00100000u || resourceVa >= PS2_RAM_SIZE)
                return 0u;
            if (clip >= rd16(rdram, resourceVa + kResourceClipCount))
                return 0u;
            const uint32_t clipsVa = rd32(rdram, resourceVa + kResourceClips);
            if (clipsVa < 0x00100000u || clipsVa >= PS2_RAM_SIZE)
                return 0u;
            const uint32_t entryVa = rd32(rdram, clipsVa + 4u * clip);
            if (entryVa < 0x00100000u || entryVa >= PS2_RAM_SIZE)
                return 0u;
            return rd16(rdram, entryVa + kClipFrameCount);
        }

        void queuePeerMount(uint8_t *rdram, PS2Runtime &rt, CallGuest4Fn callGuest4Fn,
                            unsigned seat, const PalPlayerPose &remote)
        {
            if (!callGuest4Fn || seat == 0u || seat > PAL_PLAYER_SEATS || kVa_ANIM_Render == 0u)
                return;
            if (remote.mount[15] == 0.0f || !finiteMatrix(remote.mount))
                return;

            uint32_t source = 0u;
            size_t modelSize = 0u;
            uint16_t clip = 0u, frame = 0u;
            float fraction = 0.0f;
            if (remote.mount_kind == PAL_MOUNT_ROCKET)
            {
                uint32_t rocket = 0u;
                if (kVa_ROCKET_Lists != 0u)
                {
                    const uint32_t r0 = rd32(rdram, kVa_ROCKET_Lists);
                    const uint32_t r1 = rd32(rdram, kVa_ROCKET_Lists + 4u);
                    if (validActorVa(r0) && rd16(rdram, r0 + kActorTypeOff) == kRocketType)
                        rocket = r0;
                    else if (validActorVa(r1) && rd16(rdram, r1 + kActorTypeOff) == kRocketType)
                        rocket = r1;
                }
                if (rocket == 0u && kVa_ROCKET_pActiveRocket != 0u)
                {
                    const uint32_t active = rd32(rdram, kVa_ROCKET_pActiveRocket);
                    if (validActorVa(active) && rd16(rdram, active + kActorTypeOff) == kRocketType)
                        rocket = active;
                }
                if (rocket == 0u)
                    return;
                source = rocket + kActorModelOff;
                modelSize = kModelSize;
                clip = remote.mount_clip;
                frame = remote.mount_frame;
                fraction = clampFraction(remote.mount_fraction);
            }
            else
            {
                uint32_t hook = (kVa_HOOKLINE_pLiveList != 0u) ? rd32(rdram, kVa_HOOKLINE_pLiveList) : 0u;
                if (!validActorVa(hook) || rd16(rdram, hook + kActorTypeOff) != kHookType)
                {
                    hook = (kVa_HOOKLINE_pHeldHookLine != 0u) ? rd32(rdram, kVa_HOOKLINE_pHeldHookLine) : 0u;
                    if (!validActorVa(hook) || rd16(rdram, hook + kActorTypeOff) != kHookType)
                        return;
                }
                source = hook + kActorModelOff;
                modelSize = kHookModelSize;
                clip = 1u;
                frame = 0u;
                fraction = 0.0f;
            }

            const uint32_t resourceVa = rd32(rdram, source + kModelResource);
            if (resourceVa < 0x00100000u || resourceVa >= PS2_RAM_SIZE)
                return;

            const uint32_t dstModelVa = kCoopGuestMountsBase + static_cast<uint32_t>((seat - 1u) * sizeof(GuestPart));
            const uint32_t dstMatVa = dstModelVa + static_cast<uint32_t>(offsetof(GuestPart, matrix));
            std::memset(rdram + (dstModelVa & PS2_RAM_MASK), 0, kModelSize);
            std::memcpy(rdram + (dstModelVa & PS2_RAM_MASK), rdram + (source & PS2_RAM_MASK), modelSize);
            std::memcpy(rdram + (dstMatVa & PS2_RAM_MASK), remote.mount, sizeof(remote.mount));

            const uint16_t frames = clipFrames(rdram, resourceVa, clip);
            if (frames != 0u)
            {
                if (frame >= frames)
                {
                    frame = static_cast<uint16_t>(frames - 1u);
                    fraction = 0.0f;
                }
                wr16(rdram, dstModelVa + kModelClip, clip);
                wr16(rdram, dstModelVa + kModelFrame, frame);
                std::memcpy(rdram + ((dstModelVa + kModelFraction) & PS2_RAM_MASK), &fraction, sizeof(fraction));
                wr16(rdram, dstModelVa + kModelBlendFlags,
                     static_cast<uint16_t>(rd16(rdram, dstModelVa + kModelBlendFlags) & ~1u));
            }
            std::memset(rdram + ((dstModelVa + kModelOverrides) & PS2_RAM_MASK), 0, 8u);
            callGuest4Fn(rt, kVa_ANIM_Render, dstModelVa, dstMatVa, 0u, 0u);
        }

        uint32_t seatNoticeAccent(unsigned seat)
        {
            const unsigned colorId = pal_player_color(seat);
            const PalPlayerTint t = pal_player_tint(colorId == 1u ? PAL_CAT_COLORS : colorId, 0u);
            if (t.accent[0] + t.accent[1] + t.accent[2] <= 0.01f)
                return 0xFFDAB667u;
            const uint32_t r = static_cast<uint32_t>(std::clamp(static_cast<int>(t.accent[0] * 255.0f + 0.5f), 0, 255));
            const uint32_t g = static_cast<uint32_t>(std::clamp(static_cast<int>(t.accent[1] * 255.0f + 0.5f), 0, 255));
            const uint32_t b = static_cast<uint32_t>(std::clamp(static_cast<int>(t.accent[2] * 255.0f + 0.5f), 0, 255));
            return 0xFF000000u | (r << 16u) | (g << 8u) | b;
        }

        // Exact 1:1 port of poll_lobby_roster_notices (coop/pal-session.c:373-461)
        void pollLobbyRosterNotices(int activeRole)
        {
            static uint64_t s_trackedEpoch = 0u;
            static bool s_primed = false;
            static uint64_t s_nextPollMs = 0u;
            static uint64_t s_quietUntilMs = 0u;
            static uint64_t s_knownGen[PAL_PLAYER_SEATS + 1]{};
            static char s_knownName[PAL_PLAYER_SEATS + 1][32]{};
            static uint32_t s_knownAccent[PAL_PLAYER_SEATS + 1]{};
            static uint64_t s_pendingGen[PAL_PLAYER_SEATS + 1]{};
            static uint64_t s_pendingSince[PAL_PLAYER_SEATS + 1]{};

            if (!activeRole)
            {
                s_primed = false;
                std::memset(s_knownGen, 0, sizeof(s_knownGen));
                std::memset(s_pendingGen, 0, sizeof(s_pendingGen));
                return;
            }
            const uint64_t now = pal_monotonic_ms();
            if (now < s_nextPollMs)
                return;
            s_nextPollMs = now + 80u;

            const uint64_t epoch = pal_session_epoch();
            const unsigned local = pal_player_local_seat();
            if (!s_primed || epoch != s_trackedEpoch)
            {
                s_trackedEpoch = epoch;
                s_primed = true;
                s_quietUntilMs = now + (activeRole == 2 ? 1400u : 250u);
                std::memset(s_knownGen, 0, sizeof(s_knownGen));
                std::memset(s_pendingGen, 0, sizeof(s_pendingGen));
                for (unsigned s = 1u; s <= PAL_PLAYER_SEATS; ++s)
                {
                    if (s == local)
                        continue;
                    const uint64_t g = pal_seat_generation(s);
                    if (g != 0u)
                    {
                        s_knownGen[s] = g;
                        std::snprintf(s_knownName[s], sizeof(s_knownName[s]), "%s", pal_player_display_name(s));
                        s_knownAccent[s] = seatNoticeAccent(s);
                    }
                }
                return;
            }

            for (unsigned s = 1u; s <= PAL_PLAYER_SEATS; ++s)
            {
                if (s == local)
                    continue;
                const uint64_t gen = pal_seat_generation(s);
                if (gen != 0u && gen != s_knownGen[s])
                {
                    if (now < s_quietUntilMs)
                    {
                        s_knownGen[s] = gen;
                        std::snprintf(s_knownName[s], sizeof(s_knownName[s]), "%s", pal_player_display_name(s));
                        s_knownAccent[s] = seatNoticeAccent(s);
                        s_pendingGen[s] = 0u;
                        continue;
                    }
                    if (s_pendingGen[s] != gen)
                    {
                        s_pendingGen[s] = gen;
                        s_pendingSince[s] = now;
                    }
                    const char *name = pal_player_display_name(s);
                    char fallback[16];
                    std::snprintf(fallback, sizeof(fallback), "Player %u", s);
                    const bool named = name && name[0] && std::strcmp(name, fallback) != 0;
                    if (named || now - s_pendingSince[s] >= 280u)
                    {
                        s_knownGen[s] = gen;
                        std::snprintf(s_knownName[s], sizeof(s_knownName[s]), "%s", (name && name[0]) ? name : fallback);
                        s_knownAccent[s] = seatNoticeAccent(s);
                        s_pendingGen[s] = 0u;
                        if (s != 1u)
                        {
                            char msg[72];
                            std::snprintf(msg, sizeof(msg), "%s joined the lobby", s_knownName[s]);
                            pal_lobby_notice_push(msg, s_knownAccent[s], 4200u);
                        }
                    }
                }
                else if (gen == 0u && s_knownGen[s] != 0u)
                {
                    if (s != 1u && now >= s_quietUntilMs)
                    {
                        char msg[72];
                        std::snprintf(msg, sizeof(msg), "%s left the lobby",
                                      s_knownName[s][0] ? s_knownName[s] : "A player");
                        pal_lobby_notice_push(msg, s_knownAccent[s], 4200u);
                    }
                    s_knownGen[s] = 0u;
                    s_pendingGen[s] = 0u;
                    s_knownName[s][0] = '\0';
                }
                else if (gen != 0u && gen == s_knownGen[s])
                {
                    std::snprintf(s_knownName[s], sizeof(s_knownName[s]), "%s", pal_player_display_name(s));
                    s_knownAccent[s] = seatNoticeAccent(s);
                }
            }
        }

        void resetLocationSyncIfEpochChanged()
        {
            const uint32_t ep = pal_session_epoch();
            if (ep != g_locSessionEpoch)
            {
                g_locSessionEpoch = ep;
                g_publishedLevel = 0xFFFFFFFFu;
                g_publishedRoom = 0xFFFFFFFFu;
                g_hostLocSeq = 0u;
                g_guestAppliedSeq = 0u;
                g_hostLocationSeen = false;
                g_hostStartedInLevel = false;
                g_guestNextLocReadMs = 0u;
                g_guestNextStartReadMs = 0u;
                g_guestCampaignDeadlineMs = 0u;
                g_guestStartDeadlineMs = 0u;
                g_guestTitleRetryAtMs = 0u;
                g_guestAppliedLevel = 0u;
                g_guestAppliedRoom = 0u;
                g_startSeqSent = 0u;
                g_guestStartSeq = 0u;
                g_guestStartMode = 0u;
                g_guestFrontendEntering = false;
                g_peerWaitStartMs = 0u;
                g_reviveHintPending = false;
                stockSyncResetSession();
            }
        }

        // Xbox pal_latejoin_enter: from the title into the House or a level, from the House only into a level;
        // never during the attract demo, an exit or a load.
        bool guestLateJoinEnter(uint8_t *rdram, uint32_t visit, uint32_t level, uint32_t room)
        {
            const uint32_t current = rd32(rdram, kVa_MAIN_uCurLevel);
            if ((level != kHouseLevel && level < 3u) || level >= 47u ||
                (current != 0u && (current != kHouseLevel || level == kHouseLevel)) ||
                kVa_LEVELEXIT_uRequestedLevel == 0u || kVa_LEVELEXIT_eExitState == 0u ||
                rd32(rdram, kVa_LEVELEXIT_eExitState) != 0u ||
                (kVa_PADCAPTURE_uStatus != 0u &&
                 (rd32(rdram, kVa_PADCAPTURE_uStatus) == 3u || rd32(rdram, kVa_PADCAPTURE_uStatus) == 4u) /* title demo */))
                return false;
            const uint32_t enterRoom = level != kHouseLevel && room < 8u ? room : 0u;
            stockSyncSetVisit(visit, level, enterRoom);
            // Xbox pal_latejoin_enter: arm the room and apply it only after the catalog loads.
            stockSyncLateJoinDirectArm(level, enterRoom);
            wr32(rdram, kVa_LEVELEXIT_uRequestedLevel, level);
            wr32(rdram, kVa_LEVELEXIT_eExitState, 5u); // LOAD_REQUESTED_LEVEL = 5
            if (current == 0u && kVa_MENU_pActiveMenu != 0u)
                wr32(rdram, kVa_MENU_pActiveMenu, 0u);
            return true;
        }

        void syncSessionLocation(uint8_t *rdram)
        {
            if (!rdram || !pal_net_is_active())
                return;
            resetLocationSyncIfEpochChanged();
            const char *dir = std::getenv("CITH_SESSION_DIR");
            if (!dir || !dir[0])
                return;

            const int role = pal_net_role();
            const uint32_t curLvl = (kVa_MAIN_uCurLevel != 0u) ? rd32(rdram, kVa_MAIN_uCurLevel) : 0u;
            const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? rd32(rdram, kVa_LEVEL_nActiveSection) : 0u;
            const uint32_t exitState = (kVa_LEVELEXIT_eExitState != 0u) ? rd32(rdram, kVa_LEVELEXIT_eExitState) : 0u;

            if (role == 1)
            {
                // Host publishes current House/Level & section to <CITH_SESSION_DIR>/p1.location.
                // Stock commits a House door with exit state 3 (HOUSE_PORTAL_EXIT) and the level in
                // uRequestedLevel; like the Xbox host, publish the level right then so the guests load
                // alongside the host instead of after the host's load finished.
                constexpr uint32_t kHousePortalExit = 3u;
                uint32_t pubLvl = curLvl, pubRoom = curRoom;
                // Xbox publishes from the post-collision step only once the level is ready (no attract demo,
                // exit or reload), or at the House portal commit below.
                bool publishNow = (curLvl == kHouseLevel || (curLvl >= 3u && curLvl < 47u)) && exitState == 0u &&
                                  stockSyncLevelReady(rdram);
                if (!publishNow && curLvl == kHouseLevel && exitState == kHousePortalExit &&
                    kVa_LEVELEXIT_uRequestedLevel != 0u)
                {
                    const uint32_t requested = rd32(rdram, kVa_LEVELEXIT_uRequestedLevel);
                    if (requested >= 3u && requested < 47u)
                    {
                        pubLvl = requested;
                        pubRoom = 0u;
                        publishNow = true;
                    }
                }
                if (publishNow)
                {
                    if ((curLvl == kHouseLevel && kVa_HUB_State != 0u && rd32(rdram, kVa_HUB_State) >= 10u) ||
                        curLvl >= 3u)
                    {
                        char startPath[512];
                        std::snprintf(startPath, sizeof(startPath), "%s/xbox.start", dir);
                        pal_unlink_file(startPath);
                    }
                    const uint32_t curLvl = pubLvl, curRoom = pubRoom;
                    if (curLvl != g_publishedLevel || curRoom != g_publishedRoom)
                    {
                        cith::stockSyncPublishCampaignNow(rdram);
                        if (g_hostLocSeq == 0u ||
                            g_publishedLevel == 0xFFFFFFFFu ||
                            pal_team_level_scope(curLvl) != pal_team_level_scope(g_publishedLevel))
                        {
                            ++g_hostLocSeq;
                        }
                        char tmpPath[512], dstPath[512];
                        std::snprintf(tmpPath, sizeof(tmpPath), "%s/p1.location.tmp", dir);
                        std::snprintf(dstPath, sizeof(dstPath), "%s/p1.location", dir);
                        if (PalFile *f = pal_fopen(tmpPath, "wb"))
                        {
                            const bool ok = pal_fprintf(f, "CITHXLOC1 %u %u %u\n", g_hostLocSeq, curLvl, curRoom) > 0;
                            if (pal_fclose(f) == 0 && ok && pal_replace_file(tmpPath, dstPath))
                            {
                                g_publishedLevel = curLvl;
                                g_publishedRoom = curRoom;
                            }
                        }
                    }
                    if (exitState == 0u)
                        stockSyncSetVisit(g_hostLocSeq, curLvl, curRoom);
                }
                else if (curLvl == 0u)
                {
                    stockSyncSetVisit(0u, 0u, 0u);
                }
            }
            else if (role == 2)
            {
                stockSyncOnFrontendFrame(rdram);
                // Guest follows Host into House / Levels automatically (from Frontend OR across levels!)
                char peerPath[512], locPath[512];
                std::snprintf(peerPath, sizeof(peerPath), "%s/peer-connected", dir);
                std::snprintf(locPath, sizeof(locPath), "%s/p1.location", dir);
                if (!pal_file_exists(peerPath))
                {
                    g_peerWaitStartMs = 0u;
                    g_guestFrontendEntering = false;
                    g_guestStartDeadlineMs = 0u;
                    g_guestCampaignDeadlineMs = 0u;
                    if (curLvl == 0u)
                        stockSyncSetVisit(0u, 0u, 0u);
                    return;
                }
                const uint64_t nowMs = pal_monotonic_ms();
                if (curLvl != 0u)
                {
                    g_guestFrontendEntering = false;
                    if (g_guestStartMode == 1u &&
                        (curLvl >= 3u || (kVa_HUB_State != 0u && rd32(rdram, kVa_HUB_State) >= 10u)))
                        g_guestStartMode = 0u;
                }
                // Check xbox.start BEFORE opening p1.location: while the host plays the Frontend Cat
                // walk-in animation, xbox.start exists and p1.location has not been written yet.
                if (curLvl == 0u && g_guestFrontendEntering)
                    return;
                if (curLvl == 0u && exitState == 0u && nowMs >= g_guestNextStartReadMs)
                {
                    g_guestNextStartReadMs = nowMs + 50u;
                    char startPath[512];
                    std::snprintf(startPath, sizeof(startPath), "%s/xbox.start", dir);
                    if (PalFile *sf = pal_fopen(startPath, "r"))
                    {
                        char sbuf[32]{};
                        const bool sread = pal_fgets(sbuf, sizeof(sbuf), sf) != nullptr;
                        pal_fclose(sf);
                        unsigned sseq = 0u, smode = 0u;
                        if (sread && std::sscanf(sbuf, "CITHXSTART1 %u %u", &sseq, &smode) == 2 &&
                            sseq > g_guestStartSeq && (smode == 1u || smode == 2u))
                        {
                            if (smode == 2u && !stockSyncCampaignReady())
                            {
                                if (g_guestStartDeadlineMs == 0u)
                                    g_guestStartDeadlineMs = nowMs + 750u;
                                if (nowMs < g_guestStartDeadlineMs)
                                    return;
                            }
                            if (g_eeRuntime && g_eeCallGuest4 && kVa_FRONTEND_NewGameClick != 0u)
                            {
                                pal_online_guest_lobby_close();
                                g_guestStartSeq = sseq;
                                g_guestStartMode = smode;
                                g_guestFrontendEntering = true;
                                g_guestStartDeadlineMs = 0u;
                                g_eeCallGuest4(*g_eeRuntime, kVa_FRONTEND_NewGameClick, 0u, 0u, 0u, 0u);
                                return;
                            }
                        }
                    }
                }
                PalFile *f = pal_fopen(locPath, "r");
                if (!f)
                    return;
                char rec[64]{};
                const bool ok = pal_fgets(rec, sizeof(rec), f) != nullptr;
                pal_fclose(f);
                if (!ok)
                    return;
                unsigned seq = 0u, targetLvl = 0u, targetRoom = 0u;
                if (std::sscanf(rec, "CITHXLOC1 %u %u %u", &seq, &targetLvl, &targetRoom) != 3)
                    return;
                if (seq == 0u || (targetLvl != kHouseLevel && targetLvl < 3u) || targetLvl >= 47u || targetRoom >= 8u)
                    return;
                // Xbox location_visit/world_visit: the host's visit counts only where the host is (a room gateway
                // into a level's second archive is the same visit); an already-playable guest has entered it.
                if (curLvl != 0u && exitState == 0u)
                {
                    const bool here = pal_team_level_scope(curLvl) == pal_team_level_scope(targetLvl);
                    stockSyncSetVisit(here ? seq : 0u, curLvl, curRoom);
                    if (here && curLvl >= 3u && seq > g_guestAppliedSeq)
                        g_guestAppliedSeq = seq;
                }

                // Xbox pal_session_poll_attachment: follow only from the title or the House, once the level is
                // ready, at most every 50 ms; a level is left only through the finish ledger (pal-finish).
                if (curLvl != 0u && curLvl != kHouseLevel)
                    return;
                if (exitState != 0u || (curLvl != 0u && !stockSyncLevelReady(rdram)))
                    return;
                if (nowMs < g_guestNextLocReadMs)
                    return;
                g_guestNextLocReadMs = nowMs + 50u;
                if (curLvl == 0u && !stockSyncCampaignReady())
                {
                    // An older host can still be joined without the optional campaign record.
                    if (g_guestCampaignDeadlineMs == 0u)
                        g_guestCampaignDeadlineMs = nowMs + 750u;
                    if (nowMs < g_guestCampaignDeadlineMs)
                        return;
                }
                if (curLvl != 0u)
                    g_guestTitleRetryAtMs = 0u;
                const bool titleRetry = curLvl == 0u &&
                                        (seq != g_guestAppliedSeq || g_guestTitleRetryAtMs == 0u || nowMs >= g_guestTitleRetryAtMs);
                if ((seq > g_guestAppliedSeq || titleRetry) && targetLvl != curLvl && guestLateJoinEnter(rdram, seq, targetLvl, targetRoom))
                {
                    g_guestAppliedSeq = seq;
                    g_guestAppliedLevel = targetLvl;
                    g_guestAppliedRoom = targetRoom;
                    g_guestTitleRetryAtMs = curLvl == 0u ? nowMs + 750u : 0u;
                }
            }
        }

        bool checkHostDisconnect(uint8_t *rdram)
        {
            char reason[96]{};
            if (!pal_net_take_host_disconnect(reason, sizeof(reason)))
                return false;

            pal_lobby_notice_push(reason[0] ? reason : "Host closed connection", 0xFFE85C4Au, 7000u);
            g_coopEnteredGameplay = false;
            g_bodyDraws.visible = 0u;
            g_bodyDraws.hats = 0u;
            g_bodyDraws.traversalVisible = 0u;
            g_houseCompanionTags = 0u;
            g_houseHostTagVisible = false;

            if (rdram && kVa_MAIN_uCurLevel != 0u && kVa_LEVELEXIT_eExitState != 0u)
            {
                const uint32_t curLvl = rd32(rdram, kVa_MAIN_uCurLevel);
                if (curLvl >= 1u)
                {
                    if (kVa_LEVELEXIT_uRequestedLevel != 0u)
                        wr32(rdram, kVa_LEVELEXIT_uRequestedLevel, 0u);
                    wr32(rdram, kVa_LEVELEXIT_eExitState, 6u); // EXIT_TO_MENU = 6
                }
            }
            return true;
        }

        void rememberBodyDraw(unsigned seat, const float pos[3])
        {
            if (seat == 0u || seat > PAL_PLAYER_SEATS ||
                !std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]))
                return;
            std::memcpy(g_bodyDraws.position[seat], pos, 3u * sizeof(float));
            g_bodyDraws.visible |= (1u << seat);
        }

        unsigned resolveModelSeat(uint32_t modelVa, unsigned *outPart, bool *outIsStock)
        {
            if (outIsStock)
                *outIsStock = false;
            for (unsigned i = 0u; i < kPartCount; ++i)
            {
                if (modelVa != 0u && modelVa == stockModelVa(i))
                {
                    *outPart = i;
                    if (outIsStock)
                        *outIsStock = true;
                    return pal_player_local_seat();
                }
            }
            if (modelVa >= kCoopGuestPartsBase)
            {
                const uint32_t off = modelVa - kCoopGuestPartsBase;
                if (off < static_cast<size_t>(PAL_PLAYER_SEATS) * static_cast<size_t>(kPartCount) * sizeof(GuestPart) &&
                    (off % sizeof(GuestPart)) == 0u)
                {
                    const unsigned idx = off / sizeof(GuestPart);
                    *outPart = idx % kPartCount;
                    return (idx / kPartCount) + 1u;
                }
            }
            return 0u;
        }

        bool queuePeerPart(uint8_t *rdram, PS2Runtime &rt, CallGuest4Fn callGuest4Fn,
                           unsigned seat, unsigned partIdx, const PalPlayerPart &part)
        {
            if (!callGuest4Fn || seat == 0u || seat > PAL_PLAYER_SEATS || partIdx >= kPartCount)
                return false;
            if (!finiteMatrix(part.matrix))
                return false;

            const uint32_t srcModelVa = stockModelVa(partIdx);
            if (srcModelVa == 0u)
                return false;
            const uint32_t resourceVa = rd32(rdram, srcModelVa + kModelResource);
            if (resourceVa < 0x00100000u || resourceVa >= PS2_RAM_SIZE)
                return false;
            if (partIdx == kPartBody && !isCatBodyResource(resourceVa))
                return false;

            const uint32_t modelType = rd32(rdram, srcModelVa);
            uint16_t clip = part.clip;
            uint16_t frame = part.frame;
            float fraction = clampFraction(part.fraction);
            if (modelType != 2u)
            {
                uint16_t frames = clipFrames(rdram, resourceVa, clip);
                if (frames == 0u)
                {
                    clip = 0u;
                    frame = 0u;
                    fraction = 0.0f;
                    frames = clipFrames(rdram, resourceVa, 0u);
                }
                if (frames == 0u)
                    return false;
                if (frame >= frames)
                {
                    frame = static_cast<uint16_t>(frames - 1u);
                    fraction = 0.0f;
                }
            }

            const uint32_t dstModelVa = kCoopGuestPartsBase +
                                        static_cast<uint32_t>((seat - 1u) * kPartCount + partIdx) * sizeof(GuestPart);
            const uint32_t dstMatVa = dstModelVa + kModelSize;
            std::memcpy(rdram + (dstModelVa & PS2_RAM_MASK), rdram + (srcModelVa & PS2_RAM_MASK), kModelSize);
            std::memcpy(rdram + (dstMatVa & PS2_RAM_MASK), part.matrix, sizeof(part.matrix));
            if (modelType != 2u)
            {
                wr16(rdram, dstModelVa + kModelClip, clip);
                wr16(rdram, dstModelVa + kModelFrame, frame);
                std::memcpy(rdram + ((dstModelVa + kModelFraction) & PS2_RAM_MASK), &fraction, sizeof(fraction));
                wr16(rdram, dstModelVa + kModelBlendFlags, static_cast<uint16_t>(rd16(rdram, dstModelVa + kModelBlendFlags) & ~1u));
            }
            std::memset(rdram + ((dstModelVa + kModelOverrides) & PS2_RAM_MASK), 0, 8u);

            callGuest4Fn(rt, kVa_ANIM_Render, dstModelVa, dstMatVa, 0u, 0u);
            return true;
        }

        // Exact 1:1 port of draw_house_companions (coop/pal-player-stock.c:403-521)
        void drawHouseCompanions(uint8_t *rdram, PS2Runtime &rt, CallGuest4Fn callGuest4Fn)
        {
            g_houseCompanionTags = 0u;
            const char *dir = std::getenv("CITH_SESSION_DIR");
            if (!dir || !dir[0] || (g_houseCapture.visible & (1u << kPartBody)) == 0u)
                return;
            if (kVa_MAIN_uCurLevel == 0u || rd32(rdram, kVa_MAIN_uCurLevel) != kHouseLevel)
                return;
            if (kVa_LEVELEXIT_eExitState != 0u && rd32(rdram, kVa_LEVELEXIT_eExitState) != 0u)
                return;

            const unsigned local = pal_player_local_seat();
            if (local == 0u || local > PAL_PLAYER_SEATS)
                return;

            const uint64_t epoch = pal_session_epoch();
            if (g_houseSquad.epoch != epoch)
            {
                g_houseSquad.epoch = epoch;
                g_houseSquad.valid = 0u;
            }

            unsigned seats[PAL_PLAYER_SEATS]{};
            unsigned count = 0u;
            for (unsigned s = 2u; s <= PAL_PLAYER_SEATS; ++s)
            {
                if (s == local || pal_seat_generation(s) != 0u)
                    seats[count++] = s;
            }
            if (count == 0u)
            {
                g_houseSquad.valid = 0u;
                return;
            }

            // Camera-relative horizontal basis so companions fan out in a Fortnite-lobby V-formation behind lead Cat
            const float *lead = g_houseCapture.parts[kPartBody].matrix;
            float camPos[3]{0.0f, 0.0f, 0.0f};
            float camRightX = 0.0f, camRightZ = 0.0f;
            const uint32_t camWorldVa = (kVa_CAMERA_Camera != 0u)
                                            ? kVa_CAMERA_Camera
                                            : (kVa_CAMERA_WorldToCameraMatrix != 0u ? (kVa_CAMERA_WorldToCameraMatrix - 0x50u) : 0u);
            bool haveCamWorld = false;
            if (camWorldVa != 0u)
            {
                float c2w[16]{};
                std::memcpy(c2w, rdram + (camWorldVa & PS2_RAM_MASK), sizeof(c2w));
                if (finiteMatrix(c2w))
                {
                    camPos[0] = c2w[12];
                    camPos[1] = c2w[13];
                    camPos[2] = c2w[14];
                    camRightX = c2w[0];
                    camRightZ = c2w[2];
                    haveCamWorld = true;
                }
            }
            if (!haveCamWorld)
            {
                if (kVa_CAMERA_ActualCamPos != 0u)
                    std::memcpy(camPos, rdram + (kVa_CAMERA_ActualCamPos & PS2_RAM_MASK), sizeof(camPos));
                if (kVa_CAMERA_WorldToCameraMatrix != 0u)
                {
                    float w2c[16]{};
                    std::memcpy(w2c, rdram + (kVa_CAMERA_WorldToCameraMatrix & PS2_RAM_MASK), sizeof(w2c));
                    // Row 0 of WorldToCamera is camera Right in world space
                    camRightX = w2c[0];
                    camRightZ = w2c[8];
                }
            }

            float awayX = lead[12] - camPos[0];
            float awayZ = lead[14] - camPos[2];
            float awayLen = std::sqrt(awayX * awayX + awayZ * awayZ);
            if (awayLen > 1.0f && std::isfinite(awayLen))
            {
                awayX /= awayLen;
                awayZ /= awayLen;
            }
            else
            {
                awayX = -lead[8];
                awayZ = -lead[10];
                awayLen = std::sqrt(awayX * awayX + awayZ * awayZ);
                if (awayLen > 1e-4f && std::isfinite(awayLen))
                {
                    awayX /= awayLen;
                    awayZ /= awayLen;
                }
                else
                {
                    awayX = 0.0f;
                    awayZ = 1.0f;
                }
            }

            float rightLen = std::sqrt(camRightX * camRightX + camRightZ * camRightZ);
            float rightX = 0.0f, rightZ = 0.0f;
            if (rightLen > 1e-4f && std::isfinite(rightLen))
            {
                rightX = camRightX / rightLen;
                rightZ = camRightZ / rightLen;
            }
            else
            {
                rightX = -awayZ;
                rightZ = awayX;
            }

            static constexpr float kSlotOffsets[7][2] = {
                { -900.0f,  650.0f},
                {  900.0f,  650.0f},
                {-1700.0f, 1200.0f},
                { 1700.0f, 1200.0f},
                {    0.0f, 1350.0f},
                { -950.0f, 1850.0f},
                {  950.0f, 1850.0f},
            };

            unsigned stillValid = 0u;
            for (unsigned k = 0u; k < count && k < 7u; ++k)
            {
                const unsigned seat = seats[k];
                const float target[3] = {
                    lead[12] + rightX * kSlotOffsets[k][0] + awayX * kSlotOffsets[k][1],
                    lead[13],
                    lead[14] + rightZ * kSlotOffsets[k][0] + awayZ * kSlotOffsets[k][1],
                };
                float *pos = g_houseSquad.pos[seat];
                const bool had = (g_houseSquad.valid & (1u << seat)) != 0u;
                const float dx = target[0] - pos[0];
                const float dy = target[1] - pos[1];
                const float dz = target[2] - pos[2];
                const float dist2 = dx * dx + dy * dy + dz * dz;
                if (!had || !std::isfinite(dist2) || dist2 > 4500.0f * 4500.0f)
                {
                    std::memcpy(pos, target, sizeof(target));
                }
                else
                {
                    pos[0] += dx * 0.14f;
                    pos[1] += dy * 0.35f;
                    pos[2] += dz * 0.14f;
                }
                stillValid |= (1u << seat);

                PalPlayerPart bodyPart = g_houseCapture.parts[kPartBody];
                bodyPart.matrix[12] = pos[0];
                bodyPart.matrix[13] = pos[1];
                bodyPart.matrix[14] = pos[2];
                if (!queuePeerPart(rdram, rt, callGuest4Fn, seat, kPartBody, bodyPart))
                    continue;

                bool hasHat = false;
                for (unsigned p = kPartHat; p < kPartCount; ++p)
                {
                    if ((g_houseCapture.visible & (1u << p)) == 0u)
                        continue;
                    PalPlayerPart sub = g_houseCapture.parts[p];
                    pal_motion_rebase_rigid(sub.matrix, g_houseCapture.parts[p].matrix, lead, bodyPart.matrix);
                    if (queuePeerPart(rdram, rt, callGuest4Fn, seat, p, sub) && p == kPartHat)
                    {
                        std::memcpy(g_houseCompanionAnchors[seat], &sub.matrix[12], 3u * sizeof(float));
                        g_houseCompanionAnchors[seat][1] += 440.0f;
                        hasHat = true;
                    }
                }
                if (!hasHat)
                {
                    std::memcpy(g_houseCompanionAnchors[seat], pos, 3u * sizeof(float));
                    g_houseCompanionAnchors[seat][1] += 2450.0f;
                }
                g_houseCompanionTags |= (1u << seat);
            }
            g_houseSquad.valid = stillValid;
        }

        // Preview Cat pose helper (exact port of copy_pose & attach in coop/pal-profile-preview.c)
        bool copyPreviewPose(uint8_t *rdram, uint32_t dstModelVa, uint32_t srcModelVa, unsigned clip, double frames)
        {
            if (srcModelVa == 0u)
                return false;
            const uint32_t resourceVa = rd32(rdram, srcModelVa + kModelResource);
            if (resourceVa < 0x00100000u || resourceVa >= PS2_RAM_SIZE)
                return false;
            const uint32_t modelType = rd32(rdram, srcModelVa);
            std::memcpy(rdram + (dstModelVa & PS2_RAM_MASK), rdram + (srcModelVa & PS2_RAM_MASK), kModelSize);
            std::memset(rdram + ((dstModelVa + kModelOverrides) & PS2_RAM_MASK), 0, 8u);
            if (modelType == 2u)
                return true;

            if (rd32(rdram, resourceVa + kResourceMeshes) == 0u)
                return false;
            uint16_t count = clipFrames(rdram, resourceVa, static_cast<uint16_t>(clip));
            if (count == 0u)
            {
                clip = 0u;
                count = clipFrames(rdram, resourceVa, 0u);
            }
            if (count == 0u)
                return false;
            wr16(rdram, dstModelVa + kModelClip, static_cast<uint16_t>(clip));
            wr16(rdram, dstModelVa + kModelBlendFlags, static_cast<uint16_t>(rd16(rdram, dstModelVa + kModelBlendFlags) & ~1u));
            const double sample = (count > 1u) ? std::fmod(frames, static_cast<double>(count - 1u)) : 0.0;
            const uint16_t sampleFrame = static_cast<uint16_t>(sample);
            const float fraction = static_cast<float>(sample - static_cast<double>(sampleFrame));
            wr16(rdram, dstModelVa + kModelFrame, sampleFrame);
            std::memcpy(rdram + ((dstModelVa + kModelFraction) & PS2_RAM_MASK), &fraction, sizeof(fraction));
            return true;
        }

        bool attachPreviewSocket(uint8_t *rdram, PS2Runtime &rt, CallGuest4Fn callGuest4Fn,
                                 uint32_t childModelVa, uint32_t bodyModelVa, unsigned socketId)
        {
            if (kVa_ANIM_GetMarker == 0u)
                return false;
            std::memset(rdram + (kCoopScratchMatVa & PS2_RAM_MASK), 0, 64u);
            if (callGuest4Fn(rt, kVa_ANIM_GetMarker, bodyModelVa, socketId, kCoopScratchMatVa, 0u) == 0u)
                return false;
            float socketMat[16]{}, bodyMat[16]{}, childMat[16]{};
            std::memcpy(socketMat, rdram + (kCoopScratchMatVa & PS2_RAM_MASK), 64u);
            std::memcpy(bodyMat, rdram + ((bodyModelVa + kModelSize) & PS2_RAM_MASK), 64u);
            mulMat4ColMajor(childMat, bodyMat, socketMat);
            std::memcpy(rdram + ((childModelVa + kModelSize) & PS2_RAM_MASK), childMat, 64u);
            return true;
        }

        void drawPreviewPart(PS2Runtime &rt, CallGuest4Fn callGuest4Fn,
                             uint32_t modelVa, unsigned part, unsigned palette)
        {
            if (kVa_SPDMA_StartDMA != 0u)
                callGuest4Fn(rt, kVa_SPDMA_StartDMA, 0u, 0u, 0u, 0u);
            g_previewPart.modelVa = modelVa;
            g_previewPart.part = part;
            g_previewPart.palette = palette;
            callGuest4Fn(rt, kVa_ANIM_RenderListItem, modelVa, modelVa + kModelSize, 1u, 0u);
            if (kVa_SPDMA_StartDMA != 0u)
                callGuest4Fn(rt, kVa_SPDMA_StartDMA, 0u, 0u, 0u, 0u);
            g_previewPart.modelVa = 0u;
        }
    } // namespace

    void coopBindEeContext(uint8_t *rdram, PS2Runtime *runtime, CallGuest4Fn callGuest4Fn)
    {
        if (rdram)
            g_eeRdram = rdram;
        if (runtime)
            g_eeRuntime = runtime;
        if (callGuest4Fn)
            g_eeCallGuest4 = callGuest4Fn;
    }

    void coopSetHostReadyCallback(HostReadyCallback cb)
    {
        g_hostReadyCb = cb;
    }

    void coopInit()
    {
        if (g_coopInited)
            return;
        g_coopInited = true;
        stockSyncResetSession();
        (void)pal_net_lobby_ensure();
        // Prime pal_lobby configure() before any auto-host/auto-join sets CITH_SESSION_DIR!
        (void)pal_lobby_available();

        if (const char *autoName = std::getenv("CITH_COOP_AUTO_NAME"); autoName && autoName[0] != '\0')
        {
            char buf[64];
            const int n = std::snprintf(buf, sizeof(buf), "%s\n", autoName);
            if (n > 0)
                pal_store_put("mem://lobby/nickname", buf, static_cast<size_t>(n));
        }
        if (const char *autoCol = std::getenv("CITH_COOP_AUTO_COLOR"); autoCol && autoCol[0] != '\0')
        {
            char buf[16];
            const int n = std::snprintf(buf, sizeof(buf), "%s\n", autoCol);
            if (n > 0)
                pal_store_put("mem://lobby/profile-choice", buf, static_cast<size_t>(n));
        }

        if (const char *autoHost = std::getenv("CITH_COOP_AUTO_HOST"); autoHost && autoHost[0] == '1')
        {
            pal_lobby_action(PAL_LOBBY_HOST, 0u);
            pal_net_lobby_tick();
            (void)pal_lobby_poll_session();
        }
        else if (const char *autoJoin = std::getenv("CITH_COOP_AUTO_JOIN"); autoJoin && autoJoin[0] != '\0')
        {
            char buf[96];
            const int n = std::snprintf(buf, sizeof(buf), "%s\n", autoJoin);
            if (n > 0)
                pal_store_put("mem://lobby/join-address", buf, static_cast<size_t>(n));
            pal_lobby_action(PAL_LOBBY_DIRECT, 0u);
            pal_net_lobby_tick();
            (void)pal_lobby_poll_session();
        }
    }

    void coopShutdown()
    {
        if (!g_coopInited)
            return;
        pal_net_shutdown();
        g_coopInited = false;
    }

    bool coopIsSessionActive()
    {
        return g_coopInited && pal_net_is_active();
    }

    int coopRole()
    {
        return g_coopInited ? pal_net_role() : 0;
    }

    int coopLocalSeat()
    {
        return g_coopInited ? pal_net_seat() : 0;
    }

    void coopLeaveToMenu()
    {
        if (!g_coopInited)
            return;
        pal_lobby_on_frontend_menu();
        g_coopEnteredGameplay = false;
        g_guestFrontendEntering = false;
        g_guestStartMode = 0u;
        g_guestStartDeadlineMs = 0u;
        g_bodyDraws.visible = 0u;
        g_bodyDraws.hats = 0u;
        g_bodyDraws.traversalVisible = 0u;
        g_houseCompanionTags = 0u;
        g_houseHostTagVisible = false;
        g_peerWaitStartMs = 0u;
        g_reviveHintPending = false;
        stockSyncResetSession();
    }

    void coopPublishFrontendStart(uint32_t mode)
    {
        if (!g_coopInited || pal_net_role() != 1 || (mode != 1u && mode != 2u))
            return;
        const char *dir = std::getenv("CITH_SESSION_DIR");
        if (!dir || !dir[0])
            return;
        const uint32_t seq = ++g_startSeqSent;
        char tmpPath[512], dstPath[512];
        std::snprintf(tmpPath, sizeof(tmpPath), "%s/xbox.start.tmp", dir);
        std::snprintf(dstPath, sizeof(dstPath), "%s/xbox.start", dir);
        if (PalFile *f = pal_fopen(tmpPath, "wb"))
        {
            const bool ok = pal_fprintf(f, "CITHXSTART1 %u %u\n", seq, mode) > 0;
            if (pal_fclose(f) == 0 && ok)
                (void)pal_replace_file(tmpPath, dstPath);
        }
    }

    bool coopGuestFrontendEntering()
    {
        return g_guestFrontendEntering;
    }

    uint32_t coopGuestStartMode()
    {
        return g_guestStartMode;
    }

    int coopPollSessionAttachment(uint8_t *rdram, PS2Runtime *runtime)
    {
        if (!g_coopInited)
            coopInit();
        const uint32_t curLvl = (rdram && kVa_MAIN_uCurLevel != 0u) ? rd32(rdram, kVa_MAIN_uCurLevel) : 0u;
        if (curLvl == 0u && g_coopEnteredGameplay)
        {
            coopLeaveToMenu();
            return 0;
        }
        pal_net_lobby_tick();
        const int attachedRole = pal_lobby_poll_session();
        if (attachedRole == 1 && g_hostReadyCb && rdram && runtime)
        {
            g_hostReadyCb(rdram, runtime);
        }
        if (pal_net_is_active())
        {
            pollLobbyRosterNotices(pal_net_role());
            syncSessionLocation(rdram);
        }
        else
        {
            pollLobbyRosterNotices(0);
        }
        (void)checkHostDisconnect(rdram);
        return attachedRole;
    }

    void coopSetTextInputState(uint32_t menuKeys, bool ctrlDown, bool shiftDown, bool tabDown, const char *clipboard)
    {
        g_modalMenuKeys.store(menuKeys, std::memory_order_relaxed);
        g_modalCtrlDown.store(ctrlDown, std::memory_order_relaxed);
        g_modalShiftDown.store(shiftDown, std::memory_order_relaxed);
        g_modalTabDown.store(tabDown, std::memory_order_relaxed);
        if (clipboard)
        {
            std::lock_guard<std::mutex> lock(g_clipboardMutex);
            g_clipboardCache = clipboard;
        }
    }

    bool coopTakePendingClipboard(std::string &out)
    {
        std::lock_guard<std::mutex> lock(g_clipboardMutex);
        if (g_pendingSetClipboard.empty())
            return false;
        out = std::move(g_pendingSetClipboard);
        g_pendingSetClipboard.clear();
        return true;
    }

    bool coopDispatchTextEvent(uint32_t msg, uint32_t wp, uint32_t lp)
    {
        auto hook = g_win32TextHook.load(std::memory_order_acquire);
        if (!hook)
            return false;
        return hook(msg, wp, lp) != 0;
    }

    void coopOnFrontendFrame(uint8_t *rdram, PS2Runtime *runtime, CallGuest4Fn callGuest4Fn)
    {
        coopBindEeContext(rdram, runtime, callGuest4Fn);
        if (!g_coopInited)
            coopInit();

        // If we returned to Main Menu FROM gameplay, tear down the finished session cleanly
        if (g_coopEnteredGameplay)
        {
            g_coopEnteredGameplay = false;
            if (pal_net_is_active())
                coopLeaveToMenu();
        }
        (void)coopPollSessionAttachment(rdram, runtime);
    }

    void coopOnMainRender(uint8_t *rdram, PS2Runtime *runtime, CallGuest4Fn callGuest4Fn)
    {
        coopBindEeContext(rdram, runtime, callGuest4Fn);
        if (!g_coopInited)
            coopInit();

        (void)coopPollSessionAttachment(rdram, runtime);

        const uint32_t curLvl = (kVa_MAIN_uCurLevel != 0u) ? rd32(rdram, kVa_MAIN_uCurLevel) : 0u;
        const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? rd32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        if (curLvl >= 1u && pal_net_is_active())
        {
            g_coopEnteredGameplay = true;
            if (curLvl >= 3u)
                pal_player_ready(curLvl, curRoom);
        }
    }

    void coopOnAnimRender(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                          PS2Runtime::RecompiledFunction origAnimRender)
    {
        if (ctx->pc == kVa_ANIM_Render)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const uint32_t modelVa = getRegU32(ctx, 4);
            if (g_capturingLocalPlayer && pal_bonus_spectating())
            {
                for (unsigned p = 0u; p < kPartCount; ++p)
                {
                    if (modelVa != 0u && modelVa == stockModelVa(p))
                    {
                        // Hide eliminated local Cat locally and omit from network broadcast (Xbox parity).
                        ctx->r[2] = _mm_set_epi64x(0, 0);
                        ctx->pc = savedRa;
                        return;
                    }
                }
            }
            AnimRenderFrame fr{};
            fr.savedRa = savedRa;
            fr.capture = (g_capturingLocalPlayer || g_capturingHouseCat);
            if (fr.capture)
            {
                fr.modelVa = modelVa;
                fr.matrixVa = getRegU32(ctx, 5);
            }
            g_animRenderFrames.push_back(fr);
        }

        if (origAnimRender)
            origAnimRender(rdram, ctx, runtime);

        if (g_animRenderFrames.empty() || ctx->pc != g_animRenderFrames.back().savedRa)
            return;

        const AnimRenderFrame fr = g_animRenderFrames.back();
        g_animRenderFrames.pop_back();
        if (!fr.capture)
            return;

        const uint32_t modelVa = fr.modelVa;
        const uint32_t matrixVa = fr.matrixVa;

        for (unsigned p = 0u; p < kPartCount; ++p)
        {
            if (modelVa != stockModelVa(p))
                continue;
            if (matrixVa < 0x00100000u || matrixVa >= PS2_RAM_SIZE - 64u)
                break;

            PalPlayerPart sample{};
            std::memcpy(sample.matrix, rdram + (matrixVa & PS2_RAM_MASK), sizeof(sample.matrix));
            sample.clip = rd16(rdram, modelVa + kModelClip);
            sample.frame = rd16(rdram, modelVa + kModelFrame);
            std::memcpy(&sample.fraction, rdram + ((modelVa + kModelFraction) & PS2_RAM_MASK), sizeof(sample.fraction));
            sample.fraction = clampFraction(sample.fraction);
            if (!finiteMatrix(sample.matrix))
                break;

            if (g_capturingHouseCat)
            {
                g_houseCapture.parts[p] = sample;
                g_houseCapture.visible |= (1u << p);
                if (p == kPartHat || (p == kPartBody && !g_houseHostTagVisible))
                {
                    std::memcpy(g_houseHostTagAnchor, &sample.matrix[12], 3u * sizeof(float));
                    g_houseHostTagAnchor[1] += (p == kPartHat) ? 440.0f : 2450.0f;
                    g_houseHostTagVisible = true;
                }
            }
            else if (g_capturingLocalPlayer)
            {
                g_capturedLocal.parts[p] = sample;
                g_capturedLocal.visible |= (1u << p);
                if (p == kPartBody)
                {
                    rememberBodyDraw(pal_player_local_seat(), &sample.matrix[12]);
                }
                else if (p == kPartHat)
                {
                    const unsigned localSeat = pal_player_local_seat();
                    if (localSeat >= 1u && localSeat <= PAL_PLAYER_SEATS)
                    {
                        std::memcpy(g_bodyDraws.hat[localSeat], &sample.matrix[12], 3u * sizeof(float));
                        g_bodyDraws.hats |= (1u << localSeat);
                    }
                }
            }
            break;
        }
    }

    void coopOnPlayerRender(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                            PS2Runtime::RecompiledFunction origPlayerRender, CallGuest4Fn callGuest4Fn)
    {
        coopBindEeContext(rdram, runtime, callGuest4Fn);
        if (ctx->pc == kVa_PLAYER_Render)
        {
            const uint32_t curLvl = (kVa_MAIN_uCurLevel != 0u) ? rd32(rdram, kVa_MAIN_uCurLevel) : 0u;
            const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? rd32(rdram, kVa_LEVEL_nActiveSection) : 0u;
            const uint32_t exitState = (kVa_LEVELEXIT_eExitState != 0u) ? rd32(rdram, kVa_LEVELEXIT_eExitState) : 0u;
            const bool syncOn = pal_player_sync_enabled();

            PlayerRenderFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            fr.curLvl = curLvl;
            fr.curRoom = curRoom;

            if (curLvl == kHouseLevel)
            {
                fr.isHouse = true;
                fr.syncOn = syncOn;
                g_houseHostTagVisible = false;
                g_houseCompanionTags = 0u;
                g_houseCapture.visible = 0u;
                g_capturingHouseCat = syncOn;
                g_capturingLocalPlayer = false;
                if (syncOn && coopRole() == 2 && kVa_Player != 0u)
                {
                    float hostCat[16]{};
                    if (stockSyncGetHouseHostCat(hostCat))
                    {
                        std::memcpy(fr.savedPlayerMat, rdram + (kVa_Player & PS2_RAM_MASK), 64u);
                        fr.restorePlayerMat = true;
                        std::memcpy(rdram + (kVa_Player & PS2_RAM_MASK), hostCat, 64u);
                    }
                }
            }
            else
            {
                g_bodyDraws.visible = 0u;
                g_bodyDraws.hats = 0u;
                g_bodyDraws.traversalVisible = 0u;
                g_capturingHouseCat = false;

                if (!syncOn || curLvl < 3u || curLvl >= 47u || curRoom >= 8u || exitState != 0u)
                {
                    pal_avatar_fade_begin(0u, 0u, nullptr, nullptr, 0u);
                    if (syncOn)
                        pal_player_suspend();
                    g_capturingLocalPlayer = false;
                    fr.syncOn = false;
                }
                else
                {
                    fr.syncOn = true;
                    g_bodyDraws.level = curLvl;
                    g_bodyDraws.room = curRoom;
                    g_capturedLocal = PalPlayerPose{};
                    g_capturedLocal.level = curLvl;
                    g_capturedLocal.room = curRoom;
                    if (!g_spectatorCameraSaved)
                    {
                        const uint32_t camWorldVa = (kVa_CAMERA_Camera != 0u)
                                                        ? kVa_CAMERA_Camera
                                                        : (kVa_CAMERA_WorldToCameraMatrix != 0u ? (kVa_CAMERA_WorldToCameraMatrix - 0x50u) : 0u);
                        if (camWorldVa != 0u)
                        {
                            float camWorld[16]{};
                            std::memcpy(camWorld, rdram + (camWorldVa & PS2_RAM_MASK), sizeof(camWorld));
                            if (pal_camera_valid(camWorld))
                                std::memcpy(g_capturedLocal.camera, camWorld, sizeof(g_capturedLocal.camera));
                        }
                    }
                    g_capturingLocalPlayer = true;
                }
            }
            g_playerRenderFrames.push_back(fr);
        }

        if (origPlayerRender)
            origPlayerRender(rdram, ctx, runtime);

        if (g_playerRenderFrames.empty() || ctx->pc != g_playerRenderFrames.back().savedRa)
            return;

        const PlayerRenderFrame fr = g_playerRenderFrames.back();
        g_playerRenderFrames.pop_back();
        if (fr.restorePlayerMat && kVa_Player != 0u)
            std::memcpy(rdram + (kVa_Player & PS2_RAM_MASK), fr.savedPlayerMat, 64u);
        g_capturingHouseCat = false;
        g_capturingLocalPlayer = false;

        if (!fr.syncOn || !runtime || !callGuest4Fn)
            return;

        if (fr.isHouse)
        {
            drawHouseCompanions(rdram, *runtime, callGuest4Fn);
            return;
        }

        if ((g_capturedLocal.visible & (1u << kPartBody)) == 0u)
            g_capturedLocal.visible = 0u;
        else
        {
            if (!stockSyncDownedCatFloats(rdram))
                captureMount(rdram, g_capturedLocal);
            if (kVa_PLAYERBUBBLE_Bubble != 0u &&
                (rd32(rdram, kVa_PLAYERBUBBLE_Bubble + kPlayerBubbleFlagsOff) & 1u) != 0u)
            {
                std::memcpy(g_capturedLocal.traversal.center,
                            rdram + (kVa_PLAYERBUBBLE_Bubble & PS2_RAM_MASK),
                            sizeof(g_capturedLocal.traversal.center));
                std::memcpy(&g_capturedLocal.traversal.half_width,
                            rdram + ((kVa_PLAYERBUBBLE_Bubble + kPlayerBubbleWidthOff) & PS2_RAM_MASK),
                            sizeof(float));
                std::memcpy(&g_capturedLocal.traversal.half_height,
                            rdram + ((kVa_PLAYERBUBBLE_Bubble + kPlayerBubbleHeightOff) & PS2_RAM_MASK),
                            sizeof(float));
            }
        }

        float camView[16]{};
        if (kVa_CAMERA_WorldToCameraMatrix != 0u)
            std::memcpy(camView, rdram + (kVa_CAMERA_WorldToCameraMatrix & PS2_RAM_MASK), sizeof(camView));
        const unsigned localSeat = pal_player_local_seat();
        const float *localPos = (g_capturedLocal.visible && localSeat >= 1u && localSeat <= PAL_PLAYER_SEATS)
                                    ? g_bodyDraws.position[localSeat]
                                    : nullptr;
        pal_avatar_fade_begin(fr.curLvl, fr.curRoom, camView, localPos, pal_monotonic_ms());

        PalPlayerPose remotes[PAL_PLAYER_SEATS + 1]{};
        const unsigned visibleMask = pal_player_sync_all(&g_capturedLocal, remotes);
        for (unsigned seat = 1u; seat <= PAL_PLAYER_SEATS; ++seat)
        {
            if ((visibleMask & (1u << seat)) == 0u)
                continue;
            PalPlayerPose &rem = remotes[seat];
            uint32_t drawn = 0u;
            if ((rem.visible & (1u << kPartBody)) != 0u &&
                queuePeerPart(rdram, *runtime, callGuest4Fn, seat, kPartBody, rem.parts[kPartBody]))
            {
                drawn |= (1u << kPartBody);
                rememberBodyDraw(seat, &rem.parts[kPartBody].matrix[12]);
                pal_avatar_fade_peer(seat, g_bodyDraws.position[seat]);
                if (rem.traversal.half_width > 0.0f)
                {
                    g_bodyDraws.traversal[seat] = rem.traversal;
                    g_bodyDraws.traversalVisible |= (1u << seat);
                }
                for (unsigned p = kPartHat; p < kPartCount; ++p)
                {
                    if ((rem.visible & (1u << p)) != 0u &&
                        queuePeerPart(rdram, *runtime, callGuest4Fn, seat, p, rem.parts[p]))
                    {
                        drawn |= (1u << p);
                        if (p == kPartHat)
                        {
                            std::memcpy(g_bodyDraws.hat[seat], &rem.parts[p].matrix[12], 3u * sizeof(float));
                            g_bodyDraws.hats |= (1u << seat);
                        }
                    }
                }
                queuePeerMount(rdram, *runtime, callGuest4Fn, seat, rem);
            }
            if (drawn != 0u)
            {
                rem.visible = drawn;
                pal_player_trace_remote(seat, &rem);
            }
        }
    }

    void coopOnAnimRenderListItem(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                                  PS2Runtime::RecompiledFunction origAnimRenderListItem, CallGuest4Fn callGuest4Fn)
    {
        if (!runtime || !callGuest4Fn)
        {
            if (origAnimRenderListItem)
                origAnimRenderListItem(rdram, ctx, runtime);
            return;
        }

        if (ctx->pc == kVa_ANIM_RenderListItem)
        {
            AnimItemFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            fr.prevActive = g_activeCatDraw;

            const uint32_t modelVa = getRegU32(ctx, 4);
            const uint32_t matrixVa = getRegU32(ctx, 5);
            const uint32_t curLvl = (kVa_MAIN_uCurLevel != 0u) ? rd32(rdram, kVa_MAIN_uCurLevel) : 0u;

            unsigned part = 0u;
            unsigned palette = 0u;
            bool isStockModel = false;
            float vpHeight = 0.0f;
            const bool isPreview = pal_profile_preview_part(modelVa, &part, &palette, &vpHeight);
            const bool isGameplay = !isPreview && (curLvl >= 3u || curLvl == kHouseLevel) && pal_player_sync_enabled();
            const unsigned seat = isGameplay ? resolveModelSeat(modelVa, &part, &isStockModel) : 0u;
            const unsigned carrySeat = (seat == 0u && isGameplay) ? pal_bubble_stock_carrier_seat(modelVa) : 0u;

            if (seat != 0u && (part != kPartBody || isCatBodyResource(rd32(rdram, modelVa + kModelResource))))
            {
                palette = pal_player_color((curLvl == kHouseLevel && isStockModel) ? 1u : seat);
            }
            const float opacity = (isPreview || curLvl == kHouseLevel)
                                      ? 1.0f
                                      : (seat != 0u ? pal_avatar_opacity(seat)
                                                    : (carrySeat != 0u ? pal_avatar_carry_opacity(carrySeat) : 1.0f));
            const bool wantCoatOrFade = ((palette > 1u && palette <= PAL_CAT_COLORS) || opacity < 0.999f) &&
                                        matrixVa >= 0x00100000u && matrixVa < PS2_RAM_SIZE - 64u &&
                                        kVa_mMatrixWorldToScreen != 0u;
            fr.wantCoatOrFade = wantCoatOrFade;
            g_animItemFrames.push_back(fr);

            if (!wantCoatOrFade)
            {
                // Defensively flush/clear any leftover coat state so non-Cat draws never inherit it.
                if (g_activeCatDraw.active)
                {
                    if (kVa_SPDMA_StartDMA != 0u)
                        callGuest4Fn(*runtime, kVa_SPDMA_StartDMA, 0u, 0u, 0u, 0u);
                    cithGlGsSetCatMaterial(nullptr);
                    g_activeCatDraw = {};
                }
            }
            else
            {
                if (kVa_SPDMA_StartDMA != 0u)
                    callGuest4Fn(*runtime, kVa_SPDMA_StartDMA, 0u, 0u, 0u, 0u);

                float partMat[16]{}, worldToScreen[16]{}, partToScreen[16]{};
                std::memcpy(partMat, rdram + (matrixVa & PS2_RAM_MASK), 64u);
                std::memcpy(worldToScreen, rdram + (kVa_mMatrixWorldToScreen & PS2_RAM_MASK), 64u);
                mulMat4ColMajor(partToScreen, worldToScreen, partMat);

                CithPs2CatMaterial mat{};
                mat.opacity = opacity;
                if (palette > 1u && palette <= PAL_CAT_COLORS && invertMat4ColMajor(partToScreen, mat.invPartToScreen))
                {
                    mat.palette = palette;
                    mat.mask = pal_player_material_mask(palette, part, 0u);
                    mat.time = static_cast<float>(static_cast<double>(pal_monotonic_ns() % 3600000000000ull) * 1e-9);
                    mat.height = isPreview ? vpHeight : static_cast<float>(settings().activeRenderHeight());

                    float camPos[3]{0.0f, 0.0f, 1.0f};
                    if (!isPreview)
                    {
                        const uint32_t camWorldVa = (kVa_CAMERA_Camera != 0u)
                                                        ? kVa_CAMERA_Camera
                                                        : (kVa_CAMERA_WorldToCameraMatrix != 0u ? (kVa_CAMERA_WorldToCameraMatrix - 0x50u) : 0u);
                        bool haveCamWorld = false;
                        if (camWorldVa != 0u)
                        {
                            float c2w[16]{};
                            std::memcpy(c2w, rdram + (camWorldVa & PS2_RAM_MASK), sizeof(c2w));
                            if (finiteMatrix(c2w))
                            {
                                camPos[0] = c2w[12];
                                camPos[1] = c2w[13];
                                camPos[2] = c2w[14];
                                haveCamWorld = true;
                            }
                        }
                        if (!haveCamWorld && kVa_CAMERA_ActualCamPos != 0u)
                            std::memcpy(camPos, rdram + (kVa_CAMERA_ActualCamPos & PS2_RAM_MASK), sizeof(camPos));
                    }
                    const float ray[3] = {
                        isPreview ? 0.0f : (camPos[0] - partMat[12]),
                        isPreview ? 0.0f : (camPos[1] - partMat[13]),
                        isPreview ? 1.0f : (camPos[2] - partMat[14]),
                    };
                    for (unsigned i = 0u; i < 3u; ++i)
                        mat.eye[i] = partMat[4u * i + 0u] * ray[0] + partMat[4u * i + 1u] * ray[1] + partMat[4u * i + 2u] * ray[2];
                    mat.eye[3] = isPreview ? 0.0f : 1.0f;
                }

                g_activeCatDraw.active = (mat.palette != 0u);
                g_activeCatDraw.palette = mat.palette;
                g_activeCatDraw.part = part;
                g_activeCatDraw.nextSection = 0u;
                cithGlGsSetCatMaterial(&mat);
            }
        }

        if (origAnimRenderListItem)
            origAnimRenderListItem(rdram, ctx, runtime);

        if (!g_animItemFrames.empty() && ctx->pc == g_animItemFrames.back().savedRa)
        {
            const AnimItemFrame fr = g_animItemFrames.back();
            g_animItemFrames.pop_back();
            if (fr.wantCoatOrFade)
            {
                if (kVa_SPDMA_StartDMA != 0u)
                    callGuest4Fn(*runtime, kVa_SPDMA_StartDMA, 0u, 0u, 0u, 0u);
                cithGlGsSetCatMaterial(nullptr);
            }
            g_activeCatDraw = fr.prevActive;
        }
    }

    void coopOnVif1Mark(PS2Runtime & /*runtime*/, uint32_t tbp0)
    {
        if (!g_activeCatDraw.active)
            return;
        const unsigned sec = g_activeCatDraw.nextSection++;
        const uint32_t secMask = pal_player_material_mask(g_activeCatDraw.palette, g_activeCatDraw.part, sec);
        cithGlGsSetCatSectionMaskForTbp(tbp0, secMask);
    }

    void coopAfterSpritesRender(uint8_t *rdram, PS2Runtime *runtime, CallGuest4Fn callGuest4Fn)
    {
        coopBindEeContext(rdram, runtime, callGuest4Fn);
        if (!rdram || !runtime || !callGuest4Fn || !pal_player_sync_enabled())
            return;

        const uint32_t curLvl = (kVa_MAIN_uCurLevel != 0u) ? rd32(rdram, kVa_MAIN_uCurLevel) : 0u;
        const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? rd32(rdram, kVa_LEVEL_nActiveSection) : 0u;

        // Flush any queued stock particle/sprite DMA before emitting depth-buffered 3D nametags
        if (kVa_SPDMA_StartDMA != 0u)
            callGuest4Fn(*runtime, kVa_SPDMA_StartDMA, 0u, 0u, 0u, 0u);

        if (curLvl == kHouseLevel)
        {
            if (g_houseHostTagVisible)
            {
                g_houseHostTagVisible = false;
                pal_player_tag_draw_seat(1u, g_houseHostTagAnchor, true);
            }
            if (g_houseCompanionTags != 0u)
            {
                const unsigned tags = g_houseCompanionTags;
                g_houseCompanionTags = 0u;
                for (unsigned seat = 2u; seat <= PAL_PLAYER_SEATS; ++seat)
                {
                    if ((tags & (1u << seat)) != 0u)
                        pal_player_tag_draw_seat(seat, g_houseCompanionAnchors[seat], true);
                }
            }
        }
        else if (curLvl >= 3u && curLvl < 47u && curRoom < 8u)
        {
            g_reviveHintPending = false;
            // Xbox pal-team-shell.c __wrap_sub_00123890: nothing during the attract demo, an exit, a reload or
            // the stock death.
            if (!stockSyncTeamGameplay(rdram))
                return;
            pal_player_tags_draw(curLvl, curRoom);

            const uint64_t nowMs = pal_monotonic_ms();
            const float rescueSec = static_cast<float>((nowMs % 3600000ULL) * 0.001);
            const uint32_t tex = pal_sprite_texture(0u, 0u);

            PalTraversalShell trav[PAL_PLAYER_SEATS + 1]{};
            const unsigned flying = pal_player_stock_render_traversal(curLvl, curRoom, trav);
            if (flying != 0u)
            {
                PalSpriteQuad tQuads[PAL_PLAYER_SEATS]{};
                unsigned tCount = 0u;
                for (unsigned seat = 1u; seat <= PAL_PLAYER_SEATS; ++seat)
                {
                    if ((flying & (1u << seat)) == 0u)
                        continue;
                    float view[3]{};
                    if (!pal_sprite_project(trav[seat].center, view))
                        continue;
                    const uint32_t color = pal_avatar_fade_argb(0x50FFFFFFu, pal_avatar_opacity(seat));
                    PalSpriteQuad q = pal_sprite_billboard(view, trav[seat].half_width, color);
                    for (unsigned vi = 0u; vi < 4u; ++vi)
                        q.vertex[vi].y = view[1] + (vi < 2u ? trav[seat].half_height : -trav[seat].half_height);
                    tQuads[tCount++] = q;
                }
                if (tCount > 0u)
                {
                    uint32_t bubbleTex = cithGlGsGetBubbleTextureHandle();
                    if (bubbleTex == 0u && kVa_PLAYERWEAPON_pShotBubbleTexture != 0u &&
                        kVa_BLIT_UploadTextureSPDMA != 0u)
                    {
                        const uint32_t texPtr = rd32(rdram, kVa_PLAYERWEAPON_pShotBubbleTexture);
                        if (texPtr != 0u)
                        {
                            callGuest4Fn(*runtime, kVa_BLIT_UploadTextureSPDMA, texPtr, 0u, 0u, 0u);
                            if (kVa_SPDMA_StartDMA != 0u)
                                callGuest4Fn(*runtime, kVa_SPDMA_StartDMA, 0u, 0u, 0u, 0u);
                            bubbleTex = cithGlGsCaptureActiveTex0AsBubble();
                        }
                    }
                    if (bubbleTex != 0u)
                    {
                        cithGlGsSetSpriteShader(CithPs2SpriteShader::Stock, 0.0f);
                        pal_sprite_draw(bubbleTex, -20.0f, tQuads, tCount);
                    }
                }
            }

            float shellPos[PAL_TEAM_SEATS][3]{};
            const unsigned present = pal_team_shell_positions(curLvl, curRoom, shellPos);
            if (present != 0u)
            {
                struct RescueView
                {
                    float view[3];
                    unsigned seat;
                };
                RescueView shells[PAL_TEAM_SEATS]{};
                unsigned vis = 0u;
                unsigned localIdx = 0u;
                float dir[2]{0.0f, 0.0f};
                const unsigned localSeat = pal_team_local_seat();
                for (unsigned s = 0u; s < PAL_TEAM_SEATS; ++s)
                {
                    if ((present & (1u << s)) == 0u)
                        continue;
                    const unsigned seat = s + 1u;
                    pal_player_stock_render_seat_position(curLvl, curRoom, seat, shellPos[s]);
                    const float center[3]{shellPos[s][0], shellPos[s][1] + 1200.0f, shellPos[s][2]};
                    if (!pal_sprite_project(center, shells[vis].view))
                        continue;
                    shells[vis].seat = seat;
                    if (seat == localSeat)
                    {
                        localIdx = vis;
                        float target[3]{};
                        const unsigned rescSeat = pal_team_rescue_target(curLvl, curRoom, target);
                        if (rescSeat != 0u)
                        {
                            const int railDir = pal_team_stock_rail_direction(target);
                            if (railDir != 0)
                            {
                                dir[0] = static_cast<float>(railDir);
                            }
                            else
                            {
                                const float fromW[3]{shellPos[s][0], shellPos[s][1] + 450.0f, shellPos[s][2]};
                                float fromV[3]{};
                                if (pal_sprite_project(fromW, fromV) && std::fabs(fromV[2]) > 1.0f)
                                {
                                    pal_player_stock_render_seat_position(curLvl, curRoom, rescSeat, target);
                                    const float toW[3]{target[0], target[1] + 450.0f, target[2]};
                                    float toV[3]{0.0f, 0.0f, -1.0f};
                                    (void)pal_sprite_project(toW, toV);
                                    if (std::isfinite(toV[2]))
                                    {
                                        const float sc = std::max(0.0f, toV[2]) / fromV[2];
                                        const float dx = toV[0] - fromV[0] * sc;
                                        const float dy = toV[1] - fromV[1] * sc;
                                        const float len = std::hypotf(dx, dy);
                                        if (std::isfinite(len) && len >= 20.0f)
                                        {
                                            dir[0] = dx / len;
                                            dir[1] = dy / len;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    ++vis;
                }
                if (vis > 0u)
                {
                    const bool hasPtr = (dir[0] != 0.0f || dir[1] != 0.0f);
                    PalSpriteQuad rQuads[PAL_TEAM_SEATS + 2]{};
                    const bool rainbow = pal_gpu_rescue_begin(rescueSec);
                    const float radius = rainbow ? (1325.0f / 0.72f) : 1325.0f;
                    for (unsigned i = 0u; i < vis; ++i)
                    {
                        const unsigned seat = shells[i].seat;
                        uint32_t col = 0x68FFD2E7u;
                        if (rainbow)
                        {
                            const unsigned cid = pal_player_color(seat);
                            const PalPlayerTint tint = pal_player_tint(cid == 1u ? PAL_CAT_COLORS : cid, 0u);
                            const uint32_t rr = static_cast<uint32_t>(tint.accent[0] * 255.0f + 0.5f);
                            const uint32_t gg = static_cast<uint32_t>(tint.accent[1] * 255.0f + 0.5f);
                            const uint32_t bb = static_cast<uint32_t>(tint.accent[2] * 255.0f + 0.5f);
                            col = 0x68000000u | (rr << 16) | (gg << 8) | bb;
                        }
                        if (seat != localSeat)
                            col = pal_avatar_fade_argb(col, pal_avatar_opacity(seat));
                        rQuads[i] = pal_sprite_billboard(shells[i].view, radius, col);
                    }
                    if (hasPtr)
                    {
                        const float dx = dir[0], dy = dir[1];
                        const float *v = shells[localIdx].view;
                        const float x = v[0] + dx * 1950.0f, y = v[1] + dy * 1950.0f, z = v[2];
                        const float uv = 37.5f / 128.0f;
                        constexpr float tips[2] = {420.0f, 300.0f};
                        constexpr float backs[2] = {190.0f, 130.0f};
                        constexpr float widths[2] = {230.0f, 150.0f};
                        constexpr uint32_t pCols[2] = {0xFF271A22u, 0xFFF9E494u};
                        for (unsigned p = 0u; p < 2u; ++p)
                        {
                            const float bx = x - dx * backs[p], by = y - dy * backs[p];
                            const float px = -dy * widths[p], py = dx * widths[p];
                            rQuads[vis + p] = PalSpriteQuad{{
                                {x + dx * tips[p], y + dy * tips[p], z, pCols[p], uv, uv, {0u, 0u}},
                                {bx - px, by - py, z, pCols[p], uv, uv, {0u, 0u}},
                                {bx + px, by + py, z, pCols[p], uv, uv, {0u, 0u}},
                                {bx + px, by + py, z, pCols[p], uv, uv, {0u, 0u}},
                            }};
                        }
                    }
                    pal_sprite_draw(tex, -20.0f, rQuads, vis + (hasPtr ? 2u : 0u));
                    pal_gpu_rescue_end();

                    const unsigned revSeat = pal_team_revive_target(curLvl, curRoom);
                    for (unsigned i = 0u; revSeat != 0u && i < vis; ++i)
                    {
                        if (shells[i].seat == revSeat)
                        {
                            std::memcpy(g_reviveHintView, shells[i].view, sizeof(g_reviveHintView));
                            g_reviveHintPending = true;
                            break;
                        }
                    }
                }
            }

            // Xbox pal-spectator-hint.c: the hint is foreground UI, hidden by either pause.
            if (g_reviveHintPending && !pal_pause_menu_open() && !pal_host_pause_visible())
                pal_team_draw_revive_hint();
        }
    }

    // Exact 1:1 port of queue_lobby_notices (coop/pal-spectator-hint.c:143-205)
    void coopDrawLobbyNotices(uint8_t *rdram, QueueCaptionFn queueCaptionFn)
    {
        if (!rdram || !queueCaptionFn)
            return;

        std::array<LobbyNotice, kMaxNotices> active{};
        unsigned count = 0u;
        {
            std::lock_guard<std::mutex> lock(g_noticeMutex);
            if (g_noticeCount == 0u)
                return;
            const uint64_t now = pal_monotonic_ms();
            unsigned kept = 0u;
            for (unsigned i = 0u; i < g_noticeCount; ++i)
            {
                if (g_notices[i].expiresMs > now)
                {
                    if (kept != i)
                        g_notices[kept] = g_notices[i];
                    active[kept] = g_notices[kept];
                    ++kept;
                }
            }
            g_noticeCount = kept;
            count = kept;
        }
        if (count == 0u)
            return;

        PalMenuVertex verts[kMaxNotices * 18u]{};
        unsigned vcount = 0u;
        float xs[kMaxNotices]{}, ws[kMaxNotices]{}, scales[kMaxNotices]{};
        unsigned pxs[kMaxNotices]{};

        for (unsigned i = 0u; i < count; ++i)
        {
            float scale = 0.60f;
            const unsigned px = pal_menu_paint_width(active[i].text, 96u);
            pxs[i] = px;
            float textW = static_cast<float>(px) * scale;
            if (textW > 390.0f && px != 0u)
            {
                scale = 390.0f / static_cast<float>(px);
                textW = 390.0f;
            }
            float w = textW + 2.0f * kNoticePadX + 6.0f;
            if (w < 190.0f)
                w = 190.0f;
            const float x = 320.0f - w * 0.5f;
            const float y = static_cast<float>(kNoticeTopY + static_cast<int>(i) * kNoticeStep);
            xs[i] = x;
            ws[i] = w;
            scales[i] = scale;
            pal_menu_paint_rect(verts + vcount, x, y, w, static_cast<float>(kNoticeHeight), 0xFF8C8074u);
            vcount += 6u;
            pal_menu_paint_rect(verts + vcount, x + 1.0f, y + 1.0f, w - 2.0f, static_cast<float>(kNoticeHeight - 2), 0xFF1F1C23u);
            vcount += 6u;
            pal_menu_paint_rect(verts + vcount, x + 1.0f, y + 1.0f, 4.0f, static_cast<float>(kNoticeHeight - 2), active[i].accent);
            vcount += 6u;
        }

        const auto prevPlacement = cithGlGsGetTwoDPlacement();
        cithGlGsSetTwoDPlacement(CithPs2TwoDPlacement::Centre);
        pal_menu_paint_draw(verts, vcount);
        cithGlGsSetTwoDPlacement(prevPlacement);

        for (unsigned i = 0u; i < count; ++i)
        {
            const float y = static_cast<float>(kNoticeTopY + static_cast<int>(i) * kNoticeStep);
            const float scale = scales[i];
            const float textW = static_cast<float>(pxs[i]) * scale;
            const int16_t tx = static_cast<int16_t>(xs[i] + 4.0f + (ws[i] - 4.0f - textW) * 0.5f);
            const int16_t ty = static_cast<int16_t>(y + static_cast<float>(kNoticeHeight) * 0.5f - 6.0f - scale * 12.0f);
            queueCaptionFn(rdram, active[i].text, tx, ty, scale, 255u, 245u, 215u, 255u);
        }
    }

    bool coopReadHostLocation(unsigned &seq, unsigned &level, unsigned &room)
    {
        seq = level = room = 0u;
        const char *dir = std::getenv("CITH_SESSION_DIR");
        if (!dir || !dir[0])
            return false;
        char peerPath[512], locPath[512];
        std::snprintf(peerPath, sizeof(peerPath), "%s/peer-connected", dir);
        std::snprintf(locPath, sizeof(locPath), "%s/p1.location", dir);
        if (!pal_file_exists(peerPath))
            return false;
        PalFile *f = pal_fopen(locPath, "r");
        if (!f)
            return false;
        char rec[64]{};
        const bool ok = pal_fgets(rec, sizeof(rec), f) != nullptr;
        pal_fclose(f);
        unsigned s = 0u, l = 0u, r = 0u;
        if (!ok || std::sscanf(rec, "CITHXLOC1 %u %u %u", &s, &l, &r) != 3 || s == 0u ||
            (l != kHouseLevel && l < 3u) || l >= 47u || r >= 8u)
            return false;
        seq = s;
        level = l;
        room = r;
        if (!g_hostLocationSeen)
        {
            g_hostLocationSeen = true;
            g_hostStartedInLevel = (l != kHouseLevel);
        }
        return true;
    }

    bool coopHostStartedInLevel()
    {
        return g_hostStartedInLevel;
    }

    uint32_t coopGuestConsumedVisit()
    {
        return g_guestAppliedSeq;
    }

    void coopGuestConsumeVisit(uint32_t seq)
    {
        if (seq > g_guestAppliedSeq)
            g_guestAppliedSeq = seq;
    }

    uint32_t coopHostHouseVisit()
    {
        // Xbox `sent` while the published location is the House.
        return g_publishedLevel == kHouseLevel ? g_hostLocSeq : 0u;
    }

    bool coopHubIsGuestAtHostNode(uint8_t *rdram)
    {
        return stockSyncIsGuestAtHostNode(rdram);
    }

    static int spectatorMove(const uint8_t *rdram)
    {
        if (!rdram || kVa_PAD_Data == 0u)
            return 0;
        const uint32_t btn = rd32(rdram, kVa_PAD_Data + 0x90u);
        if ((btn & 0x8000u) != 0u)
            return -1;
        if ((btn & 0x2000u) != 0u)
            return 1;
        const uint8_t lx = rdram[(kVa_PAD_Data + 0x9Au) & PS2_RAM_MASK];
        if (lx < 64u)
            return -1;
        if (lx > 192u)
            return 1;
        return 0;
    }

    static unsigned nextSpectatorSeat(unsigned targets, unsigned seat, int direction)
    {
        if (targets == 0u)
            return 0u;
        if (direction == 0)
        {
            if (seat >= 1u && seat <= PAL_PLAYER_SEATS && (targets & (1u << (seat - 1u))) != 0u)
                return seat;
            direction = 1;
        }
        for (unsigned step = 0u; step < PAL_PLAYER_SEATS; ++step)
        {
            if (seat < 1u || seat > PAL_PLAYER_SEATS)
                seat = (direction < 0) ? PAL_PLAYER_SEATS : 1u;
            else if (direction > 0)
                seat = (seat % PAL_PLAYER_SEATS) + 1u;
            else
                seat = (seat == 1u) ? PAL_PLAYER_SEATS : (seat - 1u);
            if ((targets & (1u << (seat - 1u))) != 0u)
                return seat;
        }
        return 0u;
    }

    void coopBeginMainRenderCamera(uint8_t *rdram)
    {
        g_spectatorCameraSaved = false;
        if (!rdram || !pal_net_is_active())
        {
            g_spectatedSeat = 0u;
            g_spectatorTargets = 0u;
            g_spectatorDirection = 0;
            return;
        }

        const uint32_t level = (kVa_MAIN_uCurLevel != 0u) ? rd32(rdram, kVa_MAIN_uCurLevel) : 0u;
        const uint32_t room = (kVa_LEVEL_nActiveSection != 0u) ? rd32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        const unsigned survivors = pal_bonus_survivors();
        if (!pal_is_bonus_level(level) || !pal_bonus_spectating() || survivors == 0u)
        {
            g_spectatedSeat = 0u;
            g_spectatorTargets = 0u;
            g_spectatorDirection = 0;
            return;
        }

        const unsigned localSeat = pal_player_local_seat();
        unsigned visible = 0u;
        float positions[PAL_PLAYER_SEATS + 1][3]{};
        bool havePos[PAL_PLAYER_SEATS + 1]{};
        for (unsigned s = 1u; s <= PAL_PLAYER_SEATS; ++s)
        {
            if (s == localSeat || (survivors & (1u << (s - 1u))) == 0u)
                continue;
            if (pal_player_stock_render_seat_position(level, room, s, positions[s]))
            {
                havePos[s] = true;
                visible |= (1u << (s - 1u));
                continue;
            }
            float dummyCam[16]{};
            if (pal_player_remote_camera(s, dummyCam) && pal_camera_valid(dummyCam))
                visible |= (1u << (s - 1u));
        }

        const int move = spectatorMove(rdram);
        const int change = (move != 0 && move != g_spectatorDirection && !pal_pause_menu_open()) ? move : 0;
        g_spectatorDirection = move;
        if (visible == 0u)
        {
            g_spectatedSeat = 0u;
            g_spectatorTargets = 0u;
            return;
        }

        if (g_spectatedSeat == 0u || g_spectatedSeat > PAL_PLAYER_SEATS ||
            (visible & (1u << (g_spectatedSeat - 1u))) == 0u || change != 0)
        {
            g_spectatedSeat = nextSpectatorSeat(visible, g_spectatedSeat, change);
        }
        g_spectatorTargets = visible;
        if (g_spectatedSeat == 0u || g_spectatedSeat > PAL_PLAYER_SEATS)
            return;

        const uint32_t camWorldVa = (kVa_CAMERA_Camera != 0u)
                                        ? kVa_CAMERA_Camera
                                        : (kVa_CAMERA_WorldToCameraMatrix != 0u ? (kVa_CAMERA_WorldToCameraMatrix - 0x50u) : 0u);
        if (camWorldVa == 0u || kVa_CAMERA_WorldToCameraMatrix == 0u)
            return;

        std::memcpy(g_savedSpectatorWorld, rdram + (camWorldVa & PS2_RAM_MASK), sizeof(g_savedSpectatorWorld));
        std::memcpy(g_savedSpectatorView, rdram + (kVa_CAMERA_WorldToCameraMatrix & PS2_RAM_MASK), sizeof(g_savedSpectatorView));

        float peerWorld[16]{};
        if (pal_player_remote_camera(g_spectatedSeat, peerWorld) && pal_camera_valid(peerWorld))
        {
            float peerView[16]{};
            pal_camera_view(peerView, peerWorld);
            std::memcpy(rdram + (camWorldVa & PS2_RAM_MASK), peerWorld, sizeof(peerWorld));
            std::memcpy(rdram + (kVa_CAMERA_WorldToCameraMatrix & PS2_RAM_MASK), peerView, sizeof(peerView));
            g_spectatorCameraSaved = true;
            return;
        }

        if (!havePos[g_spectatedSeat])
            return;
        float catPos[3]{};
        bool haveCat = (localSeat >= 1u && localSeat <= PAL_PLAYER_SEATS) &&
                       pal_player_stock_render_seat_position(level, room, localSeat, catPos);
        if (!haveCat && kVa_Player != 0u)
        {
            float playerMat[16]{};
            std::memcpy(playerMat, rdram + (kVa_Player & PS2_RAM_MASK), sizeof(playerMat));
            if (finiteMatrix(playerMat))
            {
                catPos[0] = playerMat[12];
                catPos[1] = playerMat[13];
                catPos[2] = playerMat[14];
                haveCat = true;
            }
        }
        if (!haveCat)
            return;

        float world[16]{}, view[16]{};
        std::memcpy(world, g_savedSpectatorWorld, sizeof(world));
        std::memcpy(view, g_savedSpectatorView, sizeof(view));
        const float offset[3] = {
            positions[g_spectatedSeat][0] - catPos[0],
            positions[g_spectatedSeat][1] - catPos[1],
            positions[g_spectatedSeat][2] - catPos[2],
        };
        for (unsigned a = 0u; a < 3u; ++a)
            world[12u + a] += offset[a];
        for (unsigned c = 0u; c < 3u; ++c)
            view[12u + c] -= offset[0] * view[c] + offset[1] * view[4u + c] + offset[2] * view[8u + c];
        std::memcpy(rdram + (camWorldVa & PS2_RAM_MASK), world, sizeof(world));
        std::memcpy(rdram + (kVa_CAMERA_WorldToCameraMatrix & PS2_RAM_MASK), view, sizeof(view));
        g_spectatorCameraSaved = true;
    }

    bool coopSpectatorCameraActive()
    {
        return g_spectatorCameraSaved;
    }

    void coopEndMainRenderCamera(uint8_t *rdram)
    {
        if (!g_spectatorCameraSaved || !rdram)
            return;
        g_spectatorCameraSaved = false;
        const uint32_t camWorldVa = (kVa_CAMERA_Camera != 0u)
                                        ? kVa_CAMERA_Camera
                                        : (kVa_CAMERA_WorldToCameraMatrix != 0u ? (kVa_CAMERA_WorldToCameraMatrix - 0x50u) : 0u);
        if (camWorldVa != 0u)
            std::memcpy(rdram + (camWorldVa & PS2_RAM_MASK), g_savedSpectatorWorld, sizeof(g_savedSpectatorWorld));
        if (kVa_CAMERA_WorldToCameraMatrix != 0u)
            std::memcpy(rdram + (kVa_CAMERA_WorldToCameraMatrix & PS2_RAM_MASK), g_savedSpectatorView, sizeof(g_savedSpectatorView));
    }

    // Expose internal helpers to extern "C" bridges below
    namespace detail
    {
        uint8_t *eeRdram() { return g_eeRdram; }
        PS2Runtime *eeRuntime() { return g_eeRuntime; }
        CallGuest4Fn eeCallGuest4() { return g_eeCallGuest4; }

        void setWin32TextHook(int (*hook)(uint32_t, uint32_t, uint32_t))
        {
            g_win32TextHook.store(hook, std::memory_order_release);
        }
        uint32_t modalMenuKeys() { return g_modalMenuKeys.load(std::memory_order_relaxed); }
        int16_t queryVirtualKey(int vk)
        {
            if (vk == VK_CONTROL)
                return g_modalCtrlDown.load(std::memory_order_relaxed) ? static_cast<int16_t>(0x8000) : 0;
            if (vk == VK_SHIFT)
                return g_modalShiftDown.load(std::memory_order_relaxed) ? static_cast<int16_t>(0x8000) : 0;
            if (vk == VK_TAB)
                return g_modalTabDown.load(std::memory_order_relaxed) ? static_cast<int16_t>(0x8000) : 0;
            return 0;
        }
        bool copyClipboard(char *out, size_t cap)
        {
            if (!out || cap == 0u)
                return false;
            std::lock_guard<std::mutex> lock(g_clipboardMutex);
            if (g_clipboardCache.empty())
                return false;
            const size_t n = std::min(g_clipboardCache.size(), cap - 1u);
            std::memcpy(out, g_clipboardCache.data(), n);
            out[n] = '\0';
            return true;
        }
        bool setClipboard(const char *text)
        {
            if (!text)
                return false;
            std::lock_guard<std::mutex> lock(g_clipboardMutex);
            g_clipboardCache = text;
            g_pendingSetClipboard = text;
            return true;
        }

        void pushLobbyNotice(const char *message, uint32_t accentArgb, uint32_t durationMs)
        {
            if (!message || !message[0])
                return;
            std::lock_guard<std::mutex> lock(g_noticeMutex);
            const uint64_t now = pal_monotonic_ms();
            const uint64_t exp = now + (durationMs != 0u ? static_cast<uint64_t>(durationMs) : 4000u);
            for (unsigned i = 0u; i < g_noticeCount; ++i)
            {
                if (std::strcmp(g_notices[i].text, message) == 0)
                {
                    g_notices[i].accent = accentArgb != 0u ? accentArgb : 0xFFDAB667u;
                    g_notices[i].expiresMs = exp;
                    return;
                }
            }
            if (g_noticeCount >= kMaxNotices)
            {
                for (unsigned i = 1u; i < kMaxNotices; ++i)
                    g_notices[i - 1u] = g_notices[i];
                g_noticeCount = kMaxNotices - 1u;
            }
            std::snprintf(g_notices[g_noticeCount].text, sizeof(g_notices[g_noticeCount].text), "%s", message);
            g_notices[g_noticeCount].accent = accentArgb != 0u ? accentArgb : 0xFFDAB667u;
            g_notices[g_noticeCount].expiresMs = exp;
            ++g_noticeCount;
        }

        bool renderSeatPosition(uint32_t level, uint32_t room, unsigned seat, float out[3])
        {
            if (seat == 0u || seat > PAL_PLAYER_SEATS || g_bodyDraws.level != level || g_bodyDraws.room != room ||
                (g_bodyDraws.visible & (1u << seat)) == 0u)
                return false;
            std::memcpy(out, g_bodyDraws.position[seat], 3u * sizeof(float));
            return true;
        }

        bool renderSeatTagAnchor(uint32_t level, uint32_t room, unsigned seat, float out[3])
        {
            if (!renderSeatPosition(level, room, seat, out))
                return false;
            if ((g_bodyDraws.hats & (1u << seat)) != 0u)
            {
                std::memcpy(out, g_bodyDraws.hat[seat], 3u * sizeof(float));
                out[1] += 440.0f;
            }
            else
            {
                out[1] += 2450.0f;
            }
            return true;
        }

        unsigned renderTraversal(uint32_t level, uint32_t room, PalTraversalShell out[PAL_PLAYER_SEATS + 1])
        {
            if (g_bodyDraws.level != level || g_bodyDraws.room != room || g_bodyDraws.traversalVisible == 0u)
                return 0u;
            std::memcpy(out, g_bodyDraws.traversal, sizeof(g_bodyDraws.traversal));
            return g_bodyDraws.traversalVisible;
        }

        bool profilePreviewPart(uint32_t model, unsigned *part, unsigned *palette, float *viewportHeight)
        {
            if (model == 0u || model != g_previewPart.modelVa)
                return false;
            *part = g_previewPart.part;
            *palette = g_previewPart.palette;
            *viewportHeight = static_cast<float>(kPreviewHeightPx);
            return true;
        }

        bool profilePreviewDraw(float centerX, float bottomY, float height, unsigned palette)
        {
            uint8_t *rdram = g_eeRdram;
            PS2Runtime *rt = g_eeRuntime;
            CallGuest4Fn callGuest4Fn = g_eeCallGuest4;
            if (!rdram || !rt || !callGuest4Fn || !(height > 0.0f))
                return false;

            const uint32_t catBodyVa = stockModelVa(kPartBody);
            if (catBodyVa == 0u || !isCatBodyResource(rd32(rdram, catBodyVa + kModelResource)))
                return false;

            const double frames = (static_cast<double>(pal_monotonic_ns()) / 1000000000.0) *
                                  static_cast<double>(kWaveSamplesPerSecond);
            const uint32_t bodyVa = kCoopPreviewPartsBase;
            const uint32_t hatVa = bodyVa + sizeof(GuestPart);
            const uint32_t umbVa = hatVa + sizeof(GuestPart);

            if (!copyPreviewPose(rdram, bodyVa, catBodyVa, kWaveClip, frames))
                return false;

            const unsigned bodyClip = rd16(rdram, bodyVa + kModelClip);
            const uint32_t clipMapVa = (kVa_PLAYER_UmbrellaAIDstAnims != 0u) ? rd32(rdram, kVa_PLAYER_UmbrellaAIDstAnims) : 0u;
            const unsigned umbClip = (clipMapVa >= 0x00100000u && clipMapVa < PS2_RAM_SIZE)
                                         ? rd32(rdram, clipMapVa + 4u * bodyClip)
                                         : 0u;
            const bool hatReady = copyPreviewPose(rdram, hatVa, stockModelVa(kPartHat), 0u, 0.0);
            const bool umbReady = copyPreviewPose(rdram, umbVa, stockModelVa(kPartUmbrella), umbClip, frames);

            const float c = std::cos(0.42f);
            const float s = std::sin(0.42f);
            const float bodyTransform[16] = {
                c, 0.0f, -s, 0.0f,
                0.0f, 1.0f, 0.0f, 0.0f,
                s, 0.0f,  c, 0.0f,
                0.0f, 0.0f, 0.0f, 1.0f,
            };
            std::memcpy(rdram + ((bodyVa + kModelSize) & PS2_RAM_MASK), bodyTransform, sizeof(bodyTransform));

            // Fixed orthographic GS screen projection matching Xbox pal-profile-preview.c:151-154, shrunk toward the
            // preview area's top-left corner (GS 1728,1808) so the Cat covers Xbox's fixed 640x480 target pixels at any
            // internal resolution; previewEnd samples the same corner.
            const float k = cithGlGsPreviewScale();
            const float previewWorldToScreen[16] = {
                k * -320.0f / 1120.0f, 0.0f, 0.0f, 0.0f,
                0.0f, k * -240.0f / 1120.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 4194304.0f / 2200.0f, 0.0f,
                1728.0f + 320.0f * k, 1808.0f + 425.6f * k, 8388608.0f, 1.0f,
            };
            const float noClipMat[16] = {
                0.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 1.0f,
            };

            if (kVa_SPDMA_StartDMA != 0u)
                callGuest4Fn(*rt, kVa_SPDMA_StartDMA, 0u, 0u, 0u, 0u);

            float savedW2S[16]{}, savedW2IC[16]{}, savedW2C[16]{};
            std::memcpy(savedW2S, rdram + (kVa_mMatrixWorldToScreen & PS2_RAM_MASK), 64u);
            if (kVa_mMatrixWorldToInnerClip != 0u)
                std::memcpy(savedW2IC, rdram + (kVa_mMatrixWorldToInnerClip & PS2_RAM_MASK), 64u);
            if (kVa_mMatrixWorldToClip != 0u)
                std::memcpy(savedW2C, rdram + (kVa_mMatrixWorldToClip & PS2_RAM_MASK), 64u);

            std::memcpy(rdram + (kVa_mMatrixWorldToScreen & PS2_RAM_MASK), previewWorldToScreen, 64u);
            if (kVa_mMatrixWorldToInnerClip != 0u)
                std::memcpy(rdram + (kVa_mMatrixWorldToInnerClip & PS2_RAM_MASK), noClipMat, 64u);
            if (kVa_mMatrixWorldToClip != 0u)
                std::memcpy(rdram + (kVa_mMatrixWorldToClip & PS2_RAM_MASK), noClipMat, 64u);

            if (!cithGlGsPreviewBegin())
            {
                std::memcpy(rdram + (kVa_mMatrixWorldToScreen & PS2_RAM_MASK), savedW2S, 64u);
                if (kVa_mMatrixWorldToInnerClip != 0u)
                    std::memcpy(rdram + (kVa_mMatrixWorldToInnerClip & PS2_RAM_MASK), savedW2IC, 64u);
                if (kVa_mMatrixWorldToClip != 0u)
                    std::memcpy(rdram + (kVa_mMatrixWorldToClip & PS2_RAM_MASK), savedW2C, 64u);
                return false;
            }

            if (kVa_VU1OBJECT_UploadPrograms != 0u)
                callGuest4Fn(*rt, kVa_VU1OBJECT_UploadPrograms, 0u, 0u, 0u, 0u);

            drawPreviewPart(*rt, callGuest4Fn, bodyVa, kPartBody, palette);
            if (umbReady && attachPreviewSocket(rdram, *rt, callGuest4Fn, umbVa, bodyVa, 0u))
                drawPreviewPart(*rt, callGuest4Fn, umbVa, kPartUmbrella, palette);
            if (hatReady && attachPreviewSocket(rdram, *rt, callGuest4Fn, hatVa, bodyVa, 1u))
                drawPreviewPart(*rt, callGuest4Fn, hatVa, kPartHat, palette);

            std::memcpy(rdram + (kVa_mMatrixWorldToScreen & PS2_RAM_MASK), savedW2S, 64u);
            if (kVa_mMatrixWorldToInnerClip != 0u)
                std::memcpy(rdram + (kVa_mMatrixWorldToInnerClip & PS2_RAM_MASK), savedW2IC, 64u);
            if (kVa_mMatrixWorldToClip != 0u)
                std::memcpy(rdram + (kVa_mMatrixWorldToClip & PS2_RAM_MASK), savedW2C, 64u);

            return cithGlGsPreviewEnd(centerX, bottomY, height);
        }

        unsigned bonusSpectatorTarget(unsigned *targets)
        {
            if (targets)
                *targets = g_spectatorTargets;
            return g_spectatorTargets ? g_spectatedSeat : 0u;
        }
    } // namespace detail
} // namespace cith

// ---- extern "C" Bridges for Shared coop/*.c Modules ----
extern "C"
{
#ifndef _WIN32
    int16_t GetKeyState(int vk)
    {
        return cith::detail::queryVirtualKey(vk);
    }

    int16_t GetAsyncKeyState(int vk)
    {
        return cith::detail::queryVirtualKey(vk);
    }
#endif

    void recomp_set_win32_text_hook(int (*hook)(uint32_t msg, uint32_t wp, uint32_t lp))
    {
        cith::detail::setWin32TextHook(hook);
    }

    uint32_t recomp_bindings_menu_keys(void)
    {
        return cith::detail::modalMenuKeys();
    }

    bool cith_ps2_get_clipboard(char *out, size_t cap)
    {
        return cith::detail::copyClipboard(out, cap);
    }

    bool cith_ps2_set_clipboard(const char *text)
    {
        return cith::detail::setClipboard(text);
    }

    bool cith_ps2_world_text_font_ready(uint32_t *out_texture)
    {
        using namespace cith_ps2_addrs;
        const uint8_t *rdram = cith::detail::eeRdram();
        if (!rdram || kVa_FONT_FontStyle == 0u)
            return false;
        const uint32_t fontBase = kVa_FONT_FontStyle + 0x0A08u; // Font 1 (BMPFONT)
        uint32_t ready = 0u, texPtr = 0u;
        std::memcpy(&texPtr, rdram + ((fontBase + 0x0A00u) & PS2_RAM_MASK), 4);
        std::memcpy(&ready, rdram + ((fontBase + 0x0A04u) & PS2_RAM_MASK), 4);
        const uint32_t glHandle = cithGlGsGetFont1TextureHandle();
        if (ready == 0u || texPtr < 0x00100000u || texPtr >= PS2_RAM_SIZE || glHandle == 0u)
            return false;
        if (out_texture)
            *out_texture = glHandle;
        return true;
    }

    uint8_t cith_ps2_world_text_font_height(void)
    {
        using namespace cith_ps2_addrs;
        const uint8_t *rdram = cith::detail::eeRdram();
        if (!rdram || kVa_FONT_FontStyle == 0u)
            return 34u;
        const uint32_t fontBase = kVa_FONT_FontStyle + 0x0A08u;
        const uint8_t h = rdram[(fontBase + 9u) & PS2_RAM_MASK];
        return h != 0u ? h : 34u;
    }

    void cith_ps2_world_text_read_glyph(unsigned char ch, float out_uv[4],
                                        uint8_t *out_advance, uint8_t *out_height)
    {
        using namespace cith_ps2_addrs;
        out_uv[0] = out_uv[1] = out_uv[2] = out_uv[3] = 0.0f;
        if (out_advance) *out_advance = 0u;
        if (out_height) *out_height = 0u;

        const uint8_t *rdram = cith::detail::eeRdram();
        if (!rdram || kVa_FONT_FontStyle == 0u)
            return;
        const uint32_t fontBase = kVa_FONT_FontStyle + 0x0A08u;
        uint32_t texPtr = 0u;
        std::memcpy(&texPtr, rdram + ((fontBase + 0x0A00u) & PS2_RAM_MASK), 4);
        if (texPtr < 0x00100000u || texPtr >= PS2_RAM_SIZE)
            return;

        uint16_t log2W = 0u, log2H = 0u;
        std::memcpy(&log2W, rdram + ((texPtr + 0x0Cu) & PS2_RAM_MASK), 2);
        std::memcpy(&log2H, rdram + ((texPtr + 0x0Eu) & PS2_RAM_MASK), 2);
        const float invW = 1.0f / (16.0f * static_cast<float>(1u << (log2W & 15u)));
        const float invH = 1.0f / (16.0f * static_cast<float>(1u << (log2H & 15u)));

        const uint32_t gVa = fontBase + static_cast<uint32_t>(ch) * 10u;
        uint16_t u0 = 0u, v0 = 0u, u1 = 0u, v1 = 0u;
        std::memcpy(&u0, rdram + ((gVa + 0u) & PS2_RAM_MASK), 2);
        std::memcpy(&v0, rdram + ((gVa + 2u) & PS2_RAM_MASK), 2);
        std::memcpy(&u1, rdram + ((gVa + 4u) & PS2_RAM_MASK), 2);
        std::memcpy(&v1, rdram + ((gVa + 6u) & PS2_RAM_MASK), 2);
        out_uv[0] = static_cast<float>(u0) * invW;
        out_uv[1] = static_cast<float>(v0) * invH;
        out_uv[2] = static_cast<float>(u1) * invW;
        out_uv[3] = static_cast<float>(v1) * invH;
        if (out_advance)
            *out_advance = rdram[(gVa + 8u) & PS2_RAM_MASK];
        if (out_height)
            *out_height = rdram[(gVa + 9u) & PS2_RAM_MASK];
    }

    void cith_ps2_world_text_projection(float out_proj[16])
    {
        using namespace cith_ps2_addrs;
        std::memset(out_proj, 0, 16u * sizeof(float));
        const uint8_t *rdram = cith::detail::eeRdram();
        if (!rdram || kVa_mMatrixViewToInnerClip == 0u)
            return;
        std::memcpy(out_proj, rdram + (kVa_mMatrixViewToInnerClip & PS2_RAM_MASK), 16u * sizeof(float));
    }

    bool pal_sprite_project(const float world[3], float view[3])
    {
        using namespace cith_ps2_addrs;
        if (!world || !view || !std::isfinite(world[0]) || !std::isfinite(world[1]) || !std::isfinite(world[2]))
            return false;
        const uint8_t *rdram = cith::detail::eeRdram();
        if (!rdram || kVa_CAMERA_WorldToCameraMatrix == 0u || kVa_mMatrixViewToScreen == 0u)
            return false;

        float w2c[16]{}, v2s[16]{};
        std::memcpy(w2c, rdram + (kVa_CAMERA_WorldToCameraMatrix & PS2_RAM_MASK), sizeof(w2c));
        std::memcpy(v2s, rdram + (kVa_mMatrixViewToScreen & PS2_RAM_MASK), sizeof(v2s));

        const float vx = w2c[0] * world[0] + w2c[4] * world[1] + w2c[8]  * world[2] + w2c[12];
        const float vy = w2c[1] * world[0] + w2c[5] * world[1] + w2c[9]  * world[2] + w2c[13];
        const float vz = w2c[2] * world[0] + w2c[6] * world[1] + w2c[10] * world[2] + w2c[14];
        const float ySign = (v2s[5] > 0.0f) ? -1.0f : 1.0f;
        view[0] = vx;
        view[1] = vy * ySign;
        view[2] = vz;
        return std::isfinite(view[0]) && std::isfinite(view[1]) && std::isfinite(view[2]) && view[2] > 0.0f;
    }

    uint32_t pal_sprite_texture(uint32_t /*storage*/, uint32_t /*name*/)
    {
        return cithGlGsGetFont1TextureHandle();
    }

    PalSpriteQuad pal_sprite_billboard(const float view[3], float radius, uint32_t color)
    {
        const float x = view[0], y = view[1], z = view[2];
        PalSpriteQuad q{};
        q.vertex[0] = {x - radius, y + radius, z, color, 0.0f, 0.0f, {0u, 0u}};
        q.vertex[1] = {x + radius, y + radius, z, color, 1.0f, 0.0f, {0u, 0u}};
        q.vertex[2] = {x + radius, y - radius, z, color, 1.0f, 1.0f, {0u, 0u}};
        q.vertex[3] = {x - radius, y - radius, z, color, 0.0f, 1.0f, {0u, 0u}};
        return q;
    }

    bool pal_sprite_draw(uint32_t texture, float depth_bias, const PalSpriteQuad *quads, unsigned count)
    {
        using namespace cith_ps2_addrs;
        const uint32_t effectiveTex = (texture != 0u) ? texture : (g_rescueShaderActive ? 1u : 0u);
        if (effectiveTex == 0u || !quads || count == 0u)
            return false;
        const uint8_t *rdram = cith::detail::eeRdram();
        if (!rdram || kVa_mMatrixViewToScreen == 0u)
            return false;
        float v2s[16]{};
        std::memcpy(v2s, rdram + (kVa_mMatrixViewToScreen & PS2_RAM_MASK), sizeof(v2s));
        const float ps2Bias = (depth_bias < 0.0f)
                                  ? std::min(-depth_bias * 2.5e-5f, 0.01f)
                                  : -std::min(depth_bias * 2.5e-5f, 0.01f);
        return cithGlGsDrawSprites3D(effectiveTex, v2s, ps2Bias, quads, count, false);
    }

    bool pal_sprite_draw_text(uint32_t texture, const PalSpriteQuad *quads, unsigned count, bool overlay)
    {
        using namespace cith_ps2_addrs;
        if (texture == 0u || !quads || count == 0u)
            return false;
        const uint8_t *rdram = cith::detail::eeRdram();
        if (!rdram || kVa_mMatrixViewToScreen == 0u)
            return false;
        float v2s[16]{};
        std::memcpy(v2s, rdram + (kVa_mMatrixViewToScreen & PS2_RAM_MASK), sizeof(v2s));
        return cithGlGsDrawSprites3D(texture, v2s, 0.0f, quads, count, overlay);
    }

    void pal_gpu_material_set(unsigned /*palette*/, unsigned /*mask*/, const float /*eye*/[4], float /*viewport_height*/)
    {
        // Handled per-section via cithGlGsSetCatMaterial + cithGlGsSetCatSectionMaskForTbp
    }

    bool pal_gpu_avatar_fade_begin(float /*opacity*/) { return true; }
    void pal_gpu_avatar_fade_end(void) {}

    bool pal_gpu_rescue_begin(float seconds)
    {
        g_rescueShaderActive = true;
        cithGlGsSetSpriteShader(CithPs2SpriteShader::Rescue, seconds);
        return true;
    }

    void pal_gpu_rescue_end(void)
    {
        g_rescueShaderActive = false;
        cithGlGsSetSpriteShader(CithPs2SpriteShader::Stock, 0.0f);
    }

    void pal_team_draw_revive_hint(void)
    {
        if (!g_reviveHintPending)
            return;
        g_reviveHintPending = false;
        // Same key label the in-game prompts show for Triangle (shield) in the active layout:
        // D in Oldschool, E in Modern (shared/cith_guest_abi.h, Xbox reads its "y" binding).
        char text[48];
        if (cith::bridge().usesKeyboard.load(std::memory_order_relaxed))
            std::snprintf(text, sizeof(text), "Press %s to revive",
                          cith_keyboard_label_for_glyph(CITH_GLYPH_PS2_TRIANGLE, cith::settings().modernControls, false));
        else
            std::snprintf(text, sizeof(text), "Press Triangle to revive");
        PalWorldTextLine line{};
        line.text = text;
        line.y = -1580.0f;
        line.height = 180.0f;
        line.color = 0xFFF9F9F9u;
        line.outline = 0x7016161Au;
        line.badge_gradient = false;
        pal_world_text_draw(g_reviveHintView, &line, 1u, true);
    }

    bool pal_gpu_world_text_begin(void)
    {
        cithGlGsSetSpriteShader(CithPs2SpriteShader::WorldText, 0.0f);
        return true;
    }

    void pal_gpu_world_text_end(void)
    {
        cithGlGsSetSpriteShader(CithPs2SpriteShader::Stock, 0.0f);
    }

    unsigned pal_gpu_count_missing_shaders(void)
    {
        return 0u;
    }

    void pal_gpu_precompile_shaders(PalShaderPrecompileProgressFn /*cb*/, void * /*ctx*/, volatile int * /*cancel_flag*/)
    {
    }

    bool pal_player_stock_render_seat_position(uint32_t level, uint32_t room, unsigned seat, float out[3])
    {
        return cith::detail::renderSeatPosition(level, room, seat, out);
    }

    bool pal_player_stock_render_position(uint32_t level, uint32_t room, unsigned side, float out[3])
    {
        if (side > 1u)
            return false;
        return cith::detail::renderSeatPosition(level, room,
                                                side ? pal_player_legacy_peer_seat() : pal_player_local_seat(),
                                                out);
    }

    bool pal_player_stock_tag_anchor(uint32_t level, uint32_t room, unsigned seat, float out[3])
    {
        return cith::detail::renderSeatTagAnchor(level, room, seat, out);
    }

    unsigned pal_player_stock_render_traversal(uint32_t level, uint32_t room,
                                               PalTraversalShell out[PAL_PLAYER_SEATS + 1])
    {
        return cith::detail::renderTraversal(level, room, out);
    }

    bool pal_profile_preview_draw(float center_x, float bottom_y, float height, unsigned palette)
    {
        return cith::detail::profilePreviewDraw(center_x, bottom_y, height, palette);
    }

    bool pal_profile_preview_part(uint32_t model, unsigned *part, unsigned *palette, float *viewport_height)
    {
        return cith::detail::profilePreviewPart(model, part, palette, viewport_height);
    }

    void pal_profile_preview_release(void)
    {
    }

    void pal_lobby_notice_push(const char *message, uint32_t accent_argb, uint32_t duration_ms)
    {
        cith::detail::pushLobbyNotice(message, accent_argb, duration_ms);
    }

    unsigned pal_bonus_spectator_target(unsigned *targets)
    {
        return cith::detail::bonusSpectatorTarget(targets);
    }
} // extern "C"
