#include "cith_ps2_stock_sync.h"

#include "cith_ps2_addrs.h"
#include "cith_ps2_coop.h"
#include "cith_ps2_gl_gs.h"
#include "cith_settings.h"
#include "ps2_runtime.h"

#include <algorithm>
#include <vector>
#include <array>
#include <cmath>
#include <cstdarg>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <atomic>

extern "C"
{
#include "pal-avatar-fade.h"
#include "pal-bonus-chase.h"
#include "pal-bonus-session.h"
#include "pal-bonus-stock.h"
#include "pal-bonus-sync.h"
#include "pal-boss.h"
#include "pal-boss-supply.h"
#include "pal-box.h"
#include "pal-bubble-visual.h"
#include "pal-sprite.h"
#include "pal-campaign.h"
#include "pal-checkpoint.h"
#include "pal-env.h"
#include "pal-dialogue.h"
#include "pal-enemy-capture.h"
#include "pal-enemy-capture-stock.h"
#include "pal-enemy-lifecycle.h"
#include "pal-enemy-lifecycle-stock.h"
#include "pal-enemy-pose.h"
#include "pal-enemy-projectile.h"
#include "pal-enemy-stock.h"
#include "pal-enemy-trace.h"
#include "pal-finish.h"
#include "pal-goo.h"
#include "pal-goo-stock.h"
#include "pal-house-route.h"
#include "pal-key.h"
#include "pal-magic-stock.h"
#include "pal-magic-sync.h"
#include "pal-motion.h"
#include "pal-net.h"
#include "pal-object-qa.h"
#include "pal-pause.h"
#include "pal-platform.h"
#include "pal-player.h"
#include "pal-seat-inbox.h"
#include "pal-switch.h"
#include "pal-team.h"
}

namespace cith
{
    namespace
    {
        using namespace cith_ps2_addrs;

        constexpr uint32_t kHouseLevel = 1u;
        constexpr uint32_t kLevelCount = 47u;
        constexpr uint32_t kMaxRooms = 8u;
        constexpr uint32_t kPadCaptureTitleDemo = 3u; // PADCAPTURE_uStatus while the title demo plays
        constexpr uint32_t kPadCapturePlayback = 4u;
        inline bool isAttractDemoStatus(uint32_t st) { return st == kPadCaptureTitleDemo || st == kPadCapturePlayback; }
        constexpr uint32_t kMaxIdsPerRoom = 512u;
        constexpr uint32_t kEntityNextOff = 0xFCu;
        constexpr uint32_t kEntityTypeOff = 0x50u;
        constexpr uint32_t kEntitySubtypeOff = 0x52u;
        constexpr uint32_t kEntityIdOff = 0x54u;
        constexpr uint32_t kEntityFlagsOff = 0x5Cu;
        constexpr uint32_t kEntityModelOff = 0x100u;
        constexpr uint32_t kEntityFlags16Off = 0x56u;
        // CONTAINER_Update: kind 1 crate / 2 block, subtype 0 wood / 1 metal; 0x80000 retires without a drop,
        // 0x20002000 on wood is the hit that makes the update break it.
        constexpr uint16_t kBoxCrate = 1u, kBoxBlock = 2u, kBoxWood = 0u, kBoxMetal = 1u;
        constexpr uint32_t kBoxRetireWithoutDrop = 0x80000u;
        constexpr uint32_t kBoxStockBreakFlags = 0x20002000u;
        // SWITCH_* (same layout and subtypes as Xbox pal-switch.c).
        constexpr uint16_t kSwitchKind = 5u, kSwitchChildPlatform = 8u, kSwitchChildGoonamite = 16u;
        constexpr uint16_t kSwitchContact = 1u, kSwitchOneShotContact = 4u, kSwitchFirstShoot = 5u, kSwitchLastShoot = 7u;
        constexpr uint32_t kSwitchRetired = 0x80000u;
        constexpr uint32_t kSwitchChildrenOff = 0x1ACu, kSwitchChildCountOff = 0x1B0u, kSwitchCameraOff = 0x1B4u;
        constexpr uint32_t kSwitchElapsedOff = 0x1A4u;
        constexpr uint32_t kSwitchPathFlagsOff = 0x56u, kSwitchModeOff = 0x58u, kSwitchPlatformPathOff = 0x220u;
        constexpr uint16_t kSwitchHasPath = 0x100u;
        constexpr uint32_t kSwitchStarted = 2u;
        constexpr uint32_t kSwitchCapacity = kMaxRooms * kMaxIdsPerRoom;
        constexpr uint32_t kRoomCatalogStride = 0x40u, kRoomCatalogLimit = 16u;
        constexpr uint32_t kPcmHeaderOff = 0x4u, kPcmSpawnsOff = 0x10u, kPcmSpawnCountOff = 0x10u;
        constexpr uint32_t kPcmSpawnStride = 0x14u, kPcmSpawnIdOff = 0xFu;
        constexpr uint8_t kRoomEntryMarker = 0u;
        struct SwitchPlacement
        {
            uint32_t actor = 0u, children = 0u, count = 0u;
            bool applied = false, goonamite = false, spline = false;
        };
        constexpr unsigned kSpikshotModel = 14u;
        constexpr uint32_t kActorMovementOff = 0x1D4u;    // Xbox ACTOR_MOVEMENT
        constexpr uint32_t kBubbleModelCenterOff = 0x220u; // Xbox BUBBLE_MODEL_CENTER (0x1F0 + 0x30)
        constexpr unsigned kEnemyCapturedPhase = 1u;
        // THING_Create / THING_Hit: kind 10 subtype 18/19; held keys are kind 10 subtype 26..29 children.
        constexpr uint32_t kThingMoverOff = 0x1D4u;
        constexpr uint32_t kThingPhaseOff = 0x1DCu;
        constexpr uint32_t kThingChildOff = 0x258u;
        constexpr uint16_t kThingDisabled = 5u;
        inline uint16_t entityRoomFromId(uint16_t id) { return static_cast<uint16_t>(id & 15u); }
        constexpr uint32_t kModelSize = 0xA0u;
        constexpr uint32_t kModelResourceOff = 0x04u;
        constexpr uint32_t kModelClipOff = 0x08u;
        constexpr uint32_t kModelBlendFlagsOff = 0x10u;
        constexpr uint32_t kModelOverridesOff = 0x48u;
        constexpr uint32_t kModelTimeOff = 0x50u;
        constexpr uint32_t kModelFracOff = 0x54u;
        constexpr uint32_t kModelFrameOff = 0x5Cu;
        constexpr uint32_t kModelRadiusOff = 0x80u;
        constexpr uint32_t kModelScalePtrOff = 0x90u;
        constexpr uint32_t kResourceClipsOff = 0x0Cu;
        constexpr uint32_t kResourceClipCountOff = 0x10u;
        constexpr uint32_t kClipFrameCountOff = 0x24u;

        // savegamedata layout verified from PS2 SAVEGAME_* functions (0x00822270)
        constexpr uint32_t kSaveMaxHealthOff = 0x0Bu;
        constexpr uint32_t kSaveRestartPointOff = 0xB4u;
        constexpr uint32_t kRestartActorPointOff = 0x1B0u;  // checkpoint pickup: its PLAYERPATH start point
        constexpr uint32_t kStartPointCamSwitchOff = 0x0Eu; // PLAYERPATH start point: CAMERA_CurrentCamSwitch
        constexpr uint32_t kStartPointPathTagOff = 0x10u;   // PLAYERPATH start point: LEVEL_SetPathTag value
        constexpr uint32_t kSaveStoryOff = 0xBCu;
        constexpr uint32_t kSaveReturnOff = 0xC0u;
        constexpr uint32_t kSaveLevelRecBaseOff = 0xC4u;
        constexpr uint32_t kSaveLevelRecStride = 16u;
        constexpr uint32_t kSaveMagicOff = 0x00u;
        constexpr uint32_t kSaveClapperOff = 0x04u;
        constexpr uint32_t kSaveGemOff = 0x08u;
        constexpr uint32_t kSaveKeysHeldOff = 0x0Cu;
        constexpr uint32_t kSaveKeysDoorOff = 0x0Eu;
        constexpr uint32_t kSaveFinishedLevelOff = 0x3B6u;
        constexpr uint32_t kSaveBitmapBaseOff = 0x3B8u;
        constexpr uint32_t kSaveBitmapLevelStride = 0x400u;

        // Player struct layout verified from PS2 PLAYER_* functions (0x00821F10)
        constexpr uint32_t kPlayerPosOff = 0x30u;
        constexpr uint32_t kPlayerLivesOff = 0x31Cu;
        constexpr uint32_t kPlayerTargetLivesOff = 0x31Du;
        constexpr uint32_t kPlayerHealthOff = 0x31Eu;
        constexpr uint32_t kPlayerTargetHealthOff = 0x31Fu;
        constexpr uint32_t kPlayerMaxHealthOff = 0x320u;
        constexpr uint32_t kPlayerDamagePhaseOff = 0x328u;
        constexpr uint32_t kPlayerDamageTimerOff = 0x324u;
        // PLAYER_HurtPlayer_NO_INVULNERABLE arms the hit blink with phase 1 and this timer.
        constexpr float kPlayerHitTimerStock = 4.0f;
        constexpr uint32_t kPlayerMoveFlagsOff = 0x56u;
        constexpr uint32_t kPlayerAnimOff = 0x100u;

        // Enemy, Container, Goo, Capture Bubble pools
        constexpr uint32_t kEnemyPhaseOff = 0x1DCu;
        constexpr uint32_t kEnemyRespawnTimerOff = 0x1F0u;
        constexpr uint32_t kEnemyPlacementOff = 0x200u;
        constexpr uint32_t kEnemyKindCombat = 10u;
        constexpr uint32_t kContainerChildOff = 0x420u;

        constexpr uint32_t kCaptureBubbleCount = PAL_BUBBLE_EMPTY_SLOTS;
        constexpr uint32_t kCaptureBubbleStride = 0x220u;
        constexpr uint32_t kFiredBubbleCount = 6u;
        constexpr uint32_t kFiredBubbleStride = 0x270u;
        constexpr uint32_t kFiredProxyOff = 0x1D4u;
        constexpr uint32_t kFiredProxyFlagsOff = 0x56u;
        constexpr uint32_t kBubblePosOff = 0x30u;
        constexpr uint32_t kBubbleSizeOff = 0x1D0u;

        constexpr uint32_t kFloatPoolCount = 12u;
        constexpr uint32_t kFloatPoolStride = 0x230u;
        constexpr uint32_t kFloatTimeOff = 0x1D4u;
        constexpr uint32_t kFloatOriginalOff = 0x1ECu;
        constexpr uint32_t kCarryTimeOff = 0x1D4u;
        constexpr uint32_t kCarryOriginalOff = 0x1ECu;

        // Unused EE scratch gap above coop models/matrices (0x01EA0000..0x01EA68FF used).
        constexpr uint32_t kCoopCarryPartsBase = 0x01EA7000u;   // 8 x 0x100 (0x01EA7000..0x01EA77FF)
        constexpr uint32_t kCoopBubbleScratchVa = 0x01EA8000u;  // 0x220 bytes for TriggerPickup $a2
        constexpr uint32_t kCoopBubbleCenterVa = 0x01EA8280u;   // 16 bytes for RenderPlasmaBubble $a0
        constexpr uint32_t kCoopDialogueTextVa = 0x01EA8300u;   // up to 0x240 bytes fallback text
        constexpr uint32_t kCoopDialogueScratchVa = 0x01EA8580u;// 4 x u32 scratch (w, h, ptr, len)
        constexpr uint32_t kCoopProjVectorsVa = 0x01EA8600u;    // 64 bytes (4 x vec4) for projectile replay
        constexpr uint32_t kCoopPathEmptyEventsVa = 0x01EA8680u;// 2 bytes (0xFFFF sentinel) for PATH_SetTargetPoint

        // PS2 GAMESTATE FSM indices (GAMESTATE_Build_0x105108)
        constexpr uint32_t kFsmGameplay = 1u;
        constexpr uint32_t kFsmPause = 2u;
        constexpr uint32_t kFsmCutscene = 3u;
        constexpr uint32_t kFsmRetryBonus = 10u;
        constexpr uint32_t kFsmComms = 6u;

        // PS2 SCRIPTS_ScriptSlots / AnimScripts layout (SCRIPTS_GetFreeScriptSlot / SCRIPTS_Update)
        constexpr uint32_t kScriptSlotCount = 10u;
        constexpr uint32_t kScriptSlotStride = 0xC0u;
        constexpr uint32_t kScriptSlotIndexOff = 0x38u;
        constexpr uint32_t kScriptSlotRunningOff = 0x3Cu;
        constexpr uint32_t kScriptSlotBeginCbOff = 0x40u;
        constexpr uint32_t kScriptSlotEndCbOff = 0x44u;
        constexpr uint32_t kScriptSlotActiveOff = 0xB8u;
        constexpr uint32_t kAnimScriptStride = 0x28u;
        constexpr uint32_t kAnimScriptElapsedOff = 0x18u;

        constexpr uint32_t kGooInteractiveKind = 11u;
        constexpr uint32_t kGooMachineSubtype = 31u;
        constexpr uint32_t kGooMachineStateOff = 0x1E8u;
        constexpr uint32_t kGooStateOutputOff = 0x108u;
        constexpr uint32_t kGooStateOutputSpeedOff = 0x100u;
        constexpr uint32_t kGooStateInputOff = 0x11Cu;
        constexpr uint32_t kGooStateTimerOff = 0x120u;

        constexpr uint32_t kLooseGooKind = 14u;
        constexpr uint32_t kLooseGooTimeOff = 0x1A0u;
        constexpr uint32_t kLooseGooSoundOff = 0xF0u;

        // HUB overlay (HUB_Nodes stride = 0x20, confirmed in HUB_InitIntroData)
        constexpr uint32_t kHubNodeStride = 0x20u;
        constexpr uint32_t kHubNodeMax = PAL_HOUSE_NODE_COUNT;
        constexpr uint32_t kHubWaitingState = 10u;
        constexpr uint32_t kHubWalkingState = 11u;  // Xbox HOUSE_WALKING
        constexpr uint32_t kHubConfirmState = 12u;  // Xbox HOUSE_CONFIRM (HUB_HandleRequestEnter)
        constexpr uint32_t kHubEnteringState = 14u; // Xbox HOUSE_ENTERING (HUB_StartEnterPortal)
        constexpr uint32_t kPortalFlagsOff = 0x18u, kPortalLockFlags = 7u; // HUB_NodeAssociations row

        // Wire structs matching PAL_VERSION = 11 (coop/session_wire.py)
#pragma pack(push, 1)
        struct HubPoseWire
        {
            char magic[4];
            uint32_t visible;
            uint32_t portal_visit;
            uint32_t follow_node;
            float cat[16];
            float view[16];
            float world[16];
        };
#pragma pack(pop)

        static_assert(sizeof(HubPoseWire) == 208, "HUBX wire size");

        struct LivePickupEntry
        {
            uint32_t actor = 0u;
            PalMagicKey key{};
            bool boxChild = false;
        };

        struct EnemyLifecycleEntry
        {
            uint32_t placement = 0u;
            uint32_t generation = 0u;
            uint32_t retiredActor = 0u;
            uint16_t level = 0u;
            uint16_t model = 0u;
            bool retired = false;
        };

        struct BonusCatHold
        {
            uint32_t level = 0u;
            uint32_t room = 0u;
            float cat[16]{};
            float prev[4]{};
        };

        struct BonusGroupState
        {
            unsigned level = 0u;
            unsigned parent = 0u;
            unsigned room = 0u;
            unsigned marker = 0u;
            bool host = false;
            bool retryArmed = false;
            bool leaveRequested = false;
            bool closingPause = false;
        };

        // Shared runtime references & sync state
        uint8_t *g_rdram = nullptr;
        PS2Runtime *g_runtime = nullptr;
        StockCallGuest4Fn g_callGuest4 = nullptr;
        StockCallGuest7Fn g_callGuest7 = nullptr;
        StockCallGuestFloat1Fn g_callGuestFloat1 = nullptr;
        StockCallGuestArgsFloatRetFn g_callGuestArgsFloatRet = nullptr;
        StockCallBossPhaseOrigFn g_callBossPhaseOrig = nullptr;
        StockSwapListsOrigFn g_callSwapListsOrig = nullptr;

        uint32_t g_visit = 0u;
        uint32_t g_level = 0u;
        uint32_t g_room = 0u;
        uint32_t g_teamCheckpointSeq = 0u; // last team checkpoint whose restart snapshot this game took
        int g_localCheckpoint = -1;        // (point << 8 | room) this game collected itself
        uint64_t g_pauseStartedMs = 0u;
        uint64_t g_pauseTotalMs = 0u;
        bool g_campaignDirty = false;
        bool g_campaignReceived = false;
        uint64_t g_lastCampaignPollMs = 0u;
        uint64_t g_lastSlowPollMs = 0u;
        uint64_t g_lastPosePollMs = 0u;

        // Pickup journal (current visit/level scoped)
        std::array<LivePickupEntry, kMaxRooms * kMaxIdsPerRoom> g_livePickups{};
        bool g_replayingBoxOpen = false;
        // Authored switch placement table (mirrors Xbox coop/pal-switch.c)
        uint32_t g_switchRegisteredLevel = 0u;
        std::array<SwitchPlacement, kSwitchCapacity> g_switchPlacements{};
        // Late-join room arm state (mirrors Xbox coop/pal-latejoin.c)
        uint32_t g_lateJoinPendingLevel = 0u, g_lateJoinPendingRoom = 0u;
        uint32_t g_lateJoinDirectLevel = 0u, g_lateJoinDirectRoom = 0u;

        // Phase 3 shared Enemy / Projectile / Bonus state
        bool g_enemyPoseFrameActive = false;
        bool g_inProjReplay = false;
        bool g_bonusStockCallingHurt = false;
        bool g_bonusStartHeld = false;
        BonusCatHold g_bonusCatHold{};
        BonusGroupState g_bonusGroup{};

        // Pause & dialogue LSTRINGS lookup cache
        bool g_localPauseOpen = false;
        bool g_hostPauseVisible = false;
        bool g_lastPublishedPause = false;
        uint32_t g_cachedLocPtr = 0u;
        uint16_t g_cachedLocTable = 0u;
        uint16_t g_cachedLocIndex = 0u;

        // House HUBX
        HubPoseWire g_houseHostPose{};
        bool g_houseHostPoseValid = false;
        bool g_houseHasFollowNode = false;
        bool g_guestAtHostNode = false;
        uint32_t g_houseFollowTargetNode = 0u;
        // Xbox confirmed_portal_visit (host) and routing_direction / reported_route (guest).
        uint32_t g_confirmedPortalVisit = 0u;
        PalHouseDirection g_houseRouting = PAL_HOUSE_NO_DIRECTION;
        uint32_t g_reportedPortalRoute = 0u;
        bool g_reportedPortalBlock = false;
        // HUB_UpdateStates frame: the state before the tick and a portal unlocked for the guest's tick.
        uint32_t g_hubStateBefore = 0u;
        uint32_t g_hubUnlockedFlags = 0u, g_hubLockedBits = 0u;

        // Enemy lifecycle + capture + pose relay
        PalEnemyLifecycleSink g_lifecycleSink = nullptr;
        uint32_t g_lifecycleVisit = 0u;
        std::array<std::array<EnemyLifecycleEntry, kMaxIdsPerRoom>, kMaxRooms> g_lifecycleEntries{};
        std::array<unsigned, kMaxRooms> g_lifecycleCounts{};
        uint32_t g_lifecycleReplayActor = 0u;

        PalEnemyCaptureHeld g_remoteHoldsOriginal = nullptr;
        PalEnemyCaptureHeld g_canLaunchPayload = nullptr;
        uint32_t g_captureReplayActor = 0u;

        // Memory helpers
        inline bool validVa(uint32_t va, uint32_t bytes = 4u)
        {
            return g_rdram && va >= 0x00100000u && va + bytes <= PS2_RAM_SIZE;
        }
        inline uint8_t *resolveGuestBytes(uint8_t *r, uint32_t va, uint32_t bytes)
        {
            if (ps2IsScratchpadAddress(va))
            {
                const uint32_t off = ps2ScratchpadOffset(va);
                uint8_t *sp = g_runtime ? g_runtime->memory().getScratchpad() : ps2GetScratchpadHostPtr();
                if (!sp || bytes > PS2_SCRATCHPAD_SIZE || off > PS2_SCRATCHPAD_SIZE - bytes)
                    return nullptr;
                return sp + off;
            }
            if (!validVa(va, bytes))
                return nullptr;
            return r + (va & PS2_RAM_MASK);
        }
        inline void putBuf32(uint8_t *buf, uint32_t off, uint32_t v) { std::memcpy(buf + off, &v, 4); }
        inline void putBuf64(uint8_t *buf, uint32_t off, uint64_t v) { std::memcpy(buf + off, &v, 8); }
        inline uint8_t r8(const uint8_t *r, uint32_t va) { return r[va & PS2_RAM_MASK]; }
        inline void w8(uint8_t *r, uint32_t va, uint8_t v) { r[va & PS2_RAM_MASK] = v; }
        inline uint16_t r16(const uint8_t *r, uint32_t va)
        {
            uint16_t v = 0u;
            std::memcpy(&v, r + (va & PS2_RAM_MASK), 2);
            return v;
        }
        inline void w16(uint8_t *r, uint32_t va, uint16_t v) { std::memcpy(r + (va & PS2_RAM_MASK), &v, 2); }
        inline uint32_t r32(const uint8_t *r, uint32_t va)
        {
            uint32_t v = 0u;
            std::memcpy(&v, r + (va & PS2_RAM_MASK), 4);
            return v;
        }
        inline void w32(uint8_t *r, uint32_t va, uint32_t v) { std::memcpy(r + (va & PS2_RAM_MASK), &v, 4); }
        inline uint64_t r64(const uint8_t *r, uint32_t va)
        {
            uint64_t v = 0u;
            std::memcpy(&v, r + (va & PS2_RAM_MASK), 8);
            return v;
        }
        inline void w64(uint8_t *r, uint32_t va, uint64_t v) { std::memcpy(r + (va & PS2_RAM_MASK), &v, 8); }
        inline float rF32(const uint8_t *r, uint32_t va)
        {
            float v = 0.0f;
            std::memcpy(&v, r + (va & PS2_RAM_MASK), 4);
            return v;
        }
        inline void wF32(uint8_t *r, uint32_t va, float v) { std::memcpy(r + (va & PS2_RAM_MASK), &v, 4); }
        inline double rF64(const uint8_t *r, uint32_t va)
        {
            double v = 0.0;
            std::memcpy(&v, r + (va & PS2_RAM_MASK), 8);
            return v;
        }

        uint64_t updatePlatformClockMs(uint64_t nowMs, int role, uint32_t curLvl)
        {
            const bool paused = (curLvl >= 3u && curLvl < kLevelCount) &&
                                ((role == 1) ? g_localPauseOpen : g_hostPauseVisible);
            if (paused)
            {
                if (g_pauseStartedMs == 0u)
                    g_pauseStartedMs = nowMs;
            }
            else if (g_pauseStartedMs != 0u)
            {
                if (nowMs >= g_pauseStartedMs)
                    g_pauseTotalMs += (nowMs - g_pauseStartedMs);
                g_pauseStartedMs = 0u;
            }
            const uint64_t activePause = g_pauseTotalMs +
                ((g_pauseStartedMs != 0u && nowMs >= g_pauseStartedMs) ? (nowMs - g_pauseStartedMs) : 0u);
            return (nowMs >= activePause) ? (nowMs - activePause) : 0u;
        }

        int currentRole()
        {
            const int r = coopRole();
            if (r == 1 || r == 2)
                return r;
            const char *s = std::getenv("CITH_SESSION_SLOT");
            if (s && s[0] == '1' && !s[1]) return 1;
            if (s && s[0] == '2' && !s[1]) return 2;
            return 0;
        }

        const char *sessionDir()
        {
            const char *dir = std::getenv("CITH_SESSION_DIR");
            return (dir && dir[0]) ? dir : nullptr;
        }

        bool sessionConnected()
        {
            const char *dir = sessionDir();
            if (!dir)
                return false;
            char p[512];
            std::snprintf(p, sizeof(p), "%s/peer-connected", dir);
            return pal_file_exists(p);
        }

        bool makeSessionPath(char *out, size_t cap, const char *leaf)
        {
            const char *dir = sessionDir();
            if (!dir)
                return false;
            const int n = std::snprintf(out, cap, "%s/%s", dir, leaf);
            return n > 0 && static_cast<size_t>(n) < cap;
        }

        bool writeAtomic(const char *leaf, const char *tmpLeaf, const void *data, size_t size)
        {
            char dst[512], tmp[512];
            if (!makeSessionPath(dst, sizeof(dst), leaf) || !makeSessionPath(tmp, sizeof(tmp), tmpLeaf))
                return false;
            PalFile *f = pal_fopen(tmp, "wb");
            if (!f)
                return false;
            const bool ok = pal_fwrite(data, 1, size, f) == size;
            return pal_fclose(f) == 0 && ok && pal_replace_file(tmp, dst);
        }

        bool readExact(const char *leaf, void *out, size_t size)
        {
            char src[512];
            if (!makeSessionPath(src, sizeof(src), leaf))
                return false;
            PalFile *f = pal_fopen(src, "rb");
            if (!f)
                return false;
            const size_t n = pal_fread(out, 1, size, f);
            const bool atEof = (n == size) && (pal_fgetc(f) == EOF);
            pal_fclose(f);
            return atEof;
        }

        size_t readBounded(const char *leaf, void *out, size_t minSize, size_t maxSize)
        {
            char src[512];
            if (!makeSessionPath(src, sizeof(src), leaf))
                return 0u;
            PalFile *f = pal_fopen(src, "rb");
            if (!f)
                return 0u;
            const size_t n = pal_fread(out, 1, maxSize, f);
            const int extra = pal_fgetc(f);
            pal_fclose(f);
            if (extra != EOF || n < minSize)
                return 0u;
            return n;
        }

        bool validBitmapKey(uint32_t level, uint16_t id)
        {
            return level >= 3u && level < kLevelCount && (id & 15u) < kMaxRooms && (id >> 4) > 0u && (id >> 4) < kMaxIdsPerRoom;
        }

        void bitmapSlot(uint32_t level, uint16_t id, uint32_t &outVaOff, uint8_t &outMask)
        {
            const uint32_t slot = (static_cast<uint32_t>(id & 15u) * 512u) + (static_cast<uint32_t>(id) >> 4);
            outVaOff = kSaveBitmapBaseOff + level * kSaveBitmapLevelStride + (slot >> 2);
            outMask = static_cast<uint8_t>(1u << ((slot & 3u) * 2u));
        }

        // Xbox pal-key.c mark_placement: the placement's "collected" bit, so a reload does not respawn it.
        void markPlacementCollected(uint32_t level, uint16_t id)
        {
            if (!g_rdram || kVa_savegamedata == 0u || !validBitmapKey(level, id))
                return;
            uint32_t off = 0u;
            uint8_t mask = 0u;
            bitmapSlot(level, id, off, mask);
            w8(g_rdram, kVa_savegamedata + off, static_cast<uint8_t>(r8(g_rdram, kVa_savegamedata + off) | mask));
        }

        // Xbox pal-key.c cancel_drop_arc: a just-dropped pickup can still be in the stock moving list
        // (PICKUP_AddToMovingList: entry +0 actor, +0x34 prev, +0x38 next).
        void cancelPickupDropArc(uint32_t actor)
        {
            if (!g_rdram || kVa_PICKUP_pMovingList == 0u)
                return;
            uint32_t arc = r32(g_rdram, kVa_PICKUP_pMovingList);
            for (unsigned guard = 0u; arc != 0u && guard < 64u; ++guard)
            {
                if (!validVa(arc, 0x3Cu))
                    return;
                const uint32_t prev = r32(g_rdram, arc + 0x34u), next = r32(g_rdram, arc + 0x38u);
                if (r32(g_rdram, arc) != actor)
                {
                    arc = next;
                    continue;
                }
                if (prev)
                    w32(g_rdram, prev + 0x38u, next);
                else
                    w32(g_rdram, kVa_PICKUP_pMovingList, next);
                if (next)
                    w32(g_rdram, next + 0x34u, prev);
                w32(g_rdram, arc, 0u);
                w32(g_rdram, arc + 0x34u, 0u);
                w32(g_rdram, arc + 0x38u, 0u);
                return;
            }
        }

        bool g_replayingThingHit = false;
        bool g_replayingGooSpawn = false;

        bool isThing(uint32_t actor)
        {
            if (!validVa(actor, kThingChildOff + 4u))
                return false;
            const uint16_t sub = r16(g_rdram, actor + kEntitySubtypeOff);
            return r16(g_rdram, actor + kEntityTypeOff) == 10u && (sub == 18u || sub == 19u);
        }

        // Xbox pal-key.c color(): one colored key placed in this room, as a pickup (kind 0, subtypes
        // 8..11) or held by a Thing (kind 10, subtypes 26..29).
        uint8_t pickupKeyColor(uint32_t actor, uint16_t kind, uint16_t firstSubtype, uint32_t room)
        {
            const uint16_t id = r16(g_rdram, actor + kEntityIdOff), sub = r16(g_rdram, actor + kEntitySubtypeOff);
            if (r16(g_rdram, actor + kEntityTypeOff) != kind || (id & 15u) != room || id < 16u ||
                (id >> 4) >= kMaxIdsPerRoom || sub < firstSubtype || sub >= firstSubtype + 4u)
                return 0u;
            return static_cast<uint8_t>(1u << (sub - firstSubtype));
        }

        uint8_t thingHeldColors(uint32_t thing, uint32_t room)
        {
            uint8_t mask = 0u;
            for (uint32_t key = r32(g_rdram, thing + kThingChildOff), n = 0u; key != 0u && n < 16u;
                 key = r32(g_rdram, key + kEntityNextOff), ++n)
            {
                if (!validVa(key, 0x100u))
                    break;
                mask |= pickupKeyColor(key, 10u, 26u, room);
            }
            return mask;
        }

        inline uint32_t switchIndex(uint16_t id)
        {
            const uint32_t room = static_cast<uint32_t>(id & 15u);
            const uint32_t ord = static_cast<uint32_t>(id >> 4u);
            return (room < kMaxRooms && ord < kMaxIdsPerRoom) ? (room * kMaxIdsPerRoom + ord) : kSwitchCapacity;
        }

        inline bool supportedSwitchSubtype(uint16_t subtype)
        {
            return subtype == kSwitchContact || subtype == kSwitchOneShotContact ||
                   (subtype >= kSwitchFirstShoot && subtype <= kSwitchLastShoot);
        }

        SwitchPlacement *liveSwitchPlacement(const uint8_t *rdram, uint32_t actor, bool currentOnly)
        {
            if (!rdram || !validVa(actor, kSwitchCameraOff + 4u) || kVa_MAIN_uCurLevel == 0u ||
                r32(rdram, kVa_MAIN_uCurLevel) != g_switchRegisteredLevel ||
                (r32(rdram, actor + kEntityFlagsOff) & kSwitchRetired) != 0u ||
                r16(rdram, actor + kEntityTypeOff) != kSwitchKind ||
                !supportedSwitchSubtype(r16(rdram, actor + kEntitySubtypeOff)))
                return nullptr;
            const uint16_t id = r16(rdram, actor + kEntityIdOff);
            const uint32_t idx = switchIndex(id);
            if (idx >= kSwitchCapacity)
                return nullptr;
            if (currentOnly && (kVa_LEVEL_nActiveSection == 0u || (id & 15u) != r32(rdram, kVa_LEVEL_nActiveSection)))
                return nullptr;
            SwitchPlacement &p = g_switchPlacements[idx];
            return (p.actor == actor && p.children == r32(rdram, actor + kSwitchChildrenOff) &&
                    p.count == r32(rdram, actor + kSwitchChildCountOff)) ? &p : nullptr;
        }

        bool switchSplinesStarted(const uint8_t *rdram, const SwitchPlacement &p)
        {
            if (!validVa(p.children, 4u))
                return false;
            for (uint32_t i = 0u; i < p.count; ++i)
            {
                const uint32_t child = r32(rdram, p.children + 4u * i);
                if (!child)
                    continue;
                if (!validVa(child, 0x60u) ||
                    (r16(rdram, child + kSwitchPathFlagsOff) & kSwitchHasPath) == 0u ||
                    (r32(rdram, child + kSwitchModeOff) & kSwitchStarted) == 0u)
                    return false;
            }
            return true;
        }

        bool switchCameraPending(const uint8_t *rdram, const SwitchPlacement &p)
        {
            if (kVa_CAMCS_bActive == 0u || kVa_CAMCS_pCameras == 0u ||
                kVa_CAMCS_ppTriggerListContents == 0u || kVa_CAMCS_uNumTriggerListContents == 0u)
                return false;
            return r32(rdram, kVa_CAMCS_bActive) != 0u &&
                   r32(rdram, kVa_CAMCS_pCameras) == r32(rdram, p.actor + kSwitchCameraOff) &&
                   r32(rdram, kVa_CAMCS_ppTriggerListContents) == p.children &&
                   r32(rdram, kVa_CAMCS_uNumTriggerListContents) == p.count;
        }

        void observeSwitchPlacement(const uint8_t *rdram, SwitchPlacement &p, bool value, bool stockRestore)
        {
            if (p.applied == value)
                return;
            const uint16_t id = r16(rdram, p.actor + kEntityIdOff);
            if (pal_switch_record_edge(id, value, p.spline, stockRestore))
                p.applied = value;
        }

        bool levelReady(const uint8_t *rdram);

        void retryPendingSplineSwitches(const uint8_t *rdram)
        {
            if (!rdram || currentRole() == 0 || !levelReady(rdram) || kVa_MAIN_uCurLevel == 0u)
                return;
            const uint32_t curLvl = r32(rdram, kVa_MAIN_uCurLevel);
            if (curLvl < 3u || curLvl >= kLevelCount || curLvl != g_switchRegisteredLevel)
                return;
            for (uint32_t i = 0u; i < kSwitchCapacity; ++i)
            {
                SwitchPlacement &p = g_switchPlacements[i];
                if (!p.actor || !p.spline || p.applied)
                    continue;
                if (!liveSwitchPlacement(rdram, p.actor, true))
                    continue;
                if ((r32(rdram, p.actor + kSwitchModeOff) & 3u) == kSwitchStarted && switchSplinesStarted(rdram, p))
                    observeSwitchPlacement(rdram, p, true, false);
            }
        }

        bool hasRoomEntry(const uint8_t *rdram, uint32_t room)
        {
            if (!rdram || kVa_LEVEL_Level == 0u || room >= kRoomCatalogLimit)
                return false;
            const uint32_t entry = kVa_LEVEL_Level + room * kRoomCatalogStride;
            if (!validVa(entry, kPcmSpawnsOff + 4u) || r32(rdram, entry) == 0u)
                return false;
            const uint32_t header = r32(rdram, entry + kPcmHeaderOff);
            const uint32_t spawns = r32(rdram, entry + kPcmSpawnsOff);
            if (!validVa(header, kPcmSpawnCountOff + 4u) || !validVa(spawns, kPcmSpawnStride))
                return false;
            const int32_t count = static_cast<int32_t>(r32(rdram, header + kPcmSpawnCountOff));
            for (int32_t i = 0; i < count; ++i)
            {
                const uint32_t row = spawns + static_cast<uint32_t>(i) * kPcmSpawnStride;
                if (!validVa(row, kPcmSpawnStride))
                    break;
                if (rdram[(row + kPcmSpawnIdOff) & PS2_RAM_MASK] == kRoomEntryMarker)
                    return true;
            }
            return false;
        }

        // Xbox pal-switch.c __wrap_sub_000D6610 / live_placement: a live switch of a synced subtype
        // (1 contact, 4 one-shot contact, 5..7 shoot) in the current room whose children are only the
        // kinds the stock list dispatcher starts: platforms, or Goonamite under a one-shot contact.
        bool sharedSwitch(const uint8_t *rdram, uint32_t sw)
        {
            if (!validVa(sw, kSwitchCameraOff + 4u) || kVa_LEVEL_nActiveSection == 0u ||
                r16(rdram, sw + kEntityTypeOff) != kSwitchKind || (r32(rdram, sw + kEntityFlagsOff) & kSwitchRetired) != 0u)
                return false;
            const uint16_t subtype = r16(rdram, sw + kEntitySubtypeOff);
            if (subtype != kSwitchContact && subtype != kSwitchOneShotContact &&
                (subtype < kSwitchFirstShoot || subtype > kSwitchLastShoot))
                return false;
            if ((r16(rdram, sw + kEntityIdOff) & 15u) != r32(rdram, kVa_LEVEL_nActiveSection))
                return false;
            const uint32_t children = r32(rdram, sw + kSwitchChildrenOff), count = r32(rdram, sw + kSwitchChildCountOff);
            if (!validVa(children, 4u) || count == 0u || count > kMaxIdsPerRoom)
                return false;
            bool any = false;
            for (uint32_t i = 0u; i < count; ++i)
            {
                const uint32_t child = r32(rdram, children + 4u * i);
                if (!child)
                    continue;
                if (!validVa(child, 0x60u))
                    return false;
                const uint16_t kind = r16(rdram, child + kEntityTypeOff);
                if (kind != kSwitchChildPlatform && !(kind == kSwitchChildGoonamite && subtype == kSwitchOneShotContact))
                    return false;
                any = true;
            }
            return any;
        }

        bool inCampaignPlayableLevel(uint32_t level, uint32_t room)
        {
            return level >= 3u && level < kLevelCount && room < kMaxRooms;
        }

        bool isFiniteMat4(const float m[16])
        {
            for (int i = 0; i < 16; ++i)
            {
                if (!std::isfinite(m[i]) || std::fabs(m[i]) > 1e7f)
                    return false;
            }
            return true;
        }

        // ENTITYLINK_RemoveFromList unlinks through the actor's own prev/next without checking that the actor is
        // in that list. Moving an actor that is already dead (collected locally while a stale remote retire was
        // pending) therefore relinks it onto the dead list head as its own successor, and the next walk of that
        // list (PICKUP_SaveEntityInfo at a checkpoint) never ends. Only actors found in the live list move.
        bool listContains(const uint8_t *rdram, uint32_t listVa, uint32_t actorVa)
        {
            if (!rdram || listVa == 0u)
                return false;
            uint32_t next = r32(rdram, listVa);
            for (unsigned guard = 0u; next != 0u && guard < 4096u; ++guard)
            {
                if (next == actorVa)
                    return true;
                if (!validVa(next, 0x100u))
                    return false;
                next = r32(rdram, next + kEntityNextOff);
            }
            return false;
        }

        void retireActorFromLists(uint8_t *rdram, uint32_t actorVa, uint32_t liveListVa, uint32_t deadListVa)
        {
            if (!g_runtime || !g_callGuest4 || !validVa(actorVa, 0x100u))
                return;
            if (!listContains(rdram, liveListVa, actorVa))
                return; // already retired by the game itself; its trees were cleared then
            if (kVa_ENTITYLINK_SwapBetweenLists != 0u && liveListVa != 0u && deadListVa != 0u)
                g_callGuest4(*g_runtime, kVa_ENTITYLINK_SwapBetweenLists, actorVa, liveListVa, deadListVa, 0u);
            if (kVa_OBJTREEREND_RemoveEntityFromTree != 0u)
                g_callGuest4(*g_runtime, kVa_OBJTREEREND_RemoveEntityFromTree, actorVa, 0u, 0u, 0u);
            if (kVa_OBJTREECOL_RemoveEntityFromTree != 0u)
                g_callGuest4(*g_runtime, kVa_OBJTREECOL_RemoveEntityFromTree, actorVa, 0u, 0u, 0u);
            (void)rdram;
        }

        void refreshGuestCampaignViews(uint8_t *rdram, PS2Runtime &runtime, bool inHouse)
        {
            if (!g_callGuest4 || kVa_savegamedata == 0u)
                return;

            if (kVa_SAVEGAME_CalculateMaindataTotals != 0u)
            {
                // SAVEGAME_CalculateMaindataTotals accumulates into +0x0C..+0x18 without zeroing first.
                w32(rdram, kVa_savegamedata + 0x0Cu, 0u);
                w32(rdram, kVa_savegamedata + 0x10u, 0u);
                w32(rdram, kVa_savegamedata + 0x14u, 0u);
                w32(rdram, kVa_savegamedata + 0x18u, 0u);
                g_callGuest4(runtime, kVa_SAVEGAME_CalculateMaindataTotals, 0u, 0u, 0u, 0u);
            }
            if (inHouse && kVa_MAIN_uCurLevel != 0u && r32(rdram, kVa_MAIN_uCurLevel) == kHouseLevel &&
                kVa_HUB_pCurrentNode != 0u && kVa_HUB_FindNodeAssociationFromNode != 0u &&
                kVa_HUB_SetupDisplayDataToShow != 0u && kVa_HUB_NodeDisplayData != 0u)
            {
                const uint32_t curNode = r32(rdram, kVa_HUB_pCurrentNode);
                if (validVa(curNode, 0x20u))
                {
                    const uint32_t assoc = g_callGuest4(runtime, kVa_HUB_FindNodeAssociationFromNode, curNode, 0u, 0u, 0u);
                    if (validVa(assoc, 0x20u))
                    {
                        std::memset(rdram + (kVa_HUB_NodeDisplayData & PS2_RAM_MASK), 0, 0x20u);
                        g_callGuest4(runtime, kVa_HUB_SetupDisplayDataToShow, assoc, 1u, 0u, 0u);
                    }
                }
            }
        }

        // ---- HUB Pose ("HUBX") & Guest House Navigation ----
        // Xbox node_id: a HUB_Nodes row's id, PAL_HOUSE_NODE_COUNT for anything else.
        uint32_t hubNodeId(const uint8_t *rdram, uint32_t node)
        {
            if (kVa_HUB_Nodes == 0u || node < kVa_HUB_Nodes || node >= kVa_HUB_Nodes + kHubNodeMax * kHubNodeStride ||
                ((node - kVa_HUB_Nodes) % kHubNodeStride) != 0u)
                return PAL_HOUSE_NODE_COUNT;
            return r32(rdram, node);
        }

        uint32_t findCurrentHubNodeIdx(const uint8_t *rdram)
        {
            if (kVa_HUB_Nodes == 0u || kVa_HUB_pCurrentNode == 0u)
                return 0u;
            const uint32_t ptr = r32(rdram, kVa_HUB_pCurrentNode);
            if (ptr < kVa_HUB_Nodes || ptr >= kVa_HUB_Nodes + kHubNodeMax * kHubNodeStride ||
                ((ptr - kVa_HUB_Nodes) % kHubNodeStride) != 0u)
                return 0u;
            const uint32_t id = r32(rdram, ptr);
            return id < PAL_HOUSE_NODE_COUNT ? id : ((ptr - kVa_HUB_Nodes) / kHubNodeStride);
        }

        uint32_t findHubNodeVaById(const uint8_t *rdram, uint32_t targetId)
        {
            if (kVa_HUB_Nodes == 0u || targetId >= PAL_HOUSE_NODE_COUNT)
                return 0u;
            for (uint32_t i = 0u; i < PAL_HOUSE_NODE_COUNT; ++i)
            {
                const uint32_t va = kVa_HUB_Nodes + i * kHubNodeStride;
                if (r32(rdram, va) == targetId)
                    return va;
            }
            return kVa_HUB_Nodes + targetId * kHubNodeStride;
        }

        void syncHubPoseWire(uint8_t *rdram, int role, uint32_t curLvl)
        {
            if (curLvl != kHouseLevel || kVa_Player == 0u || kVa_CAMERA_WorldToCameraMatrix == 0u)
            {
                g_confirmedPortalVisit = 0u;
                g_houseHostPoseValid = false;
                g_houseHasFollowNode = false;
                g_guestAtHostNode = false;
                return;
            }
            const uint32_t camWorldVa = (kVa_CAMERA_Camera != 0u) ? kVa_CAMERA_Camera : (kVa_CAMERA_WorldToCameraMatrix - 0x50u);

            if (role == 1)
            {
                HubPoseWire wire{};
                std::memcpy(wire.magic, "HUBX", 4);
                wire.visible = 1u;
                wire.portal_visit = g_confirmedPortalVisit;
                // Xbox publish_house: while walking forward, the node being walked to.
                uint32_t nodeIdx = hubNodeId(rdram, kVa_HUB_pCurrentNode != 0u ? r32(rdram, kVa_HUB_pCurrentNode) : 0u);
                if (kVa_HUB_State != 0u && r32(rdram, kVa_HUB_State) == kHubWalkingState && kVa_HUB_nDirection != 0u &&
                    static_cast<int32_t>(r32(rdram, kVa_HUB_nDirection)) >= 0 && kVa_HUB_pTargetNode != 0u)
                {
                    const uint32_t destination = hubNodeId(rdram, r32(rdram, kVa_HUB_pTargetNode));
                    if (destination < PAL_HOUSE_NODE_COUNT)
                        nodeIdx = destination;
                }
                wire.follow_node = (nodeIdx < PAL_HOUSE_NODE_COUNT) ? (nodeIdx + 1u) : 0u;
                std::memcpy(wire.cat, rdram + (kVa_Player & PS2_RAM_MASK), 64);
                std::memcpy(wire.view, rdram + (kVa_CAMERA_WorldToCameraMatrix & PS2_RAM_MASK), 64);
                std::memcpy(wire.world, rdram + (camWorldVa & PS2_RAM_MASK), 64);
                writeAtomic("hub.pose", "hub.pose.tmp", &wire, sizeof(wire));
                g_houseHostPoseValid = false;
                g_houseHasFollowNode = false;
                g_guestAtHostNode = false;
            }
            else if (role == 2)
            {
                HubPoseWire wire{};
                if (readExact("hub.pose", &wire, sizeof(wire)) &&
                    std::memcmp(wire.magic, "HUBX", 4) == 0 &&
                    wire.visible <= 1u &&
                    wire.follow_node <= PAL_HOUSE_NODE_COUNT &&
                    isFiniteMat4(wire.cat))
                {
                    g_houseHostPose = wire;
                    g_houseHostPoseValid = wire.visible != 0u && std::fabs(wire.cat[15]) > 0.01f;
                    g_houseHasFollowNode = (wire.follow_node > 0u && wire.follow_node <= PAL_HOUSE_NODE_COUNT);
                    if (g_houseHasFollowNode)
                        g_houseFollowTargetNode = wire.follow_node - 1u;
                }
                else
                {
                    g_houseHostPoseValid = false;
                    g_houseHasFollowNode = false;
                }
            }
        }

        // ---- Pause ("CITHXPAUSE1") ----
        bool detectLocalPauseMenuOpen(const uint8_t *rdram)
        {
            if (kVa_GAMESTATE_pFSM == 0u || kVa_PAUSEMENU_Menus == 0u)
                return false;
            const uint32_t rootMenu = r32(rdram, kVa_PAUSEMENU_Menus);
            if (!validVa(rootMenu, 0x20u))
                return false;
            return r32(rdram, rootMenu + 0x14u) == 1u || r32(rdram, rootMenu + 0x14u) == 2u;
        }

        bool levelReady(const uint8_t *rdram);

        void syncPauseWire(uint8_t *rdram, int role, uint32_t curLvl)
        {
            g_localPauseOpen = (curLvl != 0u) && detectLocalPauseMenuOpen(rdram);
            // Xbox pal-session.c:484: stock committed Exit to Menu (exit 6) from this Cat's pause, or the host left a
            // level that way: leave the round without closing the title.
            if ((g_localPauseOpen || (role == 1 && curLvl != 0u)) && kVa_LEVELEXIT_eExitState != 0u &&
                r32(rdram, kVa_LEVELEXIT_eExitState) == 6u)
                writeAtomic("xbox.leave", "xbox.leave.tmp", "", 0u);
            // Xbox pal-session.c: the host's pause counts only in a ready level, and is written when it changes.
            const bool ready = curLvl != 0u && levelReady(rdram);
            if (role == 1)
            {
                const bool paused = ready && g_localPauseOpen;
                if (paused != g_lastPublishedPause)
                {
                    const char *msg = paused ? "CITHXPAUSE1 1\n" : "CITHXPAUSE1 0\n";
                    if (writeAtomic("xbox.pause", "xbox.pause.tmp", msg, 14u))
                        g_lastPublishedPause = paused;
                }
                g_hostPauseVisible = false;
            }
            else if (role == 2)
            {
                bool paused = false;
                char buf[32]{};
                if (sessionConnected() && readBounded("xbox.pause", buf, 12u, sizeof(buf) - 1u) > 0u)
                {
                    unsigned state = 0u;
                    paused = std::sscanf(buf, "CITHXPAUSE1 %u", &state) == 1 && state != 0u;
                }
                g_hostPauseVisible = paused && ready;
            }
        }

        // ---- Phase 1 Shared PS2 Stock Helpers ----
        uint32_t heartFlightSlot(const uint8_t *rdram, unsigned i)
        {
            if (!rdram || kVa_HUDPICKUP_pBuffer == 0u || i >= 3u)
                return 0u;
            const uint32_t flight = kVa_HUDPICKUP_pBuffer + i * 0x28u;
            if (r32(rdram, flight + 0x24u) != 1u)
                return 0u;
            const uint32_t actor = r32(rdram, flight);
            if (!validVa(actor, 0x60u) || r16(rdram, actor + kEntitySubtypeOff) != PAL_PICKUP_HEART)
                return 0u;
            return flight;
        }

        void clearCapturedParticlesForVa(uint32_t targetVa)
        {
            if (targetVa != 0u && g_runtime && g_callGuest4 && kVa_PLAYERWEAPON_KillCapturedParticlesForBubble != 0u)
                g_callGuest4(*g_runtime, kVa_PLAYERWEAPON_KillCapturedParticlesForBubble, targetVa, 0u, 0u, 0u);
        }

        uint16_t lstringsGlobalDialogueBase(const uint8_t *rdram, uint32_t entriesVa, uint16_t entryCount)
        {
            if (entryCount == 191u) return 178u; // Xbox PAL (canonical)
            if (entryCount == 174u) return 161u; // PS2 PAL
            if (entryCount == 164u) return 153u; // Xbox NTSC
            for (uint16_t i = 0u; i < entryCount; ++i)
            {
                const uint32_t descVa = r32(rdram, entriesVa + static_cast<uint32_t>(i) * 4u);
                if (validVa(descVa, 8u) && r32(rdram, descVa + 4u) != 0u)
                    return i;
            }
            return 0u;
        }

        bool lstringsToWireIndex(const uint8_t *rdram, uint16_t table, uint32_t entriesVa,
                                 uint16_t entryCount, uint16_t localIndex, uint16_t *outWireIndex)
        {
            if (localIndex >= entryCount || !outWireIndex)
                return false;
            if (table == 0u)
            {
                if (entryCount == 191u)
                {
                    *outWireIndex = localIndex;
                    return true;
                }
                const uint16_t base = lstringsGlobalDialogueBase(rdram, entriesVa, entryCount);
                if (base > 0u && localIndex >= base && localIndex <= base + 10u)
                {
                    *outWireIndex = static_cast<uint16_t>(178u + (localIndex - base));
                    return true;
                }
                return false;
            }
            if (table == 1u && entryCount == 228u)
            {
                if (localIndex < 215u)
                {
                    *outWireIndex = localIndex;
                    return true;
                }
                *outWireIndex = static_cast<uint16_t>(localIndex + 41u);
                return true;
            }
            *outWireIndex = localIndex;
            return true;
        }

        bool lstringsFromWireIndex(const uint8_t *rdram, uint16_t table, uint32_t entriesVa,
                                   uint16_t entryCount, uint16_t wireIndex, uint16_t *outLocalIndex)
        {
            if (!outLocalIndex)
                return false;
            if (table == 0u)
            {
                if (entryCount == 191u)
                {
                    if (wireIndex >= entryCount)
                        return false;
                    *outLocalIndex = wireIndex;
                    return true;
                }
                const uint16_t base = lstringsGlobalDialogueBase(rdram, entriesVa, entryCount);
                if (base > 0u && wireIndex >= 178u && wireIndex <= 188u)
                {
                    const uint16_t mapped = static_cast<uint16_t>(base + (wireIndex - 178u));
                    if (mapped >= entryCount)
                        return false;
                    *outLocalIndex = mapped;
                    return true;
                }
                return false;
            }
            if (table == 1u && entryCount == 228u)
            {
                if (wireIndex < 215u)
                {
                    *outLocalIndex = wireIndex;
                    return true;
                }
                if (wireIndex >= 256u && wireIndex < 269u)
                {
                    *outLocalIndex = static_cast<uint16_t>(wireIndex - 41u);
                    return true;
                }
                return false;
            }
            if (wireIndex >= entryCount)
                return false;
            *outLocalIndex = wireIndex;
            return true;
        }

        bool lstringsEntryVa(const uint8_t *rdram, uint16_t table, uint16_t index, uint32_t *outVa)
        {
            if (!rdram || kVa_LSTRINGS_uNumberOfTextBlocks == 0u || kVa_LSTRINGS_BlockList == 0u || !outVa)
                return false;
            const uint32_t tableCount = r32(rdram, kVa_LSTRINGS_uNumberOfTextBlocks);
            if (table >= tableCount || table >= 8u)
                return false;
            const uint32_t slotVa = kVa_LSTRINGS_BlockList + static_cast<uint32_t>(table) * 0xCu;
            const uint32_t baseVa = r32(rdram, slotVa);
            const uint32_t entriesVa = r32(rdram, slotVa + 4u);
            if (!validVa(baseVa, 0x10u) || !validVa(entriesVa, 4u))
                return false;
            const uint16_t entryCount = r16(rdram, baseVa + 0xAu);
            if (entryCount > 8192u)
                return false;
            uint16_t localIndex = 0u;
            if (!lstringsFromWireIndex(rdram, table, entriesVa, entryCount, index, &localIndex))
                return false;
            const uint32_t descVa = r32(rdram, entriesVa + static_cast<uint32_t>(localIndex) * 4u);
            if (!validVa(descVa, 4u))
                return false;
            const uint32_t strVa = baseVa + r32(rdram, descVa);
            if (!validVa(strVa, 1u))
                return false;
            *outVa = strVa;
            return true;
        }

        bool lstringsFindLocId(const uint8_t *rdram, uint32_t ptrVa, uint16_t *outTable, uint16_t *outIndex)
        {
            if (!rdram || !ptrVa)
                return false;
            if (ptrVa == g_cachedLocPtr)
            {
                *outTable = g_cachedLocTable;
                *outIndex = g_cachedLocIndex;
                return true;
            }
            if (kVa_LSTRINGS_uNumberOfTextBlocks == 0u || kVa_LSTRINGS_BlockList == 0u)
                return false;
            const uint32_t tableCount = std::min<uint32_t>(r32(rdram, kVa_LSTRINGS_uNumberOfTextBlocks), 8u);
            for (uint32_t t = 0u; t < tableCount; ++t)
            {
                const uint32_t slotVa = kVa_LSTRINGS_BlockList + t * 0xCu;
                const uint32_t baseVa = r32(rdram, slotVa);
                const uint32_t entriesVa = r32(rdram, slotVa + 4u);
                if (!validVa(baseVa, 0x10u) || !validVa(entriesVa, 4u))
                    continue;
                const uint16_t entryCount = std::min<uint16_t>(r16(rdram, baseVa + 0xAu), 8192u);
                for (uint16_t i = 0u; i < entryCount; ++i)
                {
                    const uint32_t descVa = r32(rdram, entriesVa + static_cast<uint32_t>(i) * 4u);
                    if (validVa(descVa, 4u) && baseVa + r32(rdram, descVa) == ptrVa)
                    {
                        uint16_t wireIndex = 0u;
                        if (!lstringsToWireIndex(rdram, static_cast<uint16_t>(t), entriesVa, entryCount, i, &wireIndex))
                            return false;
                        g_cachedLocPtr = ptrVa;
                        g_cachedLocTable = static_cast<uint16_t>(t);
                        g_cachedLocIndex = wireIndex;
                        *outTable = g_cachedLocTable;
                        *outIndex = g_cachedLocIndex;
                        return true;
                    }
                }
            }
            return false;
        }

        // ---- Bubble Visual Capture ----
        struct BubbleDrawFrameState
        {
            bool ready = false;
            uint32_t level = 0u;
            uint32_t room = 0u;
            unsigned count = 0u;
            PalBubbleVisualReplica replicas[PAL_BUBBLE_VISUAL_REPLICAS]{};
        };
        BubbleDrawFrameState g_bubbleDrawFrame{};
        std::array<uint32_t, PAL_PLAYER_SEATS> g_carrySeatModels{};

        uint16_t resolvePayloadAuthoredId(const uint8_t *rdram, uint32_t curRoom, uint32_t orig)
        {
            if (orig == 0u)
                return 0u;
            const uint16_t machine = pal_goo_stock_source(orig);
            if (machine != 0u)
                return static_cast<uint16_t>(PAL_BUBBLE_GOO_TAG | machine);
            const uint16_t loose = pal_loose_goo_id(orig);
            if (loose != 0u)
                return static_cast<uint16_t>(PAL_BUBBLE_LOOSE_GOO_TAG | loose);
            PalEnemyIdentity identity{};
            if (validVa(orig, 0x60u) && pal_enemy_authored_combat(orig, &identity) && identity.room == curRoom)
                return r16(rdram, orig + kEntityIdOff);
            return 0u;
        }

        void captureLocalBubblesForVisual(const uint8_t *rdram, uint32_t curRoom)
        {
            std::array<PalBubbleVisualRow, PAL_BUBBLE_VISUAL_ROWS> rows{};
            unsigned count = 0u;
            auto appendRow = [&](uint8_t kind, uint8_t slotId, uint16_t authoredId, uint32_t slotVa) {
                if (count >= PAL_BUBBLE_VISUAL_ROWS)
                    return;
                // Xbox sample_pool: the shell as it is now (stock grows a fresh carry towards 550 itself).
                const float radius = 1.5f * rF32(rdram, slotVa + kBubbleSizeOff);
                if (!(radius > 0.0f) || !std::isfinite(radius))
                    return;
                PalBubbleVisualRow row{};
                row.kind = kind;
                row.slot = slotId;
                row.authored_id = authoredId;
                std::memcpy(row.xyz, rdram + ((slotVa + kBubblePosOff) & PS2_RAM_MASK), 12);
                if (!std::isfinite(row.xyz[0]) || !std::isfinite(row.xyz[1]) || !std::isfinite(row.xyz[2]))
                    return;
                row.radius = radius;
                rows[count++] = row;
            };

            if (kVa_PLAYERWEAPON_CaptureBubbles != 0u)
            {
                for (unsigned i = 0u; i < kCaptureBubbleCount && count < PAL_BUBBLE_VISUAL_ROWS; ++i)
                {
                    const uint32_t slot = kVa_PLAYERWEAPON_CaptureBubbles + i * kCaptureBubbleStride;
                    if (!validVa(slot, 0x200u) || !(rF32(rdram, slot + kFloatTimeOff) > 0.0f))
                        continue;
                    appendRow(0u, static_cast<uint8_t>(i), 0u, slot);
                }
            }
            if (kVa_PLAYERWEAPON_FiredBubbles != 0u)
            {
                for (unsigned i = 0u; i < kFiredBubbleCount && count < PAL_BUBBLE_VISUAL_ROWS; ++i)
                {
                    const uint32_t slot = kVa_PLAYERWEAPON_FiredBubbles + i * kFiredBubbleStride;
                    if (!validVa(slot, 0x200u))
                        continue;
                    const uint32_t proxy = r32(rdram, slot + kFiredProxyOff);
                    if (proxy == 0u || !validVa(proxy, 0x60u) || (r16(rdram, proxy + kFiredProxyFlagsOff) & 1u) != 0u)
                        continue;
                    appendRow(0u, static_cast<uint8_t>(PAL_BUBBLE_EMPTY_SLOTS + i), 0u, slot);
                }
            }
            if (kVa_PLAYERWEAPON_EnemyPickups != 0u)
            {
                for (unsigned i = 0u; i < kFloatPoolCount && count < PAL_BUBBLE_VISUAL_ROWS; ++i)
                {
                    const uint32_t slot = kVa_PLAYERWEAPON_EnemyPickups + i * kFloatPoolStride;
                    if (!validVa(slot, 0x200u) || !(rF32(rdram, slot + kFloatTimeOff) > 0.0f))
                        continue;
                    const uint32_t orig = r32(rdram, slot + kFloatOriginalOff);
                    appendRow(1u, static_cast<uint8_t>(i), resolvePayloadAuthoredId(rdram, curRoom, orig), slot);
                }
            }
            if (kVa_PLAYERWEAPON_CollectedEnemy != 0u && count < PAL_BUBBLE_VISUAL_ROWS &&
                validVa(kVa_PLAYERWEAPON_CollectedEnemy, 0x200u) &&
                rF32(rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryTimeOff) > 0.0f)
            {
                const uint32_t orig = r32(rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryOriginalOff);
                appendRow(2u, 0u, resolvePayloadAuthoredId(rdram, curRoom, orig), kVa_PLAYERWEAPON_CollectedEnemy);
            }
            pal_bubble_visual_capture(rows.data(), count);
        }

        bool levelReady(const uint8_t *rdram)
        {
            if (!rdram || kVa_MAIN_uCurLevel == 0u || r32(rdram, kVa_MAIN_uCurLevel) == 0u)
                return false;
            if (kVa_MAIN_bExitLevel != 0u && r32(rdram, kVa_MAIN_bExitLevel) != 0u)
                return false;
            if (kVa_MAIN_bExitSection != 0u && r32(rdram, kVa_MAIN_bExitSection) != 0u)
                return false;
            if (kVa_LEVELEXIT_eExitState != 0u && r32(rdram, kVa_LEVELEXIT_eExitState) != 0u)
                return false;
            // Xbox PLAY_MODE == TITLE_ATTRACT_DEMO: PADCAPTURE_HandleDemo sets status 3 for the
            // title demo. DO_DEMO is the build's demo-enable switch (1 in normal play), not this.
            if (kVa_PADCAPTURE_uStatus != 0u && isAttractDemoStatus(r32(rdram, kVa_PADCAPTURE_uStatus)))
                return false;
            if (kVa_LEVEL_pActiveLevelSection == 0u)
                return false;
            const uint32_t sec = r32(rdram, kVa_LEVEL_pActiveLevelSection);
            return validVa(sec, 0x40u);
        }

        // Xbox pal-enemy-capture-stock.c stock_room: a campaign level and room that are the current ones, outside
        // the attract demo, a level exit and a reload.
        bool stockRoom(const uint8_t *rdram, uint32_t level, uint32_t room)
        {
            return inCampaignPlayableLevel(level, room) && levelReady(rdram) && r32(rdram, kVa_MAIN_uCurLevel) == level &&
                   kVa_LEVEL_nActiveSection != 0u && r32(rdram, kVa_LEVEL_nActiveSection) == room;
        }

        // Xbox pal-team-stock.c gameplay(): ready and no death under way. PS2 has no DEATH_PENDING; the Cat's
        // damage phase reaching 2 (PLAYER_KillPlayer) is its twin.
        bool teamGameplay(const uint8_t *rdram)
        {
            return levelReady(rdram) && kVa_Player != 0u && r32(rdram, kVa_Player + kPlayerDamagePhaseOff) < 2u;
        }

        // Xbox pal-session.c:568: no dialogue visit until the level is ready; in the House the host's House
        // visit, in a boss level the world visit, elsewhere none.
        uint32_t computeDialogueVisit(const uint8_t *rdram, uint32_t curLvl, uint32_t curRoom, uint32_t &outAttempt)
        {
            const bool ready = curRoom < kMaxRooms && levelReady(rdram);
            const bool boss = ready && pal_boss_level(curLvl);
            outAttempt = boss ? pal_boss_dialogue_attempt() : 0u;
            if (!ready)
                return 0u;
            if (curLvl == kHouseLevel || boss)
                return g_visit;
            return 0u;
        }

        uint32_t findEntryScript(const uint8_t *rdram)
        {
            if (!rdram || kVa_SCRIPTS_ScriptSlots == 0u ||
                kVa_PLAYER_InitForLevelBeforeScript == 0u || kVa_PLAYER_InitForLevelAfterScript == 0u)
                return 0u;
            for (unsigned i = 0u; i < kScriptSlotCount; ++i)
            {
                const uint32_t slot = kVa_SCRIPTS_ScriptSlots + i * kScriptSlotStride;
                if (!validVa(slot, kScriptSlotStride))
                    continue;
                if (r32(rdram, slot + kScriptSlotActiveOff) != 0u &&
                    r32(rdram, slot + kScriptSlotBeginCbOff) == kVa_PLAYER_InitForLevelBeforeScript &&
                    r32(rdram, slot + kScriptSlotEndCbOff) == kVa_PLAYER_InitForLevelAfterScript)
                    return slot;
            }
            return 0u;
        }

        uint32_t bonusReadyRow(const uint8_t *rdram)
        {
            if (!levelReady(rdram) || kVa_GAMESTATE_pFSM == 0u)
                return 0u;
            const uint32_t fsm = r32(rdram, kVa_GAMESTATE_pFSM);
            if (!validVa(fsm, 0x20u))
                return 0u;
            if (r32(rdram, fsm + 0x10u) == kFsmCutscene || findEntryScript(rdram) != 0u)
                return 0u;
            return r32(rdram, fsm + 0x0Cu);
        }

        bool bonusCatWaiting(const uint8_t *rdram)
        {
            if (!pal_bonus_waiting_to_start())
                return false;
            const uint32_t row = bonusReadyRow(rdram);
            return row == kFsmGameplay || row == kFsmPause;
        }

        bool bonusManaged(const uint8_t *rdram)
        {
            return g_bonusGroup.level != 0u && rdram && kVa_MAIN_uCurLevel != 0u &&
                   g_bonusGroup.level == r32(rdram, kVa_MAIN_uCurLevel);
        }

        bool readyToExitBonus(const uint8_t *rdram)
        {
            if (!bonusManaged(rdram))
                return false;
            if (kVa_LEVELEXIT_eExitState != 0u && r32(rdram, kVa_LEVELEXIT_eExitState) != 0u)
                return false;
            if (kVa_MAIN_bExitLevel != 0u && r32(rdram, kVa_MAIN_bExitLevel) != 0u)
                return false;
            if (kVa_MAIN_bExitSection != 0u && r32(rdram, kVa_MAIN_bExitSection) != 0u)
                return false;
            g_bonusGroup.closingPause = pal_pause_menu_open();
            return !g_bonusGroup.closingPause;
        }

        void saveBonusCatPose(const uint8_t *rdram)
        {
            if (!rdram || kVa_Player == 0u || kVa_MAIN_uCurLevel == 0u || kVa_LEVEL_nActiveSection == 0u)
                return;
            g_bonusCatHold.level = r32(rdram, kVa_MAIN_uCurLevel);
            g_bonusCatHold.room = r32(rdram, kVa_LEVEL_nActiveSection);
            std::memcpy(g_bonusCatHold.cat, rdram + (kVa_Player & PS2_RAM_MASK), sizeof(g_bonusCatHold.cat));
            std::memcpy(g_bonusCatHold.prev, rdram + ((kVa_Player + 0x40u) & PS2_RAM_MASK), sizeof(g_bonusCatHold.prev));
        }

        void restoreBonusCatPose(uint8_t *rdram)
        {
            if (!g_bonusCatHold.level || !rdram || kVa_Player == 0u || kVa_MAIN_uCurLevel == 0u || kVa_LEVEL_nActiveSection == 0u)
                return;
            if (g_bonusCatHold.level == r32(rdram, kVa_MAIN_uCurLevel) &&
                g_bonusCatHold.room == r32(rdram, kVa_LEVEL_nActiveSection) &&
                levelReady(rdram))
            {
                std::memcpy(rdram + (kVa_Player & PS2_RAM_MASK), g_bonusCatHold.cat, sizeof(g_bonusCatHold.cat));
                std::memcpy(rdram + ((kVa_Player + 0x40u) & PS2_RAM_MASK), g_bonusCatHold.prev, sizeof(g_bonusCatHold.prev));
            }
        }

        bool returnToBonusDoor(bool won)
        {
            if (!g_rdram || !g_runtime || !g_callGuest4 || !readyToExitBonus(g_rdram))
                return false;
            if (kVa_savegamedata != 0u)
            {
                w8(g_rdram, kVa_savegamedata + kSaveReturnOff, static_cast<uint8_t>(g_bonusGroup.parent));
                w8(g_rdram, kVa_savegamedata + kSaveReturnOff + 1u, static_cast<uint8_t>(g_bonusGroup.room));
                w8(g_rdram, kVa_savegamedata + kSaveReturnOff + 2u, static_cast<uint8_t>(g_bonusGroup.marker));
            }
            if (kVa_LVLEXIT_GotRealCrystal != 0u)
                w32(g_rdram, kVa_LVLEXIT_GotRealCrystal, won ? 1u : 0u);
            // Force LVLEXIT_ExitBonusLevel past RETRYBONUS, then restore PlayerWonBonus for ExitControl.
            if (kVa_LVLEXIT_PlayerWonBonus != 0u)
                w32(g_rdram, kVa_LVLEXIT_PlayerWonBonus, 1u);
            if (kVa_LVLEXIT_ExitBonusLevel != 0u)
                g_callGuest4(*g_runtime, kVa_LVLEXIT_ExitBonusLevel, won ? 1u : 0u, 0u, 0u, 0u);
            if (!won && kVa_LVLEXIT_PlayerWonBonus != 0u)
                w32(g_rdram, kVa_LVLEXIT_PlayerWonBonus, 0u);
            return kVa_LEVELEXIT_eExitState != 0u && r32(g_rdram, kVa_LEVELEXIT_eExitState) == 9u;
        }

        // Xbox world_epoch: a bonus retry or team wipe reloads the world, so shared ledgers start fresh.
        uint32_t worldEpoch(uint32_t level)
        {
            const uint32_t bonusRetry = pal_is_bonus_level(level) && pal_bonus_attempt() > 1u ? pal_bonus_attempt() - 1u : 0u;
            return (bonusRetry << 16) ^ pal_team_wipe_count();
        }
        bool g_overlayPauseActive = false;
        uint32_t g_pauseStateVa = 0u;
        uint32_t g_pauseStateFlagsStock = 0u;
    } // namespace

    void stockSyncInit(uint8_t *rdram, PS2Runtime *runtime, StockCallGuest4Fn callGuest4Fn,
                       StockCallGuest7Fn callGuest7Fn,
                       StockCallGuestFloat1Fn callGuestFloat1Fn,
                       StockCallGuestArgsFloatRetFn callGuestArgsFloatRetFn,
                       StockCallBossPhaseOrigFn callBossPhaseOrigFn,
                       StockSwapListsOrigFn callSwapListsOrigFn)
    {
        g_rdram = rdram;
        g_runtime = runtime;
        g_callGuest4 = callGuest4Fn;
        g_callGuest7 = callGuest7Fn;
        g_callGuestFloat1 = callGuestFloat1Fn;
        g_callGuestArgsFloatRet = callGuestArgsFloatRetFn;
        g_callBossPhaseOrig = callBossPhaseOrigFn;
        g_callSwapListsOrig = callSwapListsOrigFn;
        g_overlayPauseActive = false;
        g_pauseStateVa = 0u;
        g_pauseStateFlagsStock = 0u;
    }

    void stockSyncResetSession()
    {
        g_overlayPauseActive = false;
        g_pauseStateVa = 0u;
        g_pauseStateFlagsStock = 0u;
        g_visit = 0u;
        g_level = 0u;
        g_room = 0u;
        g_teamCheckpointSeq = 0u;
        g_localCheckpoint = -1;
        g_pauseStartedMs = 0u;
        g_pauseTotalMs = 0u;
        g_campaignDirty = false;
        g_lastCampaignPollMs = 0u;
        g_lastSlowPollMs = 0u;
        g_lastPosePollMs = 0u;
        g_livePickups.fill({});
        g_replayingBoxOpen = false;
        g_switchRegisteredLevel = 0u;
        g_switchPlacements.fill({});
        g_lateJoinPendingLevel = 0u;
        g_lateJoinPendingRoom = 0u;
        g_lateJoinDirectLevel = 0u;
        g_lateJoinDirectRoom = 0u;
        g_enemyPoseFrameActive = false;
        g_inProjReplay = false;
        g_bonusStockCallingHurt = false;
        g_bonusStartHeld = false;
        g_bonusCatHold = {};
        g_bonusGroup = {};
        g_localPauseOpen = false;
        g_hostPauseVisible = false;
        g_lastPublishedPause = false;
        g_cachedLocPtr = 0u;
        g_cachedLocTable = 0u;
        g_cachedLocIndex = 0u;
        g_houseHostPoseValid = false;
        g_bubbleDrawFrame = {};
        g_carrySeatModels.fill(0u);
        g_houseHasFollowNode = false;
        g_guestAtHostNode = false;
        g_confirmedPortalVisit = 0u;
        g_houseRouting = PAL_HOUSE_NO_DIRECTION;
        g_reportedPortalRoute = 0u;
        g_reportedPortalBlock = false;
        g_lifecycleVisit = 0u;
        g_lifecycleCounts.fill(0u);
        g_campaignReceived = false;
        pal_bonus_stock_clear();
        pal_box_set_epoch(0u);
        pal_switch_set_epoch(0u);
        pal_switch_reset_room_applied();
        pal_campaign_reset();
        pal_enemy_capture_suspend();
        pal_enemy_lifecycle_suspend();
    }

    void stockSyncSetVisit(uint32_t visit, uint32_t level, uint32_t room)
    {
        if (visit != g_visit || level != g_level || room != g_room)
        {
            const bool visitChanged = (visit != g_visit);
            g_visit = visit;
            g_level = level;
            g_room = room;
            if (visitChanged)
            {
                g_teamCheckpointSeq = 0u;
        g_localCheckpoint = -1;
                pal_box_set_epoch(0u);
                pal_switch_set_epoch(0u);
            }
            pal_switch_reset_room_applied();
        }
    }

    uint32_t stockSyncVisit() { return g_visit; }

    void stockSyncOnFrontendFrame(uint8_t *rdram)
    {
        g_rdram = rdram;
        const int role = currentRole();
        if (role == 0)
            return;
        const uint64_t nowMs = pal_monotonic_ms();
        pal_platform_poll(static_cast<unsigned>(role), 0u, 0u, updatePlatformClockMs(nowMs, role, 0u));
        if (role != 2 || !sessionConnected())
            return;
        if (!(!g_campaignReceived || (nowMs - g_lastCampaignPollMs >= 150u)))
            return;
        g_lastCampaignPollMs = nowMs;
        if (pal_campaign_receive())
        {
            g_campaignReceived = true;
            if (g_runtime)
                refreshGuestCampaignViews(rdram, *g_runtime, false);
        }
    }

    void stockSyncPublishCampaignNow(uint8_t *rdram)
    {
        g_rdram = rdram;
        if (currentRole() == 1)
            pal_campaign_publish();
    }

    void stockSyncPullCampaignBeforeLevelLoad(uint8_t *rdram, PS2Runtime &runtime)
    {
        g_rdram = rdram;
        g_runtime = &runtime;
        if (currentRole() == 2 && sessionConnected() && pal_campaign_receive())
        {
            g_campaignReceived = true;
            refreshGuestCampaignViews(rdram, runtime, false);
        }
    }

    bool stockSyncCampaignReady()
    {
        return g_campaignReceived;
    }

    // The state PICKUP_Collect_Restart leaves for a checkpoint: SAVEGAME_SetRestartPoint(point), and the start
    // point takes the collector's camera switch and path tag. Those are known here only in the checkpoint's room;
    // elsewhere the authored values stay.
    // Xbox wipe_level / wipe_marker / wipe_room and the CatSpendLife pass-through of the Down intercept.
    uint32_t g_wipeLevel = 0u, g_wipeMarker = 0u, g_wipeRoom = 0u;
    bool g_teamWipeKill = false;

    static void applyTeamRestartPoint(uint8_t *rdram, uint16_t point, uint32_t room)
    {
        (void)room;
        if (kVa_savegamedata == 0u)
            return;
        w16(rdram, kVa_savegamedata + kSaveRestartPointOff, point);
    }

    // A checkpoint the partner touched: take the restart snapshot now, as touching it here would have, so a team
    // wipe rewinds this game to the moment of the checkpoint (crates, buttons and pickups after it come back).
    static void applyTeamCheckpoint(uint8_t *rdram, PS2Runtime &runtime, uint32_t curLvl)
    {
        PalCheckpoint mark{};
        if (!pal_checkpoint_selected(&mark) || mark.sequence == g_teamCheckpointSeq || mark.level != curLvl ||
            kVa_LEVELEXIT_eExitState == 0u || r32(rdram, kVa_LEVELEXIT_eExitState) != 0u || !levelReady(rdram))
            return;
        g_teamCheckpointSeq = mark.sequence;
        const int key = static_cast<int>((static_cast<uint32_t>(mark.marker) << 8) | mark.room);
        if (key == g_localCheckpoint)
            return; // collected here: PICKUP_Collect_Restart already took the snapshot
        g_localCheckpoint = key;
        applyTeamRestartPoint(rdram, mark.marker, mark.room);
        if (kVa_SAVEGAME_CreateRestartPointSnapshot != 0u)
            g_callGuest4(runtime, kVa_SAVEGAME_CreateRestartPointSnapshot, 0u, 0u, 0u, 0u);
        std::fprintf(stderr, "[CITH-STOCK] team checkpoint level=%u room=%u restart=%u (snapshot)\n", mark.level,
                     mark.room, mark.marker);
    }

    void stockSyncOnWorldStep(uint8_t *rdram, PS2Runtime &runtime)
    {
        g_rdram = rdram;
        g_runtime = &runtime;
        const int role = currentRole();
        if (role == 0)
            return;
        if (g_level >= 3u && g_level < kLevelCount && g_callGuest4)
            applyTeamCheckpoint(rdram, runtime, g_level);
        const uint32_t curLvl = (kVa_MAIN_uCurLevel != 0u) ? r32(rdram, kVa_MAIN_uCurLevel) : 0u;
        if (curLvl >= 3u && curLvl < kLevelCount && kVa_LEVELEXIT_eExitState != 0u &&
            r32(rdram, kVa_LEVELEXIT_eExitState) == 0u)
        {
            uint8_t route = PAL_FINISH_DOOR;
            if (pal_finish_take_pending_exit(&route))
            {
                // Xbox __wrap_sub_0009D210: a door or retreat returns as the stock door does (SCRIPTS_LevelLeave:
                // no extra level, exit 1), a Quinn finish as its cutscene (exit 4). LVLEXIT_LevelExitControl
                // records the finished level itself.
                if (route != PAL_FINISH_CUTSCENE)
                {
                    if (kVa_LVLEXIT_CompletedExtraLevel != 0u)
                        w32(rdram, kVa_LVLEXIT_CompletedExtraLevel, 0u);
                    w32(rdram, kVa_LEVELEXIT_eExitState, 1u);
                }
                else
                {
                    w32(rdram, kVa_LEVELEXIT_eExitState, 4u);
                }
                pal_finish_commit_exit_story(curLvl, r32(rdram, kVa_LEVELEXIT_eExitState));
            }
        }
        pal_bonus_world(static_cast<unsigned>(role), g_visit, curLvl);
        pal_bonus_tick(static_cast<unsigned>(role), levelReady(rdram), pal_monotonic_ms());
    }

    void stockSyncOnMainRender(uint8_t *rdram, PS2Runtime &runtime)
    {
        g_rdram = rdram;
        g_runtime = &runtime;
        const int role = currentRole();
        if (role == 0 || kVa_MAIN_uCurLevel == 0u)
            return;

        const uint32_t curLvl = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        const uint64_t nowMs = pal_monotonic_ms();

        pal_bonus_world(static_cast<unsigned>(role), (curLvl >= 3u && curLvl < kLevelCount) ? g_visit : 0u, curLvl);
        pal_bonus_tick(static_cast<unsigned>(role), levelReady(rdram), nowMs);

        // Xbox pal-session.c game frame: the ledgers rate-limit their own I/O and replay every frame;
        // a guest held by the host's pause skips the boss and world steps.
        const bool hostPaused = pal_host_pause_visible();
        const bool ready = levelReady(rdram) && curRoom < kMaxRooms;
        const bool boss = ready && pal_boss_level(curLvl);
        if (!hostPaused)
            pal_boss_poll(role, curLvl, boss ? g_visit : 0u, nowMs, sessionConnected());
        if (!hostPaused)
            pal_boss_supply_poll(role, ready ? g_visit : 0u, curLvl, nowMs);
        {
            uint32_t dlgAttempt = 0u;
            const uint32_t dlgVisit = computeDialogueVisit(rdram, curLvl, curRoom, dlgAttempt);
            pal_dialogue_poll(role, curLvl, dlgVisit, dlgAttempt, nowMs, sessionConnected());
            if (role == 1)
                pal_dialogue_publish(pal_boss_victory_dialogue_done());
        }
        if (curLvl == kHouseLevel)
        {
            pal_box_poll(0u, curLvl, nowMs);
            pal_key_poll(0u, nowMs);
            pal_switch_poll(0u, curLvl, nowMs);
        }
        else if (curLvl >= 3u && curLvl < kLevelCount)
        {
            // Xbox poll_shared_world: a team wipe or bonus retry starts fresh box and switch journals, so the
            // checkpoint reload shows the stock crates and buttons. Both games count the host's wipes.
            const uint32_t epoch = worldEpoch(curLvl);
            pal_box_set_epoch(epoch);
            pal_switch_set_epoch(epoch);
            pal_box_poll(g_visit, curLvl, nowMs);
            pal_key_poll(g_visit, nowMs);
            pal_switch_poll(g_visit, curLvl, nowMs);
            retryPendingSplineSwitches(rdram);
            pal_finish_poll(g_visit, curLvl, nowMs);
        }

        // Publish / poll fast pose & visual channels at ~25-40ms
        if (nowMs - g_lastPosePollMs >= 25u)
        {
            g_lastPosePollMs = nowMs;
            syncHubPoseWire(rdram, role, curLvl);
            syncPauseWire(rdram, role, curLvl);

            if (curLvl >= 3u && curLvl < kLevelCount && g_visit != 0u)
            {
                captureLocalBubblesForVisual(rdram, curRoom);
                pal_bubble_visual_poll(static_cast<unsigned>(role), g_visit, curLvl, curRoom, nowMs);
            }
        }
        pal_platform_poll(static_cast<unsigned>(role),
                          (curLvl >= 3u && curLvl < kLevelCount) ? g_visit : 0u,
                          curLvl,
                          updatePlatformClockMs(nowMs, role, curLvl));

        // Xbox poll_enemy_events: the enemy ledgers every 50 ms or on a visit/room change, the remote
        // floats every frame; nothing while the host's pause holds this seat.
        {
            static uint32_t enemyVisit = 0u, enemyLevel = 0u, enemyRoom = 0u;
            static uint64_t enemyNextPoll = 0u;
            const uint32_t enemyVisitNow = (ready && curLvl >= 3u && curLvl < kLevelCount) ? g_visit : 0u;
            if (!enemyVisitNow)
            {
                if (enemyVisit)
                {
                    pal_enemy_capture_suspend();
                    pal_enemy_lifecycle_suspend();
                }
                enemyVisit = 0u;
            }
            else if (!hostPaused)
            {
                if (enemyVisitNow != enemyVisit || curLvl != enemyLevel || curRoom != enemyRoom || nowMs >= enemyNextPoll)
                {
                    enemyVisit = enemyVisitNow;
                    enemyLevel = curLvl;
                    enemyRoom = curRoom;
                    enemyNextPoll = nowMs + 50u;
                    pal_enemy_capture_poll(static_cast<unsigned>(role), enemyVisitNow, curLvl, curRoom, nowMs);
                    pal_enemy_lifecycle_set_epoch(worldEpoch(curLvl));
                    pal_enemy_lifecycle_poll(static_cast<unsigned>(role), enemyVisitNow, curLvl, curRoom, nowMs);
                }
                pal_enemy_capture_frame(nowMs);
            }
        }

        // Xbox: Magic, checkpoints, team and Goo machines are polled every frame; each limits its own I/O.
        if (ready && !hostPaused)
        {
            if (curLvl == kHouseLevel || (curLvl >= 3u && curLvl < kLevelCount))
                pal_magic_sync_poll(nowMs);
            if (curLvl >= 3u && curLvl < kLevelCount && g_visit != 0u)
            {
                pal_checkpoint_poll(g_visit, curLvl, nowMs);
                pal_team_poll(g_visit, curLvl, curRoom, nowMs);
                pal_goo_poll(static_cast<unsigned>(role), g_visit, curLvl, curRoom, nowMs);
            }
        }
        else if (!ready)
        {
            // Xbox __wrap_sub_00046070 while the level is not ready: both visual ledgers let go of the room.
            pal_goo_poll(static_cast<unsigned>(role), 0u, 0u, 0u, 0u);
            pal_bubble_visual_poll(static_cast<unsigned>(role), 0u, 0u, 0u, 0u);
        }

        // The campaign files are PS2 House plumbing; they stay on a slow tick.
        if (nowMs - g_lastSlowPollMs >= 80u)
        {
            g_lastSlowPollMs = nowMs;
            if (curLvl == kHouseLevel)
            {
                if (role == 1)
                {
                    pal_campaign_publish();
                }
                else if (role == 2 && sessionConnected())
                {
                    if (pal_campaign_receive())
                    {
                        g_campaignReceived = true;
                        refreshGuestCampaignViews(rdram, runtime, true);
                    }
                }
            }
            if (g_campaignDirty && role == 1)
            {
                g_campaignDirty = false;
                pal_campaign_publish();
            }
        }
    }

    namespace
    {
        uint32_t fsmStateStruct(const uint8_t *rdram, uint32_t row)
        {
            if (!rdram || kVa_GAMESTATE_pFSM == 0u)
                return 0u;
            const uint32_t fsm = r32(rdram, kVa_GAMESTATE_pFSM);
            if (!validVa(fsm, 0x18u) || row >= r32(rdram, fsm + 0x04u))
                return 0u;
            const uint32_t states = r32(rdram, fsm + 0x14u);
            if (!validVa(states + row * 4u, 4u))
                return 0u;
            const uint32_t state = r32(rdram, states + row * 4u);
            return validVa(state, 0x10u) ? state : 0u;
        }

        uint32_t fsmCurrentRow(const uint8_t *rdram)
        {
            if (!rdram || kVa_GAMESTATE_pFSM == 0u)
                return 0xFFFFFFFFu;
            const uint32_t fsm = r32(rdram, kVa_GAMESTATE_pFSM);
            return validVa(fsm, 0x18u) ? r32(rdram, fsm + 0x0Cu) : 0xFFFFFFFFu;
        }

        // GAMESTATE_Build gives the pause row only the menu bit (0x08); world, clock and player bits come
        // from the row it returns to. While a guest's overlay is open, the pause row also carries those bits.
        void applyGuestPauseFlags(uint8_t *rdram, bool overlay)
        {
            const uint32_t pauseState = fsmStateStruct(rdram, kFsmPause);
            if (pauseState != g_pauseStateVa)
            {
                g_pauseStateVa = pauseState;
                g_pauseStateFlagsStock = pauseState ? r32(rdram, pauseState) : 0u;
            }
            if (!pauseState)
                return;
            uint32_t want = g_pauseStateFlagsStock;
            if (overlay)
            {
                uint32_t under = (kVa_PAUSEMENU_ReturnGameState != 0u) ? r32(rdram, kVa_PAUSEMENU_ReturnGameState)
                                                                       : kFsmGameplay;
                const uint32_t underState = (under != kFsmPause) ? fsmStateStruct(rdram, under) : 0u;
                const uint32_t gameplayState = underState ? 0u : fsmStateStruct(rdram, kFsmGameplay);
                if (underState)
                    want |= r32(rdram, underState);
                else if (gameplayState)
                    want |= r32(rdram, gameplayState);
            }
            if (r32(rdram, pauseState) != want)
                w32(rdram, pauseState, want);
        }
    }

    namespace
    {
        // Xbox pal-session.c: while the host is paused the guest keeps running its stock frame (menus,
        // state requests, HUD, audio) with the clock bit cleared on the active rows, like a stock pause.
        struct HostPauseRows
        {
            uint32_t row[5]{};
            uint32_t state[5]{};
            uint32_t flags[5]{};
            unsigned count = 0u;
        } g_hostPauseRows;

        void clearHostPauseRowClock(uint8_t *rdram)
        {
            g_hostPauseRows = {};
            if (!rdram || kVa_GAMESTATE_pFSM == 0u || !pal_host_pause_visible())
                return;
            const uint32_t fsm = r32(rdram, kVa_GAMESTATE_pFSM);
            if (!validVa(fsm, 0x18u))
                return;
            const uint32_t rows[5] = {r32(rdram, fsm + 0x0Cu), r32(rdram, fsm + 0x10u), kFsmGameplay, kFsmCutscene,
                                      kFsmPause};
            for (uint32_t row : rows)
            {
                const uint32_t state = fsmStateStruct(rdram, row);
                bool seen = false;
                for (unsigned i = 0u; i < g_hostPauseRows.count; ++i)
                    seen |= g_hostPauseRows.state[i] == state;
                if (!state || seen)
                    continue;
                const unsigned i = g_hostPauseRows.count++;
                g_hostPauseRows.row[i] = row;
                g_hostPauseRows.state[i] = state;
                g_hostPauseRows.flags[i] = r32(rdram, state);
                w32(rdram, state, g_hostPauseRows.flags[i] & ~1u);
            }
        }

        void restoreHostPauseRowClock(uint8_t *rdram)
        {
            for (unsigned i = 0u; rdram && i < g_hostPauseRows.count; ++i)
            {
                const uint32_t state = g_hostPauseRows.state[i];
                if (fsmStateStruct(rdram, g_hostPauseRows.row[i]) == state)
                    w32(rdram, state, (r32(rdram, state) & ~1u) | (g_hostPauseRows.flags[i] & 1u));
            }
            g_hostPauseRows = {};
        }
    }

    bool stockSyncHostPaused() { return pal_host_pause_visible(); }

    bool stockSyncGuestPauseOverlay(uint8_t *rdram)
    {
        if (currentRole() != 2 || !rdram || kVa_MAIN_uCurLevel == 0u || r32(rdram, kVa_MAIN_uCurLevel) == 0u ||
            !levelReady(rdram) || fsmCurrentRow(rdram) != kFsmPause)
            return false;
        g_overlayPauseActive = true;
        return true;
    }

    bool stockSyncTakeOverlayPauseExit()
    {
        const bool was = g_overlayPauseActive;
        g_overlayPauseActive = false;
        return was;
    }

    // The QA freeze itself lives in the shared object QA (coop/pal-object-qa-core.c), as on Xbox:
    // F12 and the QA tour's freeze/unfreeze both toggle it, cith::objectQaFrame holds UPDATE_Part2.
    bool stockSyncQaEnabled()
    {
        static const bool on = pal_object_qa_enabled();
        return on;
    }

    bool stockSyncLevelReady(const uint8_t *rdram)
    {
        return rdram && levelReady(rdram);
    }

    bool stockSyncTeamGameplay(const uint8_t *rdram)
    {
        return rdram && teamGameplay(rdram);
    }

    // Xbox down_here(): this Cat is Down in the current campaign room.
    bool stockSyncCatHeldDown(const uint8_t *rdram)
    {
        if (!rdram || currentRole() == 0 || kVa_MAIN_uCurLevel == 0u)
            return false;
        const uint32_t lvl = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t room = kVa_LEVEL_nActiveSection != 0u ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        return lvl >= 3u && lvl < kLevelCount && pal_team_hold_cat(lvl, room);
    }

    bool stockSyncDownCatInGameplay(const uint8_t *rdram)
    {
        return stockSyncCatHeldDown(rdram) && teamGameplay(rdram);
    }

    bool stockSyncWorldFrozen(uint8_t * /*rdram*/)
    {
        return pal_host_pause_visible() || pal_boss_wait_retry();
    }

    bool stockSyncCatFrozen(uint8_t * /*rdram*/)
    {
        return pal_pause_cat_frozen();
    }

    bool stockSyncIsGuestAtHostNode(uint8_t *rdram)
    {
        if (currentRole() != 2 || !g_houseHostPoseValid || !g_houseHasFollowNode)
            return false;
        const uint32_t curNode = findCurrentHubNodeIdx(rdram);
        const uint32_t tgtPtr = (kVa_HUB_pTargetNode != 0u) ? r32(rdram, kVa_HUB_pTargetNode) : 0u;
        return curNode == g_houseFollowTargetNode && tgtPtr == 0u;
    }

    bool stockSyncGetHouseHostCat(float outMat[16])
    {
        if (!outMat || currentRole() != 2 || !g_houseHostPoseValid || g_houseHasFollowNode)
            return false;
        std::memcpy(outMat, g_houseHostPose.cat, 64);
        return true;
    }

    // Xbox __wrap_sub_0007C250: stock restarts the placement ordinals when a room is opened.
    void stockSyncBeforeRoomPlaced(uint8_t *rdram)
    {
        g_rdram = rdram;
        g_livePickups.fill({});
    }

    void stockSyncOnRoomPlaced(uint8_t *rdram)
    {
        g_rdram = rdram;
        pal_switch_reset_room_applied();
        pal_bonus_room_loaded();
        if (g_visit == 0u || currentRole() == 0)
            return;
        const uint32_t curLvl = (kVa_MAIN_uCurLevel != 0u) ? r32(rdram, kVa_MAIN_uCurLevel) : 0u;
        if (curLvl >= 3u && curLvl < kLevelCount)
        {
            const uint64_t nowMs = pal_monotonic_ms();
            pal_magic_sync_before_room_sweep();
            pal_key_poll(g_visit, nowMs);
            pal_box_poll(g_visit, curLvl, nowMs);
            pal_switch_poll(g_visit, curLvl, nowMs);
        }
    }

    // Xbox __wrap_sub_000BB7E0: only pickups created by the room's authored placement (directly or as a
    // container's content) carry a shared key; dynamic drops never do.
    void stockSyncOnPickupCreated(uint8_t *rdram, uint32_t actorVa, bool authored, bool boxChild)
    {
        if (!validVa(actorVa, 0x100u) || kVa_MAIN_uCurLevel == 0u)
            return;
        // A reused actor address must not inherit the previous pickup's provenance.
        for (LivePickupEntry &e : g_livePickups)
            if (e.actor == actorVa)
                e.actor = 0u;
        if (!authored && !boxChild)
            return;
        const uint32_t lvl = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t room = (kVa_LEVEL_nActiveSection != 0u) ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        if (!inCampaignPlayableLevel(lvl, room))
            return;
        const uint16_t id = r16(rdram, actorVa + kEntityIdOff);
        const uint32_t subtype = r16(rdram, actorVa + kEntitySubtypeOff);
        const uint32_t idx = (static_cast<uint32_t>(id & 15u) * 512u) + (static_cast<uint32_t>(id) >> 4);
        if (!pal_pickup_shared_subtype(subtype) || (id & 15u) != room || idx >= g_livePickups.size())
            return;
        g_livePickups[idx] = {actorVa, PalMagicKey{static_cast<uint16_t>(lvl), id, subtype}, boxChild};
    }

    PickupCollectBefore stockSyncPickupBeforeCollect(uint8_t *rdram, uint32_t actorVa)
    {
        g_rdram = rdram;
        // Xbox observe(): the key is taken before stock collects, while the actor is still in the live list.
        PickupCollectBefore out{};
        if (currentRole() == 0 || !validVa(actorVa, 0x100u) || !pal_magic_live_actor(actorVa, &out.key))
            return out;
        out.shared = true;
        out.alreadyCredited = pal_magic_stock_has(out.key);
        out.magic = pal_magic_stock_score(out.key.level);
        out.livesTarget = pal_magic_stock_lives();
        return out;
    }

    void stockSyncOnPickupCollected(uint8_t *rdram, const PickupCollectBefore &before)
    {
        // Xbox observe(): journal only when this collect really changed the counter it awards
        // (clapperboards always), never for a copy of a pickup the team already had.
        if (currentRole() == 0 || !before.shared || before.alreadyCredited)
            return;
        const bool clapper = before.key.subtype == PAL_PICKUP_CLAPPER;
        const bool heart = before.key.subtype == PAL_PICKUP_HEART;
        if (!clapper && (heart ? pal_magic_stock_lives() == before.livesTarget
                               : pal_magic_stock_score(before.key.level) == before.magic))
            return;
        pal_magic_sync_local(before.key);
        g_campaignDirty = true;
        (void)rdram;
    }

    void stockSyncOnCheckpointCollected(uint8_t *rdram, uint32_t actorVa)
    {
        if (currentRole() == 0 || !validVa(actorVa, 0x100u) || kVa_MAIN_uCurLevel == 0u)
            return;
        const uint32_t lvl = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t room = (kVa_LEVEL_nActiveSection != 0u) ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        // PICKUP_Collect_Restart passes this to SAVEGAME_SetRestartPoint; Xbox records the same value.
        const uint16_t marker = r16(rdram, actorVa + kRestartActorPointOff);
        if (marker <= 0xFFu)
            pal_checkpoint_record_local(lvl, room, static_cast<uint8_t>(marker));
        g_localCheckpoint = static_cast<int>((static_cast<uint32_t>(marker) << 8) | (room & 0xFFu));
    }

    // Xbox pal-box.c box_id(): a wooden or metal crate/block authored in this room (never a boss supply crate).
    uint16_t sharedBoxId(const uint8_t *rdram, uint32_t box)
    {
        if (!validVa(box, 0x440u) || pal_boss_supply_crate(box))
            return 0u;
        const uint16_t type = r16(rdram, box + kEntityTypeOff), subtype = r16(rdram, box + kEntitySubtypeOff);
        if ((type != kBoxCrate && type != kBoxBlock) || subtype > kBoxMetal || kVa_LEVEL_nActiveSection == 0u)
            return 0u;
        const uint16_t id = r16(rdram, box + kEntityIdOff);
        return id >= 16u && id < 8192u && (id & 15u) == r32(rdram, kVa_LEVEL_nActiveSection) ? id : 0u;
    }

    // Xbox CITH_CollectibleBoxRetire: a stock break (CONTAINER_Open(box, 1), which drops the contents) during
    // gameplay in the current room; the no-drop retire (flag 0x80000 opens with 0) never counts.
    void stockSyncOnContainerOpened(uint8_t *rdram, uint32_t boxVa, uint32_t dropContents)
    {
        if (g_replayingBoxOpen || currentRole() == 0 || dropContents != 1u || !levelReady(rdram))
            return;
        const uint16_t id = sharedBoxId(rdram, boxVa);
        if (!id)
            return;
        pal_magic_stock_sweep_box_children();
        pal_box_record_local(id);
        g_campaignDirty = true;
    }

    bool stockSyncReplayingGooSpawn() { return g_replayingGooSpawn; }

    // Xbox CITH_CatCheckFloatingBubblePickup: no scan while this Cat is frozen or Down, and none while it carries a
    // bubble in a shared room, since stock's scan would replace the carry whichever bubble supplied it.
    bool stockSyncSkipBubblePickupScan(uint8_t *rdram)
    {
        if (!rdram || kVa_MAIN_uCurLevel == 0u)
            return false;
        const uint32_t level = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t room = kVa_LEVEL_nActiveSection != 0u ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        if (pal_pause_cat_frozen() || pal_team_hold_cat(level, room))
            return true;
        return kVa_PLAYERWEAPON_CollectedEnemy != 0u &&
               rF32(rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryTimeOff) > 0.0f && pal_player_sync_enabled() &&
               stockRoom(rdram, level, room);
    }

    // Xbox __wrap_sub_0007B4D0: before the stock box update, a box the team broke is broken the stock way.
    // Wood gets the hit flags CONTAINER_Update itself breaks on; metal ignores them, so it runs its own
    // splash tail: CONTAINER_Open(box, 1), then the live->dead move and both tree removals.
    void stockSyncBeforeContainerUpdate(uint8_t *rdram)
    {
        if (currentRole() == 0 || !g_runtime || !g_callGuest4 || kVa_CONTAINER_pLiveList == 0u ||
            kVa_MAIN_uCurLevel == 0u || !levelReady(rdram) || !pal_box_has_claims(r32(rdram, kVa_MAIN_uCurLevel)))
            return;
        uint32_t box = r32(rdram, kVa_CONTAINER_pLiveList);
        for (unsigned guard = 0u; box != 0u && guard < 256u; ++guard)
        {
            if (!validVa(box, 0x100u))
                return;
            const uint32_t next = r32(rdram, box + kEntityNextOff);
            const uint16_t id = sharedBoxId(rdram, box);
            const uint32_t flags = r32(rdram, box + kEntityFlagsOff);
            if (id && pal_box_is_claimed(id) && (flags & kBoxRetireWithoutDrop) == 0u)
            {
                if (r16(rdram, box + kEntitySubtypeOff) == kBoxWood)
                    w32(rdram, box + kEntityFlagsOff, flags | kBoxStockBreakFlags);
                else
                {
                    g_replayingBoxOpen = true;
                    g_callGuest4(*g_runtime, kVa_CONTAINER_Open, box, 1u, 0u, 0u);
                    retireActorFromLists(rdram, box, kVa_CONTAINER_pLiveList, kVa_CONTAINER_pDeadList);
                    g_replayingBoxOpen = false;
                    pal_magic_stock_sweep_box_children();
                }
            }
            box = next;
        }
    }

    void stockSyncOnKeyCollected(uint8_t * /*rdram*/)
    {
        if (currentRole() != 0)
        {
            pal_key_record_local_change();
            g_campaignDirty = true;
        }
    }

    void stockSyncOnKeyToDoor(uint8_t * /*rdram*/)
    {
        if (currentRole() != 0)
        {
            pal_key_record_local_change();
            g_campaignDirty = true;
        }
    }

    // Xbox CITH_ThingDropKey: the colors a live Thing held before the hit and no longer holds after it.
    uint8_t stockSyncBeforeThingHit(uint8_t *rdram, uint32_t thing)
    {
        if (g_replayingThingHit || currentRole() == 0 || !rdram || kVa_LEVEL_nActiveSection == 0u || !isThing(thing) ||
            r16(rdram, thing + kThingPhaseOff) == kThingDisabled)
            return 0u;
        const uint32_t room = r32(rdram, kVa_LEVEL_nActiveSection);
        return room < kMaxRooms ? thingHeldColors(thing, room) : 0u;
    }

    void stockSyncOnThingHit(uint8_t *rdram, uint32_t thing, uint8_t before)
    {
        if (!before || !rdram || kVa_MAIN_uCurLevel == 0u || kVa_LEVEL_nActiveSection == 0u)
            return;
        const uint32_t room = r32(rdram, kVa_LEVEL_nActiveSection);
        if (room >= kMaxRooms)
            return;
        pal_key_record_thing_drop(r32(rdram, kVa_MAIN_uCurLevel), room,
                                  static_cast<uint8_t>(before & ~thingHeldColors(thing, room)));
    }

    // Xbox CITH_ThingInit wrap: a key the team already has gets its placement bit before THING_Create
    // reads it, so the Thing comes up disabled and the key retired, as when this seat took it.
    void stockSyncBeforeThingCreate(uint8_t *rdram, uint32_t thing)
    {
        if (currentRole() == 0 || !rdram || kVa_MAIN_uCurLevel == 0u || kVa_LEVEL_nActiveSection == 0u ||
            !validVa(thing, kThingChildOff + 4u))
            return;
        const uint32_t level = r32(rdram, kVa_MAIN_uCurLevel), room = r32(rdram, kVa_LEVEL_nActiveSection);
        const uint8_t collected = room < kMaxRooms ? pal_key_collected_colors(level) : 0u;
        if (!collected)
            return;
        for (uint32_t key = r32(rdram, thing + kThingChildOff), n = 0u; key != 0u && n < 16u;
             key = r32(rdram, key + kEntityNextOff), ++n)
        {
            if (!validVa(key, 0x100u))
                break;
            if (pickupKeyColor(key, 0u, 8u, room) & collected)
                markPlacementCollected(level, r16(rdram, key + kEntityIdOff));
        }
    }

    void stockSyncOnSwitchCreated(uint8_t *rdram, uint32_t actorVa, bool authored)
    {
        if (!authored || !rdram || !validVa(actorVa, kSwitchCameraOff + 4u) || kVa_MAIN_uCurLevel == 0u)
            return;
        const uint32_t level = r32(rdram, kVa_MAIN_uCurLevel);
        if (level < 3u || level >= kLevelCount)
            return;
        if (g_switchRegisteredLevel != level)
        {
            g_switchRegisteredLevel = level;
            g_switchPlacements.fill({});
        }
        const uint16_t id = r16(rdram, actorVa + kEntityIdOff);
        const uint32_t idx = switchIndex(id);
        if (idx >= kSwitchCapacity)
            return;
        g_switchPlacements[idx] = {};
        const uint16_t subtype = r16(rdram, actorVa + kEntitySubtypeOff);
        if (r16(rdram, actorVa + kEntityTypeOff) != kSwitchKind || !supportedSwitchSubtype(subtype))
            return;
        const uint32_t children = r32(rdram, actorVa + kSwitchChildrenOff);
        const uint32_t count = r32(rdram, actorVa + kSwitchChildCountOff);
        if (!validVa(children, 4u) || count == 0u || count > kMaxIdsPerRoom)
            return;
        bool platform = false, goonamite = false, spline = true;
        for (uint32_t i = 0u; i < count; ++i)
        {
            const uint32_t child = r32(rdram, children + 4u * i);
            if (!child)
                continue;
            if (!validVa(child, 0x60u))
                return;
            const uint16_t kind = r16(rdram, child + kEntityTypeOff);
            if (kind == kSwitchChildPlatform)
            {
                platform = true;
                spline &= (r16(rdram, child + kEntitySubtypeOff) == 0u &&
                           validVa(child, kSwitchPlatformPathOff + 4u) &&
                           r32(rdram, child + kSwitchPlatformPathOff) != 0u);
            }
            else if (kind == kSwitchChildGoonamite && subtype == kSwitchOneShotContact)
            {
                goonamite = true;
            }
            else
            {
                return;
            }
        }
        if (!platform && !goonamite)
            return;
        g_switchPlacements[idx] = {actorVa, children, count, false, goonamite, platform && spline && !goonamite};
    }

    void stockSyncOnSwitchTriggerList(uint8_t *rdram, uint32_t childrenVa, uint32_t count,
                                      bool isImmediate, bool isCamera, bool isRestore)
    {
        if (!rdram || !childrenVa || !g_switchRegisteredLevel || kVa_SWITCH_Lists == 0u)
            return;
        if (!isRestore && !(levelReady(rdram) && (isImmediate || isCamera)))
            return;
        // Xbox CITH_PlatformSwitchActivate: the delayed camera callback carries the child list, not the switch.
        for (uint32_t listIdx = 0u; listIdx < 8u; ++listIdx)
        {
            uint32_t actor = r32(rdram, kVa_SWITCH_Lists + listIdx * 4u);
            for (unsigned guard = 0u; actor != 0u && guard < 128u; ++guard)
            {
                if (!validVa(actor, kSwitchCameraOff + 4u))
                    break;
                if (SwitchPlacement *p = liveSwitchPlacement(rdram, actor, !isRestore))
                {
                    if (p->children == childrenVa && p->count == count)
                    {
                        observeSwitchPlacement(rdram, *p, true, isRestore);
                        return;
                    }
                }
                actor = r32(rdram, actor + kEntityNextOff);
            }
        }
    }

    void stockSyncOnSwitchTurnOff(uint8_t *rdram, uint32_t switchVa)
    {
        if (!rdram || !levelReady(rdram))
            return;
        if (SwitchPlacement *p = liveSwitchPlacement(rdram, switchVa, true))
            observeSwitchPlacement(rdram, *p, false, false);
    }

    void stockSyncOnSwitchChanged(uint8_t *rdram, uint32_t switchVa, uint16_t value)
    {
        // Legacy fallback: prefer stockSyncOnSwitchTriggerList / stockSyncOnSwitchTurnOff.
        if (pal_switch_is_replaying() || currentRole() == 0 || !levelReady(rdram) || !sharedSwitch(rdram, switchVa))
            return;
        const uint16_t id = r16(rdram, switchVa + kEntityIdOff);
        pal_switch_record_local(id, value != 0u);
    }

    void stockSyncLateJoinArm(uint32_t level, uint32_t room)
    {
        g_lateJoinPendingLevel = level;
        g_lateJoinPendingRoom = room < kRoomCatalogLimit ? room : 0u;
    }

    void stockSyncLateJoinDirectArm(uint32_t level, uint32_t room)
    {
        g_lateJoinDirectLevel = level;
        g_lateJoinDirectRoom = (level != kHouseLevel && room < kRoomCatalogLimit) ? room : 0u;
    }

    void stockSyncOnLoadCatalogPost(uint8_t *rdram, PS2Runtime &runtime)
    {
        if (!rdram || kVa_MAIN_uCurLevel == 0u || kVa_LEVELEXIT_eExitState == 0u)
            return;
        const uint32_t curLvl = r32(rdram, kVa_MAIN_uCurLevel);
        if (curLvl == kHouseLevel && currentRole() == 2 && sessionConnected() && pal_campaign_receive())
        {
            g_campaignReceived = true;
            refreshGuestCampaignViews(rdram, runtime, true);
        }
        if (g_lateJoinDirectLevel == 0u || r32(rdram, kVa_LEVELEXIT_eExitState) != 5u)
            return;
        const uint32_t level = g_lateJoinDirectLevel, room = g_lateJoinDirectRoom;
        g_lateJoinDirectLevel = g_lateJoinDirectRoom = 0u;
        if (room != 0u && curLvl == level && hasRoomEntry(rdram, room))
        {
            if (kVa_LEVEL_nActiveSection != 0u)
                w32(rdram, kVa_LEVEL_nActiveSection, room);
            if (kVa_LVLEXIT_nRequestedLevelSection != 0u)
                w32(rdram, kVa_LVLEXIT_nRequestedLevelSection, room);
            if (kVa_SAVEGAME_pStartPoint != 0u)
                w32(rdram, kVa_SAVEGAME_pStartPoint, kRoomEntryMarker);
            std::fprintf(stderr, "[CITH Co-op] late join PAL level=%u stock room=%u marker=%u\n",
                         level, room, static_cast<unsigned>(kRoomEntryMarker));
        }
    }

    void stockSyncOnLoadRoomPre(uint8_t *rdram)
    {
        if (!rdram || g_lateJoinPendingRoom == 0u || kVa_LEVELEXIT_eExitState == 0u ||
            r32(rdram, kVa_LEVELEXIT_eExitState) != 3u /* HOUSE_PORTAL_EXIT */)
            return;
        const uint32_t level = g_lateJoinPendingLevel, room = g_lateJoinPendingRoom;
        g_lateJoinPendingLevel = g_lateJoinPendingRoom = 0u;
        if (kVa_MAIN_uCurLevel != 0u && r32(rdram, kVa_MAIN_uCurLevel) == level && hasRoomEntry(rdram, room))
        {
            if (kVa_LVLEXIT_nRequestedLevelSection != 0u)
                w32(rdram, kVa_LVLEXIT_nRequestedLevelSection, room);
            if (kVa_SAVEGAME_pStartPoint != 0u)
                w32(rdram, kVa_SAVEGAME_pStartPoint, kRoomEntryMarker);
            std::fprintf(stderr, "[CITH Co-op] late join PAL level=%u stock room=%u marker=%u\n",
                         level, room, static_cast<unsigned>(kRoomEntryMarker));
        }
    }

    void stockSyncOnPlatformCreated(uint8_t *rdram, uint32_t actorVa, bool authored, bool directAuthored,
                                    uint32_t rowVa, uint32_t firstRowVa)
    {
        g_rdram = rdram;
        pal_platform_on_create(actorVa, authored, directAuthored, rowVa, firstRowVa);
    }

    void stockSyncOnPlatformFramePre(uint8_t *rdram)
    {
        g_rdram = rdram;
        pal_platform_on_frame_pre();
    }

    void stockSyncOnPlatformFramePost(uint8_t *rdram)
    {
        g_rdram = rdram;
        pal_platform_on_frame_post();
    }

    void stockSyncOnPlatformRotatePre(uint8_t *rdram, uint32_t actorVa, PalPlatformRotateState *st)
    {
        g_rdram = rdram;
        pal_platform_rotate_pre(actorVa, st);
    }

    void stockSyncOnPlatformRotatePost(uint8_t *rdram, const PalPlatformRotateState *st)
    {
        g_rdram = rdram;
        pal_platform_rotate_post(st);
    }

    void stockSyncOnPlatformCrumblePre(uint8_t *rdram, uint32_t actorVa, PalPlatformCrumbleState *st)
    {
        g_rdram = rdram;
        pal_platform_crumble_pre(actorVa, st);
    }

    void stockSyncOnPlatformCrumblePost(uint8_t *rdram, const PalPlatformCrumbleState *st)
    {
        g_rdram = rdram;
        pal_platform_crumble_post(st);
    }

    void stockSyncOnPlatformRiderPre(uint8_t *rdram, uint32_t actorVa, PalPlatformRiderState *st)
    {
        g_rdram = rdram;
        pal_platform_rider_pre(actorVa, st);
    }

    void stockSyncOnPlatformRiderPost(uint8_t *rdram, const PalPlatformRiderState *st)
    {
        g_rdram = rdram;
        pal_platform_rider_post(st);
    }

    bool stockSyncShouldSkipPlatformRiderSteer(uint8_t *rdram, uint32_t actorVa)
    {
        g_rdram = rdram;
        return pal_platform_rider_steer_skip(actorVa);
    }

    bool stockSyncOnPlatformSplinePre(uint8_t *rdram, uint32_t actorVa, uint32_t ctrlVa, float dt, bool emitter,
                                      PalPlatformSplineState *st, float *appliedOut)
    {
        g_rdram = rdram;
        return pal_platform_spline_pre(actorVa, ctrlVa, dt, emitter, st, appliedOut);
    }

    void stockSyncOnPlatformSplinePost(uint8_t *rdram, const PalPlatformSplineState *st)
    {
        g_rdram = rdram;
        pal_platform_spline_post(st);
    }

    void stockSyncOnHazardCreated(uint8_t *rdram, unsigned kind, uint32_t actorVa, bool authored,
                                  uint32_t recordVa, uint32_t firstVa, unsigned placementId)
    {
        g_rdram = rdram;
        pal_hazard_on_create(kind, actorVa, authored, recordVa, firstVa, placementId);
    }

    bool stockSyncOnHazardStepPre(uint8_t *rdram, unsigned kind, uint32_t actorVa, uint32_t timelineVa,
                                  float dt, uint32_t skipEvents, PalHazardStepState *st, float *appliedOut)
    {
        g_rdram = rdram;
        return pal_hazard_step_pre(kind, actorVa, timelineVa, dt, skipEvents, st, appliedOut);
    }

    void stockSyncOnHazardStepPost(uint8_t *rdram, const PalHazardStepState *st)
    {
        g_rdram = rdram;
        pal_hazard_step_post(st);
    }

    void stockSyncOnEntitySwapLists(uint8_t *rdram, uint32_t callerPc, uint32_t actorVa,
                                    uint32_t fromListVa, uint32_t toListVa, uint32_t result,
                                    bool fromPickupCollect, uint32_t lifecycleSite)
    {
        g_rdram = rdram;
        if (currentRole() == 0)
            return;
        pal_enemy_lifecycle_stock_moved(lifecycleSite, 0u, actorVa, fromListVa, toListVa, result);
        pal_enemy_capture_moved(callerPc, actorVa, fromListVa, toListVa, result);
        if (result == 0u && actorVa != 0u && toListVa != 0u && validVa(toListVa) && r32(rdram, toListVa) == actorVa)
            pal_boss_supply_moved(fromPickupCollect ? 1u : 0u, actorVa, fromListVa, toListVa);
    }

    void stockSyncOnEnemyCaptured(uint8_t * /*rdram*/, uint32_t actorVa, bool looseGoo)
    {
        if (currentRole() != 0 && actorVa != 0u)
            pal_enemy_capture_local_captured(actorVa, looseGoo);
    }

    bool stockSyncIsEntityRemoteHeld(uint8_t *rdram, uint32_t actorVa)
    {
        if (!g_remoteHoldsOriginal || !validVa(actorVa, 0x100u) || kVa_MAIN_uCurLevel == 0u)
            return false;
        const uint16_t curLvl = static_cast<uint16_t>(r32(rdram, kVa_MAIN_uCurLevel));
        PalEnemyIdentity id{};
        const uint16_t loose = pal_loose_goo_id(actorVa);
        if (loose != 0u)
        {
            id = {loose, static_cast<uint16_t>(loose & 15u), PAL_CAPTURE_LOOSE_GOO, 0u};
            return g_remoteHoldsOriginal(curLvl, id);
        }
        if (pal_enemy_authored_combat(actorVa, &id))
            return g_remoteHoldsOriginal(curLvl, id);
        return false;
    }

    void stockSyncOnGooDispenserDeposit(uint8_t *rdram, uint32_t objVa, uint32_t /*proxyVa*/, uint32_t mode, bool wasIdle)
    {
        // Xbox __wrap_sub_000B4730: a Goo machine (interactive kind 11, subtype 31) that owns this state.
        if (currentRole() == 0 || !wasIdle || mode != 0u || !validVa(objVa, 0x200u) || !levelReady(rdram) ||
            r16(rdram, objVa + kEntityTypeOff) != kGooInteractiveKind ||
            r16(rdram, objVa + kEntitySubtypeOff) != kGooMachineSubtype)
            return;
        const uint16_t id = r16(rdram, objVa + kEntityIdOff);
        if (id != 0u && pal_goo_stock_source(r32(rdram, objVa + kGooMachineStateOff)) == id)
            pal_goo_deposited(id);
    }

    void stockSyncOnGooDispenserOutput(uint8_t *rdram, uint32_t machineStateVa, uint32_t slotVa)
    {
        if (currentRole() == 0 || slotVa == 0u || machineStateVa == 0u || !levelReady(rdram))
            return;
        const uint16_t id = pal_goo_stock_source(machineStateVa);
        if (id != 0u)
            pal_goo_dispensed(id, slotVa);
    }

    void stockSyncOnPickupSlotCollected(uint8_t *rdram, uint32_t slotVa)
    {
        if (currentRole() == 0 || !rdram || !validVa(slotVa, kFloatPoolStride) || kVa_PLAYERWEAPON_CollectedEnemy == 0u)
            return;
        if (!(rF32(rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryTimeOff) > 0.0f))
            return;
        const uint32_t state = r32(rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryOriginalOff);
        const uint16_t machine = state ? pal_goo_stock_source(state) : 0u;
        if (machine != 0u)
            pal_goo_picked(machine, slotVa);
    }

    bool stockSyncCanLaunchCarried(uint8_t *rdram)
    {
        if (currentRole() == 0 || !rdram || kVa_PLAYERWEAPON_CollectedEnemy == 0u)
            return true;
        if (!(rF32(rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryTimeOff) > 0.0f))
            return true;
        if (!pal_goo_can_launch())
            return false;
        const uint32_t actor = r32(rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryOriginalOff);
        if (!g_canLaunchPayload || actor == 0u || kVa_MAIN_uCurLevel == 0u)
            return true;
        const uint16_t curLvl = static_cast<uint16_t>(r32(rdram, kVa_MAIN_uCurLevel));
        PalEnemyIdentity id{};
        const uint16_t loose = pal_loose_goo_id(actor);
        if (loose != 0u)
        {
            id = {loose, static_cast<uint16_t>(loose & 15u), PAL_CAPTURE_LOOSE_GOO, 0u};
            return g_canLaunchPayload(curLvl, id);
        }
        if (pal_enemy_authored_combat(actor, &id))
            return g_canLaunchPayload(curLvl, id);
        return true;
    }

    void stockSyncOnWeaponFired(uint8_t * /*rdram*/)
    {
        if (currentRole() != 0)
            pal_team_attack();
    }

    bool stockSyncInterceptCatHurt(uint8_t *rdram)
    {
        if (currentRole() == 0)
            return false;
        const uint32_t curLvl = (kVa_MAIN_uCurLevel != 0u) ? r32(rdram, kVa_MAIN_uCurLevel) : 0u;
        const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        if (pal_team_hold_cat(curLvl, curRoom) || pal_pause_cat_frozen() || pal_host_pause_visible())
            return true;
        return false;
    }

    bool stockSyncInterceptCatKill(uint8_t *rdram)
    {
        if (currentRole() == 0 || kVa_MAIN_uCurLevel == 0u || kVa_Player == 0u || g_teamWipeKill)
            return false;
        const uint32_t curLvl = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        if (curLvl < 3u || curLvl >= kLevelCount)
            return false;

        // Xbox go_down: a held Cat stays down; otherwise only in gameplay and before the stock death starts.
        if (pal_team_hold_cat(curLvl, curRoom))
            return true;
        if (!teamGameplay(rdram))
            return false;
        float pos[3]{};
        std::memcpy(pos, rdram + ((kVa_Player + kPlayerPosOff) & PS2_RAM_MASK), sizeof(pos));
        if (pal_team_down(curLvl, curRoom, pos))
        {
            pal_bubble_stock_pop_carry();
            return true;
        }
        return false;
    }

    // ---- Rescue bubble: revive input, fall-death gate and rail float (1:1 with coop/pal-team-stock.c) ----
    namespace
    {
        // Player layout shared with the Xbox build (CAT_MATRIX-relative offsets in pal-team-stock.c).
        constexpr uint32_t kPlayerPrevPosOff = 0x40u;     // CAT_PREVIOUS
        constexpr uint32_t kPlayerRailCursorOff = 0x1D0u; // RAIL_CURSOR: {point A*, point B*, ..., +0x18 fraction}
        constexpr uint32_t kPlayerRailPathOff = 0x1E0u;   // RAIL_PATH
        constexpr uint32_t kRailFractionOff = 0x18u;
        constexpr uint32_t kRailStepYOff = 0x20u;
        constexpr uint32_t kRailStartYOff = 0x24u;
        constexpr uint32_t kRailPathKindOff = 0x2u;
        constexpr uint8_t kFallRail = 0xFFu;               // pit rail: any drop below it is fatal
        constexpr float kDeathDropHeight = 2000.0f;        // DYNAM_PollDeathHeight 0x44FA0000

        // PAD_Data + 0x90 is byte-swapped active-HIGH: Square=fire, Circle=stomp, Triangle=shield.
        constexpr uint32_t kPadSquare = 0x0080u, kPadCircle = 0x0020u, kPadTriangle = 0x0010u;
        constexpr uint32_t kReviveButtons = kPadSquare | kPadCircle | kPadTriangle;

        // Xbox float_cat tuning (coop/pal-team-stock.c).
        constexpr float kFloatLift = 450.0f;        // hover above the seed height
        constexpr float kFloatRiseSpeed = 1400.0f;  // unsteered drift per second
        constexpr float kFloatRailSpeed = 14000.0f; // along-rail steering per second at full stick
        constexpr float kFloatClimbSpeed = 8000.0f; // up/down steering per second at full stick

        // Cat model animation (Player + 0x100 == Xbox CAT_MODEL); same action/clip tables.
        constexpr uint32_t kPlayerRailPointOff = 0x200u; // RAIL_POINT, written by HULLCOL each frame
        constexpr uint32_t kFloatAction = 0x12u;         // DYNAMBUBBLE_PollState float action
        constexpr uint32_t kTraversalClipIn = 35u, kTraversalClipOut = 37u;

        // Player path data (PLAYERPATH_pData == Xbox PCM): +4 path count, +0x20 path pointers;
        // a path is {u16 point count, u8 kind, .., +4 points of 16 bytes}.
        constexpr uint32_t kPcmPathCountOff = 0x4u, kPcmPathsOff = 0x20u;
        constexpr uint32_t kPathPointsOff = 0x4u, kPathPointSize = 0x10u;
        constexpr uint32_t kRailIdOff = 0x2Cu;                 // cursor path index (PLAYERPATH_SetupInformation)

        constexpr float kFreeSnapRadius = 1500.0f; // free flight: XZ reach that catches a rail
        constexpr float kFreeFlightLimit = 4000.0f; // clamp XZ displacement from departure rail end
        struct DownFloat
        {
            bool active = false;
            bool free = false;                     // past a rail end: flying straight on, off-rail
            float freeX = 0.0f, freeZ = 0.0f;      // free flight position (XZ)
            float freeOriginX = 0.0f, freeOriginZ = 0.0f;
            float axisX = 0.0f, axisZ = 0.0f;      // rail direction (increasing nodes) at the end left
            uint32_t level = 0u, room = 0u;
            float height = 0.0f, hover = 0.0f;
            float lateralX = 0.0f, lateralZ = 0.0f;
        };
        DownFloat g_downFloat{};

        bool localDownLevel(const uint8_t *rdram, uint32_t &lvl, uint32_t &room)
        {
            if (currentRole() == 0 || !rdram || kVa_MAIN_uCurLevel == 0u || kVa_Player == 0u)
                return false;
            lvl = r32(rdram, kVa_MAIN_uCurLevel);
            room = (kVa_LEVEL_nActiveSection != 0u) ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
            return lvl >= 3u && lvl < kLevelCount;
        }

        bool readRailPoint(const uint8_t *rdram, float out[3])
        {
            // PLAYERPATH_GetPosition: lerp between the cursor's two path points.
            if (r32(rdram, kVa_Player + kPlayerRailPathOff) == 0u)
                return false;
            const uint32_t cursor = kVa_Player + kPlayerRailCursorOff;
            const uint32_t a = r32(rdram, cursor), b = r32(rdram, cursor + 4u);
            if (!validVa(a, 12u) || !validVa(b, 12u))
                return false;
            const float t = rF32(rdram, cursor + kRailFractionOff);
            if (!std::isfinite(t))
                return false;
            for (unsigned i = 0u; i < 3u; ++i)
            {
                const float pa = rF32(rdram, a + i * 4u), pb = rF32(rdram, b + i * 4u);
                out[i] = pa + t * (pb - pa);
                if (!std::isfinite(out[i]))
                    return false;
            }
            return true;
        }

        float stickAxis(const uint8_t *rdram, uint32_t off)
        {
            if (kVa_PAD_Data == 0u)
                return 0.0f;
            const float v = (static_cast<float>(rdram[(kVa_PAD_Data + off) & PS2_RAM_MASK]) - 128.0f) / 127.0f;
            return std::fabs(v) < 0.25f ? 0.0f : std::clamp(v, -1.0f, 1.0f);
        }

        // +1 when advancing the rail cursor moves the Cat toward screen right.
        float railScreenSign(const uint8_t *rdram)
        {
            const uint32_t cursor = kVa_Player + kPlayerRailCursorOff;
            const uint32_t a = r32(rdram, cursor), b = r32(rdram, cursor + 4u);
            if (!validVa(a, 12u) || !validVa(b, 12u) || kVa_CAMERA_Camera == 0u)
                return 1.0f;
            const float dx = rF32(rdram, b) - rF32(rdram, a);
            const float dz = rF32(rdram, b + 8u) - rF32(rdram, a + 8u);
            const float rightX = rF32(rdram, kVa_CAMERA_Camera), rightZ = rF32(rdram, kVa_CAMERA_Camera + 8u);
            return (dx * rightX + dz * rightZ) < 0.0f ? -1.0f : 1.0f;
        }
    }

    void stockSyncPollRevivePad(uint8_t *rdram)
    {
        // Xbox __wrap_sub_0007E810, 1:1: in the Cat update of a live Cat with unlocked input, a new
        // stomp/fire/shield press (Square, Circle, Triangle) rescues. Uses the game's own pad edge
        // (PAD_Data vs PAD_LastData, as PAD_CheckButtonState), so a press the Cat reacts to counts.
        if (!rdram || currentRole() == 0 || kVa_PAD_Data == 0u || kVa_PAD_LastData == 0u)
            return;
        const uint32_t held = r32(rdram, kVa_PAD_Data + 0x90u) & 0xFFFFu;
        const uint32_t pressed = held & ~r32(rdram, kVa_PAD_LastData + 0x90u);
        if ((pressed & kReviveButtons) == 0u)
            return;
        const bool locked = kVa_DYNAM_bIgnorePad != 0u && r32(rdram, kVa_DYNAM_bIgnorePad) != 0u;
        const bool spectating = pal_bonus_spectating(), frozen = pal_pause_cat_frozen();
        stockSyncFloatTrace("revive press 0x%04X locked=%d spectating=%d frozen=%d%s", pressed & kReviveButtons,
                            locked ? 1 : 0, spectating ? 1 : 0, frozen ? 1 : 0,
                            locked || spectating || frozen ? "" : " -> pal_team_attack");
        if (!locked && !spectating && !frozen)
            pal_team_attack();
    }

    int stockSyncPollFallDeath(uint8_t *rdram)
    {
        // Host twin of DYNAM_PollDeathHeight. Stock switches the Cat FSM into the falling-death
        // state (12) inline and only then calls PLAYER_KillPlayer, so the Down must be taken here,
        // before that switch (Xbox refuses CatRequestAction(12) at FALL_ACTION_RETURN instead).
        uint32_t lvl = 0u, room = 0u;
        if (!localDownLevel(rdram, lvl, room))
            return -1;
        if (pal_team_hold_cat(lvl, room))
            return 0; // The rescue float owns the height while Down.
        if (!pal_team_would_down(lvl, room))
            return -1;
        const uint32_t path = r32(rdram, kVa_Player + kPlayerRailPathOff);
        float rail[3]{};
        if (!validVa(path, 4u) || !readRailPoint(rdram, rail))
            return -1;
        const float catY = rF32(rdram, kVa_Player + kPlayerPosOff + 4u);
        if (rail[1] < catY)
            return 0;
        if (r8(rdram, path + kRailPathKindOff) != kFallRail && rail[1] - catY < kDeathDropHeight)
            return 0;
        return stockSyncInterceptCatKill(rdram) ? 1 : -1;
    }

    namespace
    {
        uint32_t catAnimClip(const uint8_t *rdram)
        {
            return r16(rdram, kVa_Player + kPlayerAnimOff + 8u);
        }

        bool catHasClip(const uint8_t *rdram, uint32_t clip)
        {
            // ANIM_RequestAction's table: anim+4 -> model, model+8 -> {.., +6 clip count}.
            const uint32_t model = r32(rdram, kVa_Player + kPlayerAnimOff + 4u);
            if (!validVa(model, 12u))
                return false;
            const uint32_t table = r32(rdram, model + 8u);
            return validVa(table, 8u) && clip < r16(rdram, table + 6u);
        }

        // Xbox set_cat_clip: queue the clip, then switch to it now.
        void setCatClip(PS2Runtime &runtime, uint32_t clip)
        {
            if (!g_callGuest4 || kVa_ANIM_QueueNextAnim == 0u || kVa_ANIM_ChangeAnimNow == 0u)
                return;
            const uint32_t anim = kVa_Player + kPlayerAnimOff;
            g_callGuest4(runtime, kVa_ANIM_QueueNextAnim, anim, clip, 0u, 0u);
            g_callGuest4(runtime, kVa_ANIM_ChangeAnimNow, anim, 0u, 0u, 0u);
        }

        // Xbox release_float_pose: drop the bubble clip so the revived Cat is not stuck in it.
        void releaseFloatPose(uint8_t *rdram)
        {
            if (g_downFloat.active && g_runtime && rdram)
            {
                const uint32_t clip = catAnimClip(rdram);
                if (clip >= kTraversalClipIn && clip <= kTraversalClipOut)
                    setCatClip(*g_runtime, 0u);
            }
            g_downFloat.active = false;
            g_downFloat.free = false;
        }

        inline float square(float x) { return x * x; }

        float fractionXz(const float point[3], const float a[3], const float b[3], float lengthSq)
        {
            const float dot = (point[0] - a[0]) * (b[0] - a[0]) + (point[2] - a[2]) * (b[2] - a[2]);
            return std::max(0.0f, std::min(1.0f, dot / lengthSq));
        }

        void readPoint(const uint8_t *rdram, uint32_t va, float out[3])
        {
            std::memcpy(out, rdram + (va & PS2_RAM_MASK), 3u * sizeof(float));
        }

        uint32_t pathData(const uint8_t *rdram, uint32_t &count)
        {
            count = 0u;
            if (kVa_PLAYERPATH_pData == 0u)
                return 0u;
            const uint32_t pcm = r32(rdram, kVa_PLAYERPATH_pData);
            if (!validVa(pcm, kPcmPathsOff + 4u))
                return 0u;
            count = std::min<uint32_t>(r32(rdram, pcm + kPcmPathCountOff), 256u);
            return pcm;
        }

        uint32_t pathAt(const uint8_t *rdram, uint32_t pcm, unsigned i)
        {
            const uint32_t path = r32(rdram, pcm + kPcmPathsOff + i * 4u);
            return validVa(path, kPathPointsOff) ? path : 0u;
        }

        // Xbox sub_000CBFA0 (+ fraction/height writes): bind the cursor to path `index`, node `node`.
        bool bindRail(PS2Runtime &runtime, uint8_t *rdram, unsigned index, unsigned node, float fraction, float startY)
        {
            if (!g_callGuest4 || kVa_PLAYERPATH_SetupInformation == 0u)
                return false;
            const uint32_t cursor = kVa_Player + kPlayerRailCursorOff;
            g_callGuest4(runtime, kVa_PLAYERPATH_SetupInformation, cursor, index, node, 0u);
            wF32(rdram, cursor + kRailFractionOff, fraction);
            w32(rdram, cursor + kRailStepYOff, 0u);
            wF32(rdram, cursor + kRailStartYOff, startY);
            return true;
        }

        // Xbox sweep_visibility, 1:1: the stock switch collision finds nothing for the floating Cat,
        // so ray-test the active section's collision mesh for visibility region gates (tags <= 255)
        // between `from` and `to`, and enter the region of the last gate crossed. Same mesh layout
        // as Xbox: LEVEL_Level[section] -> +0x34 triangles (0x14 each), +0x38 vertices, +0x3C
        // normals, +0x4C u16 triangle count; triangle +0/+2/+4 vertex, +0xC normal, +0xE tag.
        bool sweepVisibility(uint8_t *rdram, uint32_t room, const float from[3], const float to[3], bool alongRail)
        {
            const float delta[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
            if (delta[0] == 0.0f && delta[1] == 0.0f && delta[2] == 0.0f)
                return false;
            if (kVa_LEVEL_Level == 0u || kVa_LEVEL_PathTag == 0u || room >= 64u)
                return false;
            const uint32_t mesh = r32(rdram, kVa_LEVEL_Level + room * 0x40u);
            if (!validVa(mesh, 0x50u))
                return false;
            const uint32_t triangles = r32(rdram, mesh + 0x34u);
            const uint32_t vertices = r32(rdram, mesh + 0x38u);
            const uint32_t normals = r32(rdram, mesh + 0x3Cu);
            const unsigned count = r16(rdram, mesh + 0x4Cu);
            if (!validVa(triangles, count * 0x14u) || !validVa(vertices, 16u) || !validVa(normals, 16u))
                return false;
            auto dot3 = [](const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
            auto cross3 = [](float out[3], const float a[3], const float b[3])
            {
                out[0] = a[1] * b[2] - a[2] * b[1];
                out[1] = a[2] * b[0] - a[0] * b[2];
                out[2] = a[0] * b[1] - a[1] * b[0];
            };
            float last = -1.0f;
            uint32_t region = r32(rdram, kVa_LEVEL_PathTag);
            for (unsigned i = 0u; i < count; ++i)
            {
                const uint32_t tri = triangles + i * 0x14u;
                const unsigned tag = r16(rdram, tri + 0xEu);
                // Stock tags above 255 are gameplay triggers, not visibility regions.
                if (tag > 255u)
                    continue;
                float n[3];
                readPoint(rdram, normals + r16(rdram, tri + 0xCu) * 16u, n);
                if (dot3(delta, n) >= 0.0f || (alongRail && std::fabs(n[1]) > 0.1f))
                    continue;
                float a[3], b[3], c[3];
                readPoint(rdram, vertices + r16(rdram, tri) * 16u, a);
                readPoint(rdram, vertices + r16(rdram, tri + 2u) * 16u, b);
                readPoint(rdram, vertices + r16(rdram, tri + 4u) * 16u, c);
                for (unsigned axis = 0u; axis < 3u; ++axis)
                {
                    b[axis] -= a[axis];
                    c[axis] -= a[axis];
                    a[axis] = from[axis] - a[axis];
                }
                float pv[3], qv[3];
                cross3(pv, delta, c);
                const float det = dot3(b, pv);
                if (std::fabs(det) < 1.0f)
                    continue;
                const float u = dot3(a, pv) / det;
                if (!(u >= 0.0f && u <= 1.0f))
                    continue;
                cross3(qv, a, b);
                const float v = dot3(delta, qv) / det;
                if (!(v >= 0.0f && u + v <= 1.0f))
                    continue;
                const float t = dot3(c, qv) / det;
                if (!(t > last && t >= 0.0f && t <= 1.0f))
                    continue;
                last = t;
                region = tag;
            }
            if (last < 0.0f)
                return false;
            const uint32_t before = r32(rdram, kVa_LEVEL_PathTag);
            if (region != before)
                stockSyncFloatTrace("float gate: path tag %u -> %u%s", before, region, alongRail ? " (along rail)" : "");
            w32(rdram, kVa_LEVEL_PathTag, region); // == LEVEL_SetPathTag
            return true;
        }

        // Xbox bind_crossed_rail: steering up/down through another authored rail snaps onto it.
        bool bindCrossedRail(PS2Runtime &runtime, uint8_t *rdram, const float from[3], const float to[3])
        {
            uint32_t count = 0u;
            const uint32_t pcm = pathData(rdram, count);
            if (!pcm)
                return false;
            const uint32_t cursor = kVa_Player + kPlayerRailCursorOff;
            const unsigned current = r32(rdram, cursor + kRailIdOff);
            if (current >= count || r32(rdram, pcm + kPcmPathsOff + current * 4u) != r32(rdram, kVa_Player + kPlayerRailPathOff))
                return false;

            unsigned best = count, bestNode = 0u;
            float bestFraction = 0.0f, bestTime = 1.0f;
            // Clock's stacked author rails pass 4361 units apart in XZ. Require a real height crossing too.
            const float radiusSq = square(4500.0f);
            float bestDistance = radiusSq;
            for (unsigned i = 0u; i < count; ++i)
            {
                if (i == current)
                    continue;
                const uint32_t path = pathAt(rdram, pcm, i);
                if (!path || r8(rdram, path + kRailPathKindOff) == kFallRail)
                    continue;
                const unsigned points = r16(rdram, path);
                for (unsigned j = 0u; j + 1u < points; ++j)
                {
                    float a[3], b[3];
                    readPoint(rdram, path + kPathPointsOff + j * kPathPointSize, a);
                    readPoint(rdram, path + kPathPointsOff + (j + 1u) * kPathPointSize, b);
                    const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
                    const float lengthSq = dx * dx + dz * dz;
                    if (!(lengthSq > 1.0f))
                        continue; // A vertical segment cannot guide the Cat sideways.
                    const float atStart = fractionXz(from, a, b, lengthSq);
                    const float atEnd = fractionXz(to, a, b, lengthSq);
                    const float before = from[1] - (a[1] + dy * atStart);
                    const float after = to[1] - (a[1] + dy * atEnd);
                    if (!((before < -0.01f && after >= 0.0f) || (before > 0.01f && after <= 0.0f)))
                        continue;
                    const float time = before / (before - after);
                    const float x = from[0] + (to[0] - from[0]) * time;
                    const float z = from[2] + (to[2] - from[2]) * time;
                    const float hit[3] = {x, 0.0f, z};
                    const float contact = fractionXz(hit, a, b, lengthSq);
                    const float distance = square(x - a[0] - dx * contact) + square(z - a[2] - dz * contact);
                    if (!(distance <= radiusSq) || time > bestTime || (time == bestTime && distance >= bestDistance))
                        continue;
                    best = i;
                    bestNode = j;
                    bestFraction = contact;
                    bestTime = time;
                    bestDistance = distance;
                }
            }
            return best != count && bindRail(runtime, rdram, best, bestNode, bestFraction, to[1]);
        }

        // Free flight snap: the nearest authored rail within reach in XZ catches a Cat flying past
        // a rail end. A rail end is skipped while flying away from it (that is the end just left).
        bool snapFreeRail(PS2Runtime &runtime, uint8_t *rdram, const float at[3], float motionX, float motionZ)
        {
            uint32_t count = 0u;
            const uint32_t pcm = pathData(rdram, count);
            if (!pcm)
                return false;
            unsigned best = count, bestNode = 0u;
            float bestFraction = 0.0f, bestDistance = square(kFreeSnapRadius);
            for (unsigned i = 0u; i < count; ++i)
            {
                const uint32_t path = pathAt(rdram, pcm, i);
                if (!path || r8(rdram, path + kRailPathKindOff) == kFallRail)
                    continue;
                const unsigned points = r16(rdram, path);
                for (unsigned j = 0u; j + 1u < points; ++j)
                {
                    float a[3], b[3];
                    readPoint(rdram, path + kPathPointsOff + j * kPathPointSize, a);
                    readPoint(rdram, path + kPathPointsOff + (j + 1u) * kPathPointSize, b);
                    const float dx = b[0] - a[0], dz = b[2] - a[2];
                    const float lengthSq = dx * dx + dz * dz;
                    if (!(lengthSq > 1.0f))
                        continue;
                    const float t = fractionXz(at, a, b, lengthSq);
                    const float distance = square(at[0] - a[0] - dx * t) + square(at[2] - a[2] - dz * t);
                    if (!(distance < bestDistance))
                        continue;
                    if ((j == 0u && t <= 0.0001f && -(dx * motionX + dz * motionZ) > 0.0f) ||
                        (j + 2u == points && t >= 0.9999f && dx * motionX + dz * motionZ > 0.0f))
                        continue;
                    best = i;
                    bestNode = j;
                    bestFraction = t;
                    bestDistance = distance;
                }
            }
            return best != count && bindRail(runtime, rdram, best, bestNode, bestFraction, at[1]);
        }

        // Xbox bind_nearest_rail: a revived Cat continues on the closest non-fall rail.
        bool bindNearestRail(PS2Runtime &runtime, uint8_t *rdram, const float position[3])
        {
            if (!std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2]))
                return false;
            uint32_t count = 0u;
            const uint32_t pcm = pathData(rdram, count);
            if (!pcm || !count)
                return false;
            unsigned best = count, bestNode = 0u;
            float bestFraction = 0.0f, bestScore = INFINITY;
            for (unsigned i = 0u; i < count; ++i)
            {
                const uint32_t path = pathAt(rdram, pcm, i);
                if (!path || r8(rdram, path + kRailPathKindOff) == kFallRail)
                    continue;
                const unsigned points = r16(rdram, path);
                for (unsigned j = 0u; j + 1u < points; ++j)
                {
                    float a[3], b[3];
                    readPoint(rdram, path + kPathPointsOff + j * kPathPointSize, a);
                    readPoint(rdram, path + kPathPointsOff + (j + 1u) * kPathPointSize, b);
                    const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
                    const float lengthSq = dx * dx + dz * dz;
                    if (!(lengthSq > 1.0f))
                        continue;
                    const float t = fractionXz(position, a, b, lengthSq);
                    const float score = square(position[0] - (a[0] + dx * t)) +
                                        square(position[1] - (a[1] + dy * t)) +
                                        square(position[2] - (a[2] + dz * t));
                    if (score < bestScore)
                    {
                        best = i;
                        bestNode = j;
                        bestFraction = t;
                        bestScore = score;
                    }
                }
            }
            return best != count && bindRail(runtime, rdram, best, bestNode, bestFraction, position[1]);
        }
    }

    // CITH_FLOAT_TRACE=1 (or =<file>) logs the bubble flight, switch hits and path tag changes.
    namespace
    {
        std::mutex g_traceMutex;
        FILE *g_traceOut = nullptr;
        bool g_traceOn = false;
        bool g_traceInit = false;

        bool openTraceUnlocked(bool truncate)
        {
            const char *env = std::getenv("CITH_FLOAT_TRACE");
            if (env && std::strcmp(env, "1") == 0)
                g_traceOut = stderr;
            else
                g_traceOut = std::fopen(env && env[0] && std::strcmp(env, "0") != 0 ? env : "cith-float-trace.log",
                                        truncate ? "w" : "a");
            return g_traceOut != nullptr;
        }

        bool ensureTraceInitUnlocked()
        {
            if (!g_traceInit)
            {
                g_traceInit = true;
                const char *env = std::getenv("CITH_FLOAT_TRACE");
                g_traceOn = env && env[0] && std::strcmp(env, "0") != 0 && openTraceUnlocked(true);
            }
            return g_traceOn;
        }
    }

    // Debug log for the bubble flight, switch hits, path tags and revive input. Off by default;
    // F5 toggles it (appends to cith-float-trace.log next to the game, or the CITH_FLOAT_TRACE
    // path), CITH_FLOAT_TRACE=<file>|1 starts with it on.
    bool stockSyncFloatTraceEnabled()
    {
        std::lock_guard<std::mutex> lock(g_traceMutex);
        return ensureTraceInitUnlocked();
    }

    bool stockSyncFloatTraceToggle()
    {
        std::lock_guard<std::mutex> lock(g_traceMutex);
        (void)ensureTraceInitUnlocked();
        if (g_traceOn)
        {
            if (g_traceOut)
            {
                std::fprintf(g_traceOut, "[float] --- log off ---\n");
                std::fflush(g_traceOut);
            }
            if (g_traceOut && g_traceOut != stderr)
                std::fclose(g_traceOut);
            g_traceOut = nullptr;
            g_traceOn = false;
            return false;
        }
        g_traceOn = openTraceUnlocked(false);
        if (g_traceOn && g_traceOut)
        {
            std::fprintf(g_traceOut, "[float] --- log on ---\n");
            std::fflush(g_traceOut);
        }
        return g_traceOn;
    }

    void stockSyncFloatTrace(const char *fmt, ...)
    {
        std::lock_guard<std::mutex> lock(g_traceMutex);
        if (!ensureTraceInitUnlocked() || !g_traceOut)
            return;
        std::va_list args;
        va_start(args, fmt);
        std::fprintf(g_traceOut, "[float] ");
        std::vfprintf(g_traceOut, fmt, args);
        std::fputc('\n', g_traceOut);
        std::fflush(g_traceOut);
        va_end(args);
    }

    bool stockSyncFloatSweepActive()
    {
        return g_downFloat.active;
    }

    void stockSyncReleaseFloatPose(uint8_t *rdram)
    {
        releaseFloatPose(rdram);
    }

    bool stockSyncDownedCatFloats(uint8_t *rdram)
    {
        uint32_t lvl = 0u, room = 0u;
        const bool held = localDownLevel(rdram, lvl, room) && pal_team_hold_cat(lvl, room);
        if (!held)
            releaseFloatPose(rdram);
        return held;
    }

    void stockSyncFloatDownedCat(uint8_t *rdram, PS2Runtime &runtime)
    {
        // 1:1 with Xbox float_cat, run in place of the Cat collision pass (after enemy/object
        // contacts, so their pushes never move the bubble): steer along the authored rail and
        // up/down, snap onto crossed rails, and sweep the visibility gates for area loads.
        g_rdram = rdram;
        g_runtime = &runtime;
        if ((kVa_DYNAM_bIgnorePad && r32(rdram, kVa_DYNAM_bIgnorePad)) ||
            (kVa_TELEPORTER_bActive && r32(rdram, kVa_TELEPORTER_bActive)))
        {
            releaseFloatPose(rdram);
            return;
        }
        uint32_t lvl = 0u, room = 0u;
        if (!localDownLevel(rdram, lvl, room))
            return;
        const float dt = pal_platform_stock_game_dt();
        if (!(dt > 0.0f && dt < 1.0f))
            return;
        const float step = std::min(dt, 0.05f);
        DownFloat &f = g_downFloat;
        if (f.active && (f.level != lvl || f.room != room))
            f.active = false;
        const bool continuing = f.active;

        const uint32_t posVa = kVa_Player + kPlayerPosOff;
        const uint32_t pathVa = kVa_Player + kPlayerRailPathOff;
        float pos[3]{};
        std::memcpy(pos, rdram + (posVa & PS2_RAM_MASK), sizeof(pos));
        float rail[3]{};
        if (!readRailPoint(rdram, rail))
            return;

        const float vertical = -stickAxis(rdram, 0x9Bu); // stick up is a low byte
        const float horizontal = stickAxis(rdram, 0x9Au);
        const bool steeredY = vertical != 0.0f;
        const float deltaY = steeredY ? vertical * step * kFloatClimbSpeed
                                      : std::min(step * kFloatRiseSpeed, continuing ? f.hover - f.height : kFloatLift);
        bool switchedRail = false, snapped = false, enterFree = false;
        float freeAxis[2] = {0.0f, 0.0f};
        const float distance = horizontal != 0.0f ? horizontal * railScreenSign(rdram) * step * kFloatRailSpeed : 0.0f;
        const uint32_t cursor = kVa_Player + kPlayerRailCursorOff;
        if (continuing && f.free)
        {
            // Past a rail end there is no wall: keep flying straight along the end's direction until
            // a rail comes within reach (or back onto the rail just left).
            float nx = f.freeX + f.axisX * distance;
            float nz = f.freeZ + f.axisZ * distance;
            const float dx = nx - f.freeOriginX, dz = nz - f.freeOriginZ;
            const float dist2 = square(dx) + square(dz);
            if (dist2 > square(kFreeFlightLimit))
            {
                const float scale = kFreeFlightLimit / std::sqrt(dist2);
                nx = f.freeOriginX + dx * scale;
                nz = f.freeOriginZ + dz * scale;
            }
            f.freeX = nx;
            f.freeZ = nz;
            const float at[3] = {f.freeX, pos[1], f.freeZ};
            const float sign = distance > 0.0f ? 1.0f : -1.0f;
            if (distance != 0.0f && snapFreeRail(runtime, rdram, at, f.axisX * sign, f.axisZ * sign))
            {
                snapped = true;
                stockSyncFloatTrace("free flight snapped onto path %u at (%.0f %.0f)", r32(rdram, cursor + kRailIdOff),
                                    f.freeX, f.freeZ);
                if (!readRailPoint(rdram, rail))
                    return;
            }
        }
        else if (horizontal != 0.0f && g_callGuestArgsFloatRet && kVa_PLAYERPATH_AdvancePositionPlayer != 0u)
        {
            // Mode zero runs PLAYERPATH_HandleChangeOversPlayer, the authored rail change-overs
            // (and room gateways).
            const uint32_t path = r32(rdram, pathVa);
            const unsigned pathIndex = r32(rdram, cursor + kRailIdOff);
            wF32(rdram, cursor + kRailStartYOff, pos[1]);
            wF32(rdram, cursor + kRailStepYOff, deltaY);
            (void)g_callGuestArgsFloatRet(runtime, kVa_PLAYERPATH_AdvancePositionPlayer, cursor, 0u, 0u, distance);
            switchedRail = r32(rdram, pathVa) != path;
            const uint32_t endPath = r32(rdram, pathVa);
            const unsigned count = validVa(endPath, 2u) ? r16(rdram, endPath) : 0u;
            const unsigned node = r16(rdram, cursor + 0x14u);
            const float fraction = rF32(rdram, cursor + kRailFractionOff);
            const bool atEnd = count >= 2u && (distance > 0.0f ? (node + 2u >= count && fraction >= 0.999f)
                                                                : (node == 0u && fraction <= 0.001f));
            if (!switchedRail && atEnd)
            {
                // No authored change-over here: leave the rail and fly on freely.
                float a[3], b[3];
                const unsigned first = distance > 0.0f ? count - 2u : 0u;
                readPoint(rdram, endPath + kPathPointsOff + first * kPathPointSize, a);
                readPoint(rdram, endPath + kPathPointsOff + (first + 1u) * kPathPointSize, b);
                const float ax = b[0] - a[0], az = b[2] - a[2], length = std::sqrt(ax * ax + az * az);
                if (length > 1.0f)
                {
                    enterFree = true;
                    freeAxis[0] = ax / length;
                    freeAxis[1] = az / length;
                    stockSyncFloatTrace("rail end path=%u dir=%c -> free flight", pathIndex, distance > 0.0f ? '+' : '-');
                }
            }
            else if (switchedRail)
            {
                stockSyncFloatTrace("change-over path %u -> %u catY=%.0f", pathIndex, r32(rdram, cursor + kRailIdOff), pos[1]);
            }
            if (!readRailPoint(rdram, rail))
                return;
        }

        if (!continuing)
        {
            // Idle has no traversal transition: seed the stock stomp-to-float clip.
            if (catHasClip(rdram, kTraversalClipOut))
                setCatClip(runtime, kTraversalClipIn);
            const float height = pos[1] - rail[1];
            f = DownFloat{};
            f.active = true;
            f.level = lvl;
            f.room = room;
            f.height = height;
            f.hover = height + kFloatLift;
        }
        else if (snapped)
        {
            // Caught by a rail: keep the Cat where it is and glide onto it.
            const float previous = f.height;
            f.height = pos[1] - rail[1];
            f.hover += f.height - previous;
            f.lateralX = f.freeX - rail[0];
            f.lateralZ = f.freeZ - rail[2];
            f.free = false;
        }
        else if (switchedRail)
        {
            // A new rail has its own height: keep the Cat where it is instead of snapping.
            const float previous = f.height;
            f.height = pos[1] - rail[1];
            f.hover += f.height - previous;
        }
        if (g_callGuest4 && kVa_DYNAMANIM_RequestAction != 0u)
            g_callGuest4(runtime, kVa_DYNAMANIM_RequestAction, kVa_Player + kPlayerAnimOff, kFloatAction, 0u, 0u);

        const bool wasFree = f.free;
        if (enterFree)
        {
            f.free = true;
            f.freeX = f.freeOriginX = rail[0] + f.lateralX;
            f.freeZ = f.freeOriginZ = rail[2] + f.lateralZ;
            f.axisX = freeAxis[0];
            f.axisZ = freeAxis[1];
            f.lateralX = f.lateralZ = 0.0f;
        }
        f.height += deltaY;
        if (steeredY)
            f.hover = f.height;
        float next[3] = {rail[0] + f.lateralX, rail[1] + f.height, rail[2] + f.lateralZ};
        if (f.free)
        {
            next[0] = f.freeX;
            next[2] = f.freeZ;
        }
        const bool crossed = steeredY && !switchedRail && !snapped && f.lateralX == 0.0f && f.lateralZ == 0.0f &&
                             bindCrossedRail(runtime, rdram, pos, next);
        if (crossed && readRailPoint(rdram, rail))
        {
            f.height = f.hover = next[1] - rail[1];
            f.lateralX = next[0] - rail[0];
            f.lateralZ = next[2] - rail[2];
            f.free = false;
        }
        else if (f.lateralX != 0.0f || f.lateralZ != 0.0f)
        {
            // Ease from the crossing point onto the new rail.
            const float amount = std::exp(-step * 14.0f);
            f.lateralX *= amount;
            f.lateralZ *= amount;
            if (square(f.lateralX) + square(f.lateralZ) < 1.0f)
                f.lateralX = f.lateralZ = 0.0f;
        }
        if (!f.free)
        {
            next[0] = rail[0] + f.lateralX;
            next[2] = rail[2] + f.lateralZ;
        }

        // Area loads: sweep the body through the visibility gates; at heights above the gates,
        // follow them along the rail itself (Xbox sweep_visibility fallback).
        float previousRail[3];
        readPoint(rdram, kVa_Player + kPlayerRailPointOff, previousRail);
        const uint32_t section = kVa_LEVEL_nActiveSection ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        if (!sweepVisibility(rdram, section, pos, next, false) && continuing && !switchedRail && !snapped && !crossed && !wasFree &&
            std::isfinite(previousRail[0]) && (previousRail[0] != rail[0] || previousRail[2] != rail[2]))
            sweepVisibility(rdram, section, previousRail, rail, true);
        if (crossed)
            stockSyncFloatTrace("crossed onto path %u at catY=%.0f", r32(rdram, kVa_Player + kPlayerRailCursorOff + kRailIdOff), next[1]);
        {
            static float traceClock = 0.0f;
            traceClock += step;
            if (traceClock >= 0.5f && (horizontal != 0.0f || steeredY))
            {
                traceClock = 0.0f;
                const uint32_t cursor = kVa_Player + kPlayerRailCursorOff;
                stockSyncFloatTrace("state path=%u node=%u frac=%.3f rail=(%.0f %.0f %.0f) cat=(%.0f %.0f %.0f) tag=%u",
                                    r32(rdram, cursor + kRailIdOff), r16(rdram, cursor + 0x14u),
                                    rF32(rdram, cursor + kRailFractionOff), rail[0], rail[1], rail[2],
                                    next[0], next[1], next[2], kVa_LEVEL_PathTag ? r32(rdram, kVa_LEVEL_PathTag) : 0u);
            }
        }

        std::memcpy(rdram + ((kVa_Player + kPlayerRailPointOff) & PS2_RAM_MASK), rail, sizeof(rail));
        std::memcpy(rdram + ((kVa_Player + kPlayerPrevPosOff) & PS2_RAM_MASK), pos, sizeof(pos));
        std::memcpy(rdram + (posVa & PS2_RAM_MASK), next, sizeof(next));
    }

    void stockSyncOnLevelExitStart(uint8_t *rdram)
    {
        if (currentRole() == 0 || !rdram)
            return;
        const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        pal_finish_record_local(curRoom, PAL_FINISH_DOOR);
    }

    void stockSyncOnQuinnStoryCheck(uint8_t *rdram, uint16_t storyBefore, uint32_t exitBefore)
    {
        if (currentRole() == 0 || !rdram || kVa_MAIN_uCurLevel == 0u)
            return;
        const uint32_t curLvl = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        if (kVa_savegamedata != 0u)
        {
            const uint16_t storyAfter = r16(rdram, kVa_savegamedata + kSaveStoryOff);
            pal_finish_record_quinn_story(storyBefore, storyAfter, curLvl);
        }
        if (exitBefore == 0u && kVa_LEVELEXIT_eExitState != 0u && r32(rdram, kVa_LEVELEXIT_eExitState) == 4u)
            pal_finish_record_local(curRoom, PAL_FINISH_CUTSCENE);
    }

    void stockSyncOnPauseQuitCheck(uint8_t *rdram, uint32_t exitBefore)
    {
        // Xbox CITH_PauseQuitConfirm: the host's Return to House commits exit 1 (LVLEXIT_LevelExitControl state 1
        // loads the House); exit 6 is Exit to Menu (state 6 loads level 0), which is no shared return.
        if (currentRole() != 1 || !rdram || exitBefore != 0u || kVa_LEVELEXIT_eExitState == 0u)
            return;
        if (r32(rdram, kVa_LEVELEXIT_eExitState) == 1u)
        {
            const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
            pal_finish_record_local(curRoom, PAL_FINISH_RETREAT);
        }
    }

    void stockSyncBeforeLevelExitControl(uint8_t *rdram)
    {
        // State 11 runs SAVEGAME_ResetToRestartPointSnapshot (Xbox: the 0x47F80/0x48810 death restart); in co-op
        // only a team wipe gets here.
        if (currentRole() == 0 || !rdram || kVa_LEVELEXIT_eExitState == 0u ||
            r32(rdram, kVa_LEVELEXIT_eExitState) != 11u)
            return;
        // Xbox __wrap_sub_00047F80: the team checkpoint (marker + 1) replaces the restart point before the stock
        // death restart reads it.
        const uint32_t curLvl = kVa_MAIN_uCurLevel != 0u ? r32(rdram, kVa_MAIN_uCurLevel) : 0u;
        if (g_wipeMarker && g_wipeLevel == curLvl)
        {
            applyTeamRestartPoint(rdram, static_cast<uint16_t>(g_wipeMarker - 1u), g_wipeRoom);
            if (kVa_LVLEXIT_nRequestedLevelSection != 0u)
                w32(rdram, kVa_LVLEXIT_nRequestedLevelSection, g_wipeRoom);
            std::fprintf(stderr, "[CITH-STOCK] stock checkpoint restart level=%u room=%u marker=%u\n", g_wipeLevel,
                         g_wipeRoom, g_wipeMarker - 1u);
            pal_team_stock_clear_wipe();
        }
        pal_team_checkpoint_loaded();
        pal_magic_sync_checkpoint_loaded();
        pal_key_checkpoint_loaded();
    }

    void stockSyncOnLevelExitControl(uint8_t *rdram)
    {
        if (currentRole() == 0 || !rdram || kVa_MAIN_uCurLevel == 0u || kVa_LEVELEXIT_eExitState == 0u)
            return;
        pal_finish_commit_exit_story(r32(rdram, kVa_MAIN_uCurLevel), r32(rdram, kVa_LEVELEXIT_eExitState));
    }

    void stockSyncOnPart2Pre(uint8_t *rdram, PS2Runtime &runtime)
    {
        g_rdram = rdram;
        g_runtime = &runtime;
        g_enemyPoseFrameActive = false;
        g_bonusCatHold = {};
        g_bonusStartHeld = false;
        if (rdram)
        {
            applyGuestPauseFlags(rdram, stockSyncGuestPauseOverlay(rdram));
            clearHostPauseRowClock(rdram);
        }
        const int role = currentRole();
        if (role == 0 || !rdram || kVa_MAIN_uCurLevel == 0u)
            return;

        const uint32_t curLvl = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        const uint64_t nowMs = pal_monotonic_ms();
        const uint64_t worldNowMs = updatePlatformClockMs(nowMs, role, curLvl);
        const bool ready = levelReady(rdram);
        pal_bonus_world(static_cast<unsigned>(role), g_visit, curLvl);

        uint32_t row = 0u, next = 0u;
        if (kVa_GAMESTATE_pFSM != 0u)
        {
            const uint32_t fsm = r32(rdram, kVa_GAMESTATE_pFSM);
            if (validVa(fsm, 0x20u))
            {
                row = r32(rdram, fsm + 0x0Cu);
                next = r32(rdram, fsm + 0x10u);
            }
        }
        const bool fish = (next == kFsmComms) || (row == kFsmComms && next != kFsmGameplay);
        if (fish && !pal_host_pause_visible() && ready && curLvl >= 3u && curLvl < kLevelCount && g_visit != 0u)
        {
            pal_switch_poll(g_visit, curLvl, nowMs);
            pal_switch_apply_goonamite();
        }

        if (!pal_host_pause_visible() && pal_enemy_physics_enabled())
        {
            const uint32_t visit = (ready && curLvl >= 3u && curLvl < kLevelCount) ? g_visit : 0u;
            pal_enemy_pose_begin(visit, curLvl, curRoom, worldNowMs, fish);
            g_enemyPoseFrameActive = true;
        }

        g_bonusStartHeld = bonusCatWaiting(rdram);
        if (g_bonusStartHeld)
            saveBonusCatPose(rdram);
    }

    // Debug: CITH_PS2_DEBUG_WARP="x,y,z[;x,y,z...]" puts the Cat at each point in turn (position, previous
    // position, nearest rail), the first CITH_PS2_DEBUG_WARP_DELAY gameplay frames (default 120) after a level is
    // entered, then every CITH_PS2_DEBUG_WARP_HOLD frames (default 240). For reaching spots in tests.
    void debugWarpOnce(uint8_t *rdram, PS2Runtime &runtime, uint32_t curLvl)
    {
        static const char *spec = std::getenv("CITH_PS2_DEBUG_WARP");
        static std::vector<std::array<float, 3>> stops;
        static bool parsed = false;
        static unsigned frames = 0u, next = 0u, delay = 120u, hold = 240u;
        if (!spec || !rdram || kVa_Player == 0u || curLvl < 3u || curLvl >= kLevelCount)
            return;
        if (!parsed)
        {
            parsed = true;
            for (const char *p = spec; p && *p;)
            {
                std::array<float, 3> v{};
                if (std::sscanf(p, "%f,%f,%f", &v[0], &v[1], &v[2]) == 3)
                    stops.push_back(v);
                p = std::strchr(p, ';');
                if (p)
                    ++p;
            }
            if (const char *d = std::getenv("CITH_PS2_DEBUG_WARP_DELAY"))
                delay = static_cast<unsigned>(std::max(1, std::atoi(d)));
            if (const char *h = std::getenv("CITH_PS2_DEBUG_WARP_HOLD"))
                hold = static_cast<unsigned>(std::max(1, std::atoi(h)));
        }
        ++frames;
        if (frames % 120u == 0u)
        {
            float p[3];
            readPoint(rdram, kVa_Player + kPlayerPosOff, p);
            std::fprintf(stderr, "[cith] cat at %.1f %.1f %.1f\n", p[0], p[1], p[2]);
        }
        if (next >= stops.size() || frames != delay + next * hold)
            return;
        const float position[3] = {stops[next][0], stops[next][1], stops[next][2]};
        ++next;
        std::memcpy(rdram + ((kVa_Player + kPlayerPosOff) & PS2_RAM_MASK), position, sizeof(position));
        std::memcpy(rdram + ((kVa_Player + 0x40u) & PS2_RAM_MASK), position, sizeof(position)); // CAT_PREVIOUS
        const bool railed = bindNearestRail(runtime, rdram, position);
        std::fprintf(stderr, "[cith] debug warp %u to %.1f %.1f %.1f (rail %s)\n", next, position[0], position[1],
                     position[2], railed ? "bound" : "none");
    }

    // Debug: CITH_PS2_DEBUG_TOUR="room[,room...]" tours each listed room (area) of the booted level: it spreads
    // CITH_PS2_DEBUG_TOUR_STOPS (default 12) stops over the room's rail points, warps the Cat to each and holds it
    // there for CITH_PS2_DEBUG_TOUR_HOLD frames (default 300), then loads the next room through the stock
    // level-exit request. Lines carry a millisecond clock shared with the [cith-hitch] log of cith_ps2_main.
    long long debugClockMs()
    {
        return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
    }

    void debugTour(uint8_t *rdram, PS2Runtime &runtime, uint32_t curLvl)
    {
        static const char *spec = std::getenv("CITH_PS2_DEBUG_TOUR");
        if (!spec || !rdram || kVa_Player == 0u || curLvl < 3u || curLvl >= kLevelCount ||
            kVa_LEVEL_nActiveSection == 0u)
            return;
        static std::vector<uint32_t> rooms;
        static bool parsed = false;
        static unsigned stopsWanted = 12u, hold = 300u, settle = 180u;
        static size_t roomIdx = 0u;
        static uint32_t seenRoom = 0xFFFFFFFFu, seenLevel = 0u;
        static unsigned frames = 0u;
        static std::vector<std::array<float, 3>> stops;
        static bool requested = false, finished = false;
        if (!parsed)
        {
            parsed = true;
            for (const char *p = spec; p && *p;)
            {
                rooms.push_back(static_cast<uint32_t>(std::strtoul(p, nullptr, 10)));
                p = std::strchr(p, ',');
                if (p)
                    ++p;
            }
            if (const char *v = std::getenv("CITH_PS2_DEBUG_TOUR_STOPS"))
                stopsWanted = static_cast<unsigned>(std::max(1, std::atoi(v)));
            if (const char *v = std::getenv("CITH_PS2_DEBUG_TOUR_HOLD"))
                hold = static_cast<unsigned>(std::max(30, std::atoi(v)));
        }
        if (finished || rooms.empty())
            return;
        if (kVa_LEVELEXIT_eExitState != 0u && r32(rdram, kVa_LEVELEXIT_eExitState) != 0u)
            return; // loading or leaving
        const uint32_t room = r32(rdram, kVa_LEVEL_nActiveSection);
        if (room != seenRoom || curLvl != seenLevel)
        {
            seenRoom = room;
            seenLevel = curLvl;
            frames = 0u;
            stops.clear();
            requested = false;
            std::fprintf(stderr, "[cith-tour] t=%lld level=%u room=%u entered\n", debugClockMs(), curLvl, room);
        }
        // LEVEL_Level holds 16 section records of 0x40 bytes; an empty one is an area this level does not have.
        while (roomIdx < rooms.size() && rooms[roomIdx] != room &&
               (rooms[roomIdx] >= 16u || kVa_LEVEL_Level == 0u || r32(rdram, kVa_LEVEL_Level + rooms[roomIdx] * 0x40u) == 0u))
        {
            std::fprintf(stderr, "[cith-tour] t=%lld level=%u room %u does not exist\n", debugClockMs(), curLvl,
                         rooms[roomIdx]);
            ++roomIdx;
        }
        if (roomIdx >= rooms.size() && !finished && frames == 0u)
        {
            finished = true;
            std::fprintf(stderr, "[cith-tour] t=%lld done\n", debugClockMs());
            return;
        }
        if (roomIdx < rooms.size() && room != rooms[roomIdx])
        {
            if (!requested && ++frames > 60u && kVa_LEVELEXIT_uRequestedLevel != 0u &&
                kVa_LVLEXIT_nRequestedLevelSection != 0u && kVa_LEVELEXIT_eExitState != 0u)
            {
                requested = true;
                w32(rdram, kVa_LEVELEXIT_uRequestedLevel, curLvl);
                w32(rdram, kVa_LVLEXIT_nRequestedLevelSection, rooms[roomIdx]);
                // Exit state 9 is the stock section change (LVLEXIT_LevelExitControl); LVLLOAD_LoadLevel keeps the
                // requested section only for 8/9.
                w32(rdram, kVa_LEVELEXIT_eExitState, 9u);
                std::fprintf(stderr, "[cith-tour] t=%lld level=%u load room %u\n", debugClockMs(), curLvl,
                             rooms[roomIdx]);
            }
            return;
        }
        ++frames;
        if (frames == settle)
        {
            uint32_t count = 0u;
            const uint32_t pcm = pathData(rdram, count);
            std::vector<std::array<float, 3>> points;
            for (unsigned i = 0u; pcm && i < count; ++i)
            {
                const uint32_t path = pathAt(rdram, pcm, i);
                if (!path || r8(rdram, path + kRailPathKindOff) == kFallRail)
                    continue;
                const unsigned n = std::min<unsigned>(r16(rdram, path), 4096u);
                for (unsigned j = 0u; j < n; ++j)
                {
                    float pt[3];
                    readPoint(rdram, path + kPathPointsOff + j * kPathPointSize, pt);
                    if (std::isfinite(pt[0]) && std::isfinite(pt[1]) && std::isfinite(pt[2]))
                        points.push_back({pt[0], pt[1] + 60.0f, pt[2]});
                }
            }
            const size_t want = std::min<size_t>(stopsWanted, points.size());
            for (size_t k = 0u; k < want; ++k)
                stops.push_back(points[(k * points.size()) / want + points.size() / (2u * want)]);
            std::fprintf(stderr, "[cith-tour] t=%lld level=%u room=%u rails=%u points=%zu stops=%zu\n",
                         debugClockMs(), curLvl, room, count, points.size(), stops.size());
        }
        if (frames < settle)
            return;
        const unsigned k = (frames - settle) / hold;
        if ((frames - settle) % hold == 0u && k < stops.size())
        {
            const float position[3] = {stops[k][0], stops[k][1], stops[k][2]};
            std::memcpy(rdram + ((kVa_Player + kPlayerPosOff) & PS2_RAM_MASK), position, sizeof(position));
            std::memcpy(rdram + ((kVa_Player + 0x40u) & PS2_RAM_MASK), position, sizeof(position));
            const bool railed = bindNearestRail(runtime, rdram, position);
            std::fprintf(stderr, "[cith-tour] t=%lld level=%u room=%u stop=%u/%zu at %.0f %.0f %.0f rail=%d\n",
                         debugClockMs(), curLvl, room, k + 1u, stops.size(), position[0], position[1], position[2],
                         railed ? 1 : 0);
        }
        if (k >= stops.size())
        {
            ++roomIdx;
            frames = 0u;
            if (roomIdx >= rooms.size())
            {
                finished = true;
                std::fprintf(stderr, "[cith-tour] t=%lld done\n", debugClockMs());
            }
        }
    }

    // Debug: CITH_PS2_DEBUG_DEATH=<frames> kills the Cat once that many frames into a level (stock
    // PLAYER_KillPlayer_IMMEDIATE) and logs the exit-state/restart flow that follows.
    void debugDeath(uint8_t *rdram, PS2Runtime &runtime, uint32_t curLvl)
    {
        static const char *spec = std::getenv("CITH_PS2_DEBUG_DEATH");
        static unsigned frames = 0u;
        static bool killed = false;
        static uint32_t last[9] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
                                   0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
        if (!spec || !rdram || kVa_Player == 0u)
            return;
        // CITH_PS2_DEBUG_DEATH_MAGIC=<id>: journal that placement as a local pickup just before the death, so a
        // restart shows whether the magic journal hands it back (magic=1) or leaves it to the game (magic=0).
        static const char *magicSpec = std::getenv("CITH_PS2_DEBUG_DEATH_MAGIC");
        const PalMagicKey magicKey{static_cast<uint16_t>(curLvl), static_cast<uint16_t>(magicSpec ? std::strtoul(magicSpec, nullptr, 0) : 0u), 0u};
        // CITH_PS2_DEBUG_DEATH_KEY=<color mask>: the same for colored keys taken in this level (keys=held|door<<4).
        static const char *keySpec = std::getenv("CITH_PS2_DEBUG_DEATH_KEY");
        const uint32_t keyRecord = kVa_savegamedata + kSaveLevelRecBaseOff + curLvl * kSaveLevelRecStride;
        const uint32_t now[9] = {
            curLvl,
            r32(rdram, kVa_LEVELEXIT_eExitState),
            kVa_LEVEL_nActiveSection ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u,
            r8(rdram, kVa_Player + kPlayerLivesOff),
            r16(rdram, kVa_savegamedata + kSaveRestartPointOff),
            r32(rdram, kVa_LEVELEXIT_uRequestedLevel),
            kVa_LVLEXIT_nRequestedLevelSection ? r32(rdram, kVa_LVLEXIT_nRequestedLevelSection) : 0u,
            magicSpec ? (pal_magic_stock_has(magicKey) ? 1u : 0u) : 2u,
            curLvl < kLevelCount ? (r8(rdram, keyRecord + kSaveKeysHeldOff) & 0x0Fu) |
                                       ((r8(rdram, keyRecord + kSaveKeysDoorOff) & 0x0Fu) << 4) : 0u,
        };
        if (std::memcmp(now, last, sizeof(now)) != 0)
        {
            float pos[3]{};
            std::memcpy(pos, rdram + ((kVa_Player + kPlayerPosOff) & PS2_RAM_MASK), sizeof(pos));
            std::fprintf(stderr, "[cith-death] t=%lld lvl=%u exit=%u room=%u lives=%u restart=%u req=%u/%u magic=%u keys=0x%02x pos=%.0f,%.0f,%.0f\n",
                         debugClockMs(), now[0], now[1], now[2], now[3], now[4], now[5], now[6], now[7], now[8], pos[0], pos[1],
                         pos[2]);
            std::memcpy(last, now, sizeof(now));
        }
        if (curLvl < 3u || curLvl >= kLevelCount || killed)
            return;
        if (++frames == static_cast<unsigned>(std::atoi(spec)) && g_callGuest4 && kVa_PLAYER_KillPlayer_IMMEDIATE)
        {
            killed = true;
            for (uint32_t i = 0; i < 24u; ++i)
            {
                const uint32_t sp = g_callGuest4(runtime, kVa_PLAYERPATH_GetStartPoint, i, 0u, 0u, 0u);
                if (validVa(sp, 0x14u))
                    std::fprintf(stderr, "[cith-death] start %u cam=%u tag=%u\n", i, r8(rdram, sp + kStartPointCamSwitchOff),
                                 r8(rdram, sp + kStartPointPathTagOff));
            }
            if (magicSpec)
            {
                pal_magic_sync_local(magicKey);
                std::fprintf(stderr, "[cith-death] journaled magic id=0x%04x has=%d\n", magicKey.id,
                             pal_magic_stock_has(magicKey) ? 1 : 0);
            }
            if (keySpec)
            {
                const uint8_t mask = static_cast<uint8_t>(std::strtoul(keySpec, nullptr, 0) & 0x0Fu);
                w8(rdram, keyRecord + kSaveKeysHeldOff, static_cast<uint8_t>(r8(rdram, keyRecord + kSaveKeysHeldOff) | mask));
                pal_key_record_local_change();
                std::fprintf(stderr, "[cith-death] took keys mask=0x%x\n", mask);
            }
            unsigned point = 0u, room = 0u;
            int lives = 2;
            // CITH_PS2_DEBUG_DEATH_MARKER=<point>,<room>[,<lives after>]: -1 is the host's call (no shared count).
            if (const char *mark = std::getenv("CITH_PS2_DEBUG_DEATH_MARKER");
                mark && std::sscanf(mark, "%u,%u,%d", &point, &room, &lives) >= 2)
            {
                std::fprintf(stderr, "[cith-death] team wipe point=%u room=%u lives=%d\n", point, room, lives);
                pal_team_stock_wipe(lives, point + 1u, room);
            }
            else
            {
                std::fprintf(stderr, "[cith-death] kill\n");
                g_callGuest4(runtime, kVa_PLAYER_KillPlayer_IMMEDIATE, 0u, 0u, 0u, 0u);
            }
        }
    }

    void stockSyncOnPart2Post(uint8_t *rdram, PS2Runtime &runtime)
    {
        if (rdram && kVa_MAIN_uCurLevel != 0u)
            debugDeath(rdram, runtime, r32(rdram, kVa_MAIN_uCurLevel));
        g_rdram = rdram;
        g_runtime = &runtime;
        if (rdram && kVa_MAIN_uCurLevel != 0u)
            debugWarpOnce(rdram, runtime, r32(rdram, kVa_MAIN_uCurLevel));
        if (rdram && kVa_MAIN_uCurLevel != 0u)
            debugTour(rdram, runtime, r32(rdram, kVa_MAIN_uCurLevel));
        restoreHostPauseRowClock(rdram);
        restoreBonusCatPose(rdram);
        g_bonusCatHold = {};
        g_bonusStartHeld = false;

        const int role = currentRole();
        const uint32_t curLvl = (rdram && kVa_MAIN_uCurLevel != 0u) ? r32(rdram, kVa_MAIN_uCurLevel) : 0u;
        if (role != 0 && pal_is_bonus_level(curLvl))
        {
            const bool playable = (bonusReadyRow(rdram) == kFsmGameplay);
            if (role == 1 && playable)
                pal_bonus_intro_finished();
            const float dt = (kVa_CLOCK_VirtualWorldTimer != 0u) ? rF32(rdram, kVa_CLOCK_VirtualWorldTimer + 8u) : 0.0f;
            pal_bonus_chase_frame(playable, pal_host_pause_visible(), dt);
            if (!playable)
                pal_bonus_tick(static_cast<unsigned>(role), levelReady(rdram), pal_monotonic_ms());
        }
        if (g_enemyPoseFrameActive)
        {
            g_enemyPoseFrameActive = false;
            pal_enemy_pose_end();
        }
    }

    bool stockSyncInProjectileReplay()
    {
        return g_inProjReplay;
    }

    void stockSyncOnBonusDoorAccepted(uint8_t *rdram, uint32_t exitBefore)
    {
        if (currentRole() == 0 || !rdram || kVa_LEVELEXIT_eExitState == 0u ||
            kVa_LEVELEXIT_uRequestedLevel == 0u || kVa_savegamedata == 0u)
            return;
        if (exitBefore == 3u || r32(rdram, kVa_LEVELEXIT_eExitState) != 3u)
            return;
        const uint32_t target = r32(rdram, kVa_LEVELEXIT_uRequestedLevel);
        if (!pal_is_bonus_level(target))
            return;
        const uint8_t parent = r8(rdram, kVa_savegamedata + kSaveReturnOff);
        const uint8_t retRoom = r8(rdram, kVa_savegamedata + kSaveReturnOff + 1u);
        const uint8_t marker = r8(rdram, kVa_savegamedata + kSaveReturnOff + 2u);
        pal_bonus_entry(target, parent, retRoom, marker);
    }

    bool stockSyncInterceptBonusFail(uint8_t *rdram)
    {
        if (g_bonusStockCallingHurt)
            return false;
        const uint32_t lvl = (rdram && kVa_MAIN_uCurLevel != 0u) ? r32(rdram, kVa_MAIN_uCurLevel) : 0u;
        if (pal_is_bonus_level(lvl) && pal_pause_cat_frozen())
            return true;
        return bonusManaged(rdram) && pal_bonus_fail(lvl);
    }

    bool stockSyncInterceptBonusCrystal(uint8_t *rdram)
    {
        g_campaignDirty = true;
        const uint32_t lvl = (rdram && kVa_MAIN_uCurLevel != 0u) ? r32(rdram, kVa_MAIN_uCurLevel) : 0u;
        return bonusManaged(rdram) && pal_bonus_gem(lvl);
    }

    bool stockSyncInterceptBonusCrystalGhost(uint8_t *rdram)
    {
        return bonusManaged(rdram);
    }

    bool stockSyncOnBonusRetryButton(uint8_t *rdram, uint32_t btnMask, int *pressedOut)
    {
        if (!bonusManaged(rdram) || !g_bonusGroup.retryArmed || !pressedOut)
            return false;
        if (btnMask == 0x40u)
        {
            *pressedOut = 2;
            g_bonusGroup.retryArmed = false;
            return true;
        }
        if (btnMask == 0x10u)
        {
            *pressedOut = 0;
            return true;
        }
        return false;
    }

    bool stockSyncInterceptBonusPauseQuit(uint8_t *rdram)
    {
        if (!bonusManaged(rdram) || !g_bonusGroup.host)
            return false;
        g_bonusGroup.leaveRequested = true;
        g_bonusGroup.closingPause = true;
        if (kVa_GAMESTATE_pFSM != 0u)
        {
            const uint32_t fsm = r32(rdram, kVa_GAMESTATE_pFSM);
            if (validVa(fsm, 0x20u))
                w32(rdram, fsm + 0x10u, kFsmGameplay);
        }
        return true;
    }

    bool stockSyncOnScriptsUpdatePre(uint8_t *rdram, bool *catchingUpOut)
    {
        if (catchingUpOut)
            *catchingUpOut = false;
        if (currentRole() != 2 || !levelReady(rdram))
            return true;
        if (pal_host_pause_visible())
            return false;
        if (pal_bonus_host_started())
        {
            const uint32_t slot = findEntryScript(rdram);
            const uint32_t table = (kVa_AnimScripts != 0u) ? r32(rdram, kVa_AnimScripts) : 0u;
            if (slot != 0u && validVa(table, kAnimScriptStride) &&
                r32(rdram, slot + kScriptSlotRunningOff) != 0u)
            {
                const uint32_t idx = r32(rdram, slot + kScriptSlotIndexOff);
                const uint32_t addr = table + idx * kAnimScriptStride + kAnimScriptElapsedOff;
                if (idx < 128u && validVa(addr, 4u))
                {
                    wF32(rdram, addr, rF32(rdram, addr) + 1.0f);
                    if (catchingUpOut)
                        *catchingUpOut = true;
                }
            }
        }
        return true;
    }

    void stockSyncOnScriptsUpdatePost(uint8_t *rdram, bool catchingUp)
    {
        if (catchingUp && findEntryScript(rdram) == 0u)
        {
            const uint32_t lvl = (rdram && kVa_MAIN_uCurLevel != 0u) ? r32(rdram, kVa_MAIN_uCurLevel) : 0u;
            std::fprintf(stderr, "coop bonus sync: guest finished entry level=%u\n", lvl);
        }
    }

    bool stockSyncIsBonusEntryScriptActive(uint8_t *rdram)
    {
        return pal_bonus_active() && findEntryScript(rdram) != 0u;
    }

    void stockSyncOnTriggerActionSwitchPost(uint8_t *rdram, bool bonusEntry)
    {
        (void)rdram;
        if (bonusEntry)
            pal_bonus_chase_arm();
    }

    void stockSyncOnScriptCameraUpdatePre(uint8_t *rdram)
    {
        if (!rdram || kVa_SCRIPTS_eCameraType == 0u || kVa_CLOCK_VirtualWorldTimer == 0u ||
            kVa_SCRIPTS_fCamSlerpStartTime == 0u || kVa_SCRIPTS_fCamSlerpDuration == 0u)
            return;
        const uint32_t mode = r32(rdram, kVa_SCRIPTS_eCameraType);
        if (mode >= 3u && mode <= 5u && currentRole() == 2 && !pal_host_pause_visible() &&
            levelReady(rdram) && pal_bonus_host_started() && findEntryScript(rdram) != 0u)
        {
            const double now = rF64(rdram, kVa_CLOCK_VirtualWorldTimer + 0x10u);
            const float start = rF32(rdram, kVa_SCRIPTS_fCamSlerpStartTime);
            const float duration = rF32(rdram, kVa_SCRIPTS_fCamSlerpDuration);
            const float endThisFrame = static_cast<float>(now - duration - (mode == 4u ? 0.0 : 0.02));
            if (duration > 0.0f && std::isfinite(endThisFrame) && start > endThisFrame)
                wF32(rdram, kVa_SCRIPTS_fCamSlerpStartTime, endThisFrame);
        }
    }

    bool stockSyncTryDrawRemoteDialogue(uint8_t *rdram, void (*drawStock)(void))
    {
        g_rdram = rdram;
        if (currentRole() != 2 || !drawStock || !rdram || kVa_MAIN_uCurLevel == 0u)
            return false;
        const uint32_t curLvl = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t curRoom = (kVa_LEVEL_nActiveSection != 0u) ? r32(rdram, kVa_LEVEL_nActiveSection) : 0u;
        uint32_t dlgAttempt = 0u;
        if (!computeDialogueVisit(rdram, curLvl, curRoom, dlgAttempt))
            return false;
        return pal_dialogue_draw(drawStock, pal_boss_local_dialogue());
    }

    bool stockSyncOnDialogueButton(uint8_t *rdram, uint32_t port, uint32_t btnMask, uint32_t mode, int *outPressed)
    {
        g_rdram = rdram;
        if (port == 0u && btnMask == 0x40u && mode == 2u && pal_boss_confirm_dialogue())
        {
            if (outPressed)
                *outPressed = 1;
            return true;
        }
        if (port == 0u && mode == 2u && pal_dialogue_synced() && pal_boss_local_dialogue())
        {
            if (outPressed)
                *outPressed = 0;
            return true;
        }
        return false;
    }

    void stockSyncOnBossInit(uint8_t *rdram)
    {
        g_rdram = rdram;
        pal_boss_on_init();
    }

    void stockSyncOnBossCommsEnqueue(uint8_t *rdram, PalBossCommsKind kind, uint32_t text, uint32_t mode,
                                     uint32_t portrait, uint32_t audio, bool accepted)
    {
        g_rdram = rdram;
        pal_boss_on_comms_enqueue(kind, text, mode, portrait, audio, accepted);
    }

    bool stockSyncOnBossDialogueUpdatePre(uint8_t *rdram)
    {
        g_rdram = rdram;
        return pal_boss_on_dialogue_update_pre();
    }

    void stockSyncOnBossDialogueUpdatePost(uint8_t *rdram, bool closing)
    {
        g_rdram = rdram;
        pal_boss_on_dialogue_update_post(closing);
    }

    void stockSyncOnBossStepPre(uint8_t *rdram, PalBossStepFrame *st)
    {
        g_rdram = rdram;
        pal_boss_on_step_pre(st);
    }

    void stockSyncOnBossStepPost(uint8_t *rdram, const PalBossStepFrame *st)
    {
        g_rdram = rdram;
        pal_boss_on_step_post(st);
    }

    void stockSyncOnBossSpinAdvancePre(uint8_t *rdram, float speed)
    {
        g_rdram = rdram;
        pal_boss_on_spin_advance_pre(speed);
    }

    void stockSyncOnBossSpinMatrixPre(uint8_t *rdram)
    {
        g_rdram = rdram;
        pal_boss_on_spin_matrix_pre();
    }

    void stockSyncOnBossSweepUpdatePre(uint8_t *rdram, float delta, bool starting)
    {
        g_rdram = rdram;
        pal_boss_on_sweep_update_pre(delta, starting);
    }

    bool stockSyncOnBossPhasePre(uint8_t *rdram, PalBossPhaseCaller caller, uint32_t phase, PalBossPhaseFrame *st)
    {
        g_rdram = rdram;
        return pal_boss_on_phase_pre(caller, phase, st);
    }

    void stockSyncOnBossPhasePost(uint8_t *rdram, const PalBossPhaseFrame *st, bool accepted)
    {
        g_rdram = rdram;
        pal_boss_on_phase_post(st, accepted);
    }

    bool stockSyncInterceptBossPalmWindup(uint8_t *rdram)
    {
        g_rdram = rdram;
        return pal_boss_intercept_palm_windup();
    }

    void stockSyncOnBossBarragePre(uint8_t *rdram, PalBossBarrageFrame *st)
    {
        g_rdram = rdram;
        pal_boss_on_barrage_pre(st);
    }

    void stockSyncOnBossBarragePost(uint8_t *rdram, const PalBossBarrageFrame *st)
    {
        g_rdram = rdram;
        pal_boss_on_barrage_post(st);
    }

    void stockSyncOnBossProjectilePre(uint8_t *rdram, PalBossProjectileFrame *st)
    {
        g_rdram = rdram;
        pal_boss_on_projectile_pre(st);
    }

    void stockSyncOnBossProjectilePost(uint8_t *rdram, const PalBossProjectileFrame *st)
    {
        g_rdram = rdram;
        pal_boss_on_projectile_post(st);
    }

    void stockSyncOnBossSupplyTickPre(uint8_t *rdram, PalBossSupplyTickFrame *st)
    {
        g_rdram = rdram;
        pal_boss_supply_tick_pre(st);
    }

    void stockSyncOnBossSupplyTickPost(uint8_t *rdram, const PalBossSupplyTickFrame *st)
    {
        g_rdram = rdram;
        pal_boss_supply_tick_post(st);
    }

        static bool hubEdgeBlocked(const uint8_t *rdram, uint32_t nodeId, uint32_t edgeIdx)
        {
            if (kVa_HUB_NodeBlocks == 0u)
                return false;
            for (uint32_t i = 0u; i < 2u; ++i)
            {
                const uint32_t blockVa = kVa_HUB_NodeBlocks + i * 12u;
                if (r32(rdram, blockVa) == nodeId && r32(rdram, blockVa + 4u) == edgeIdx && r32(rdram, blockVa + 8u) != 0u)
                    return true;
            }
            return false;
        }

        static PalHouseDirection computeHouseRouteDirection(const uint8_t *rdram, uint32_t current, uint32_t target)
        {
            if (current >= PAL_HOUSE_NODE_COUNT || target >= PAL_HOUSE_NODE_COUNT || current == target)
                return PAL_HOUSE_NO_DIRECTION;
            if (kVa_PLAYERPATH_pData == 0u || kVa_PLAYERPATH_pStartPoints == 0u || kVa_HUB_Nodes == 0u)
                return PAL_HOUSE_NO_DIRECTION;
            const uint32_t dataPtr = r32(rdram, kVa_PLAYERPATH_pData);
            const uint32_t startsPtr = r32(rdram, kVa_PLAYERPATH_pStartPoints);
            if (!validVa(dataPtr, 0x20u) || !validVa(startsPtr, 0x20u))
                return PAL_HOUSE_NO_DIRECTION;
            const uint32_t count = r32(rdram, dataPtr + 0x10u);
            if (count == 0u || count > 256u)
                return PAL_HOUSE_NO_DIRECTION;

            uint16_t pathByStart[256];
            std::memset(pathByStart, 0xFF, sizeof(pathByStart));
            for (uint32_t i = 0u; i < count; ++i)
            {
                const uint32_t entry = startsPtr + i * 0x14u;
                const uint8_t startId = r8(rdram, entry + 0x0Fu);
                pathByStart[startId] = r16(rdram, entry);
            }

            PalHouseNode nodes[PAL_HOUSE_NODE_COUNT]{};
            struct Endpoint { uint32_t node, edge, start, path; };
            Endpoint endpoints[PAL_HOUSE_NODE_COUNT * PAL_HOUSE_EDGE_COUNT]{};
            uint32_t endpointCount = 0u;
            for (uint32_t i = 0u; i < PAL_HOUSE_NODE_COUNT; ++i)
            {
                const uint32_t nodeVa = kVa_HUB_Nodes + i * kHubNodeStride;
                const uint32_t id = r32(rdram, nodeVa);
                const uint32_t edges = r32(rdram, nodeVa + 0x1Cu);
                if (id >= PAL_HOUSE_NODE_COUNT || edges > PAL_HOUSE_EDGE_COUNT)
                    continue;
                for (uint32_t j = 0u; j < edges; ++j)
                {
                    const uint32_t linkVa = nodeVa + 4u + 8u * j;
                    const uint32_t start = r32(rdram, linkVa);
                    const uint32_t dir = r32(rdram, linkVa + 4u);
                    if (start >= 256u || pathByStart[start] == 0xFFFFu || dir > PAL_HOUSE_DOWN)
                        continue;
                    const uint32_t edge = nodes[id].edge_count;
                    if (edge >= PAL_HOUSE_EDGE_COUNT)
                        continue;
                    nodes[id].edge_count++;
                    nodes[id].edges[edge] = PalHouseEdge{
                        PAL_HOUSE_NODE_COUNT,
                        static_cast<PalHouseDirection>(dir),
                        hubEdgeBlocked(rdram, id, j)};
                    endpoints[endpointCount++] = Endpoint{id, edge, start, pathByStart[start]};
                }
            }
            for (uint32_t i = 0u; i < endpointCount; ++i)
            {
                const Endpoint a = endpoints[i];
                for (uint32_t j = i + 1u; j < endpointCount; ++j)
                {
                    const Endpoint b = endpoints[j];
                    if (a.path != b.path || a.start == b.start || a.node == b.node)
                        continue;
                    nodes[a.node].edges[a.edge].destination = b.node;
                    nodes[b.node].edges[b.edge].destination = a.node;
                    break;
                }
            }
            return pal_house_next_direction(nodes, current, target);
        }

    namespace
    {
        struct PortalRequest
        {
            uint32_t sequence = 0u, enteredLevel = 0u, room = 0u, node = PAL_HOUSE_NODE_COUNT, descriptor = 0u;
        };

        // Xbox pending_portal: when the host started in a level, follow its level directly carrying the room;
        // for a lobby guest, the host's House frame names the visit it confirmed (location + 1) and node.
        PortalRequest pendingPortal(const uint8_t *rdram)
        {
            unsigned seq = 0u, level = 0u, room = 0u;
            if (!rdram || !coopReadHostLocation(seq, level, room) || kVa_HUB_NodeAssociations == 0u)
                return {};
            const bool hostInLevel = coopHostStartedInLevel();
            uint32_t visit = seq, targetNode = PAL_HOUSE_NODE_COUNT;
            if (!hostInLevel)
            {
                if (level != kHouseLevel || !g_houseHostPoseValid ||
                    g_houseHostPose.portal_visit != seq + 1u || g_houseHostPose.follow_node == 0u ||
                    g_houseHostPose.follow_node > PAL_HOUSE_NODE_COUNT)
                    return {};
                visit = g_houseHostPose.portal_visit;
                targetNode = g_houseHostPose.follow_node - 1u;
            }
            else if (level == kHouseLevel)
            {
                return {};
            }
            if (visit <= coopGuestConsumedVisit())
                return {};
            for (uint32_t i = 0u; i < PAL_HOUSE_NODE_COUNT; ++i)
            {
                const uint32_t row = kVa_HUB_NodeAssociations + i * kHubNodeStride;
                const uint32_t node = r32(rdram, row), rowLevel = r32(rdram, row + 4u);
                if (node < PAL_HOUSE_NODE_COUNT && rowLevel >= 3u && rowLevel < kLevelCount &&
                    (!hostInLevel ? node == targetNode : rowLevel == level))
                    return {visit, rowLevel, room, node, row};
            }
            return {};
        }

        uint32_t currentHubNode(const uint8_t *rdram)
        {
            return kVa_HUB_pCurrentNode != 0u ? hubNodeId(rdram, r32(rdram, kVa_HUB_pCurrentNode)) : PAL_HOUSE_NODE_COUNT;
        }

        bool guestInHouse(const uint8_t *rdram)
        {
            return rdram && currentRole() == 2 && kVa_MAIN_uCurLevel != 0u && r32(rdram, kVa_MAIN_uCurLevel) == kHouseLevel;
        }
    }

    void stockSyncBeforeHubUpdate(uint8_t *rdram)
    {
        g_hubStateBefore = kVa_HUB_State != 0u ? r32(rdram, kVa_HUB_State) : 0u;
        g_hubUnlockedFlags = g_hubLockedBits = 0u;
        // Xbox __wrap_hle_HUB_UpdateStates: authorize only the host's portal during the guest's stock tick.
        if (!guestInHouse(rdram) || !levelReady(rdram) || g_hubStateBefore < kHubWaitingState ||
            g_hubStateBefore > kHubConfirmState)
            return;
        const PortalRequest request = pendingPortal(rdram);
        if (!request.sequence || currentHubNode(rdram) != request.node)
            return;
        g_hubUnlockedFlags = request.descriptor + kPortalFlagsOff;
        g_hubLockedBits = r32(rdram, g_hubUnlockedFlags) & kPortalLockFlags;
        w32(rdram, g_hubUnlockedFlags, r32(rdram, g_hubUnlockedFlags) & ~kPortalLockFlags);
    }

    void stockSyncOnHubUpdate(uint8_t *rdram, PS2Runtime &runtime)
    {
        g_rdram = rdram;
        g_runtime = &runtime;
        if (g_hubUnlockedFlags)
            w32(rdram, g_hubUnlockedFlags, (r32(rdram, g_hubUnlockedFlags) & ~kPortalLockFlags) | g_hubLockedBits);
        g_hubUnlockedFlags = g_hubLockedBits = 0u;
        if (currentRole() == 1 && kVa_MAIN_uCurLevel != 0u && r32(rdram, kVa_MAIN_uCurLevel) == kHouseLevel &&
            levelReady(rdram) && g_hubStateBefore == kHubConfirmState && kVa_HUB_State != 0u &&
            r32(rdram, kVa_HUB_State) == kHubEnteringState && coopHostHouseVisit() != 0u)
        {
            // Authorize the animation on the Yes edge; the location still describes the House.
            g_confirmedPortalVisit = coopHostHouseVisit() + 1u;
            syncHubPoseWire(rdram, 1, kHouseLevel);
        }
        g_guestAtHostNode = stockSyncIsGuestAtHostNode(rdram);
    }

    // Xbox __wrap_sub_0011EE30 (PAD_GetAnalogXY from the House waiting/walking handlers): a guest follows via
    // stock House paths, never via local input or a position write. Returns true to zero the stick.
    bool stockSyncHouseStick(uint8_t *rdram, bool waiting)
    {
        if (!guestInHouse(rdram))
            return false;
        g_houseRouting = PAL_HOUSE_NO_DIRECTION;
        if (!waiting || kVa_HUB_State == 0u || r32(rdram, kVa_HUB_State) != kHubWaitingState)
            return true;
        const PortalRequest request = pendingPortal(rdram);
        if (request.sequence || g_houseHasFollowNode)
            g_houseRouting = computeHouseRouteDirection(rdram, currentHubNode(rdram),
                                                        request.sequence ? request.node : g_houseFollowTargetNode);
        if (g_houseRouting != PAL_HOUSE_NO_DIRECTION && request.sequence && g_reportedPortalRoute != request.sequence)
        {
            g_reportedPortalRoute = request.sequence;
            std::fprintf(stderr, "CITH Co-op: guest following House route to portal\n");
        }
        return true;
    }

    // Xbox house_route_button and the PORTAL_OPEN / PORTAL_YES / PORTAL_NO queries for a guest. Returns -1 to
    // leave the stock answer, else the pressed state (a guest's own Open/Yes away from the host's portal is 0).
    int stockSyncHouseButton(uint8_t *rdram, StockHouseSite site, uint32_t mask)
    {
        if (!guestInHouse(rdram))
            return -1;
        if (site == StockHouseSite::Waiting || site == StockHouseSite::Walking)
        {
            static const uint32_t kMasks[] = {0x8000u, 0x2000u, 0x1000u, 0x4000u}; // left, right, up, down
            for (unsigned i = 0u; i < 4u; ++i)
                if (kMasks[i] == mask)
                    return site == StockHouseSite::Waiting && g_houseRouting == static_cast<PalHouseDirection>(i) ? 1 : 0;
        }
        const bool open = site == StockHouseSite::Waiting && mask == 0x40u;
        const bool yes = site == StockHouseSite::Confirm && mask == 0x40u;
        const bool no = site == StockHouseSite::Confirm && mask == 0x10u;
        if (!open && !yes && !no)
            return -1;
        const PortalRequest request = pendingPortal(rdram);
        const uint32_t seq = currentHubNode(rdram) == request.node ? request.sequence : 0u;
        if (no)
            return seq ? 0 : -1;
        if (!seq)
        {
            if (!g_reportedPortalBlock)
            {
                g_reportedPortalBlock = true;
                std::fprintf(stderr, "CITH Co-op: blocked local guest portal input\n");
            }
            return 0;
        }
        if (yes)
        {
            if (coopGuestConsumedVisit() == 0u && coopHostStartedInLevel() && request.room != 0u)
                stockSyncLateJoinArm(request.enteredLevel, request.room);
            coopGuestConsumeVisit(seq);
            std::fprintf(stderr, "CITH Co-op: guest accepted PAL level %u sequence %u\n", request.enteredLevel, seq);
        }
        return 1;
    }

    // Xbox (pal-finish.c, sub_00048380): after a shared level a guest returning to the House through the door
    // does not get the automatic save prompt; otherwise the guest saves like anyone else.
    bool stockSyncSkipGuestAutoSave()
    {
        if (!g_rdram || kVa_MAIN_uCurLevel == 0u || kVa_LEVELEXIT_eExitState == 0u)
            return false;
        const uint32_t curLvl = r32(g_rdram, kVa_MAIN_uCurLevel);
        const uint32_t exitState = r32(g_rdram, kVa_LEVELEXIT_eExitState);
        const uint16_t finished = (kVa_savegamedata != 0u) ? r16(g_rdram, kVa_savegamedata + kSaveFinishedLevelOff) : 0u;
        return pal_finish_should_skip_guest_autosave(curLvl, exitState, finished);
    }

} // namespace cith

// =========================================================================
// extern "C" Stock Bridges Required by Shared coop/*.c Modules (CITH_TARGET_PS2)
// =========================================================================

using namespace cith;
using namespace cith_ps2_addrs;

extern "C"
{
    uint8_t *pal_campaign_stock_savegame_base(void)
    {
        return (g_rdram && kVa_savegamedata != 0u) ? (g_rdram + (kVa_savegamedata & PS2_RAM_MASK)) : nullptr;
    }

    bool pal_magic_stock_allow_life_mirror(void)
    {
        if (currentRole() != 2 || !g_rdram)
            return false;
        const uint32_t lvl = (kVa_MAIN_uCurLevel != 0u) ? r32(g_rdram, kVa_MAIN_uCurLevel) : 0u;
        if (lvl == kHouseLevel)
            return true;
        return (kVa_Player == 0u || r32(g_rdram, kVa_Player + kPlayerDamagePhaseOff) < 2u);
    }

    bool pal_magic_live_actor(uint32_t actor, PalMagicKey *out)
    {
        if (!g_rdram || !validVa(actor, 0x100u) || kVa_MAIN_uCurLevel == 0u)
            return false;
        // Xbox pal_magic_live_actor: only an actor that is still in the active pickup list is live. One the game
        // already collected (moved to the dead list) is not, even while our cache still names it.
        if (!listContains(g_rdram, kVa_PICKUP_pLiveList, actor))
            return false;
        const uint32_t lvl = r32(g_rdram, kVa_MAIN_uCurLevel);
        const uint32_t room = (kVa_LEVEL_nActiveSection != 0u) ? r32(g_rdram, kVa_LEVEL_nActiveSection) : 0u;
        if (!inCampaignPlayableLevel(lvl, room))
            return false;
        const uint16_t id = r16(g_rdram, actor + kEntityIdOff);
        const uint32_t subtype = r16(g_rdram, actor + kEntitySubtypeOff);
        const uint32_t idx = (static_cast<uint32_t>(id & 15u) * 512u) + (static_cast<uint32_t>(id) >> 4);
        if (!pal_pickup_shared_subtype(subtype) || (id & 15u) != room || idx >= g_livePickups.size())
            return false;
        if (g_livePickups[idx].actor != actor)
            return false;
        if (out)
            *out = g_livePickups[idx].key;
        return true;
    }

    // Xbox pal-magic-stock.c: three banks with two bits per placement. Persistent per-level bits
    // (savegamedata), the restart snapshot (SAVEGAME_CreateRestartPointSnapshot copies them to `snapshot`)
    // and SAVEGAME_EntityData_AtStartOfLevel. PICKUP_Collect_Life writes a heart only into the last two,
    // so hearts come back on the next visit, as on Xbox.
    bool pal_magic_stock_has(PalMagicKey key)
    {
        if (!g_rdram || kVa_savegamedata == 0u || !pal_pickup_shared_subtype(key.subtype) ||
            !validBitmapKey(key.level, key.id))
            return false;
        uint32_t off = 0u;
        uint8_t mask = 0u;
        bitmapSlot(key.level, key.id, off, mask);
        if ((r8(g_rdram, kVa_savegamedata + off) & mask) != 0u)
            return true;
        if (key.subtype != PAL_PICKUP_HEART || kVa_SAVEGAME_EntityData_AtStartOfLevel == 0u ||
            kVa_MAIN_uCurLevel == 0u || r32(g_rdram, kVa_MAIN_uCurLevel) != key.level)
            return false;
        const uint32_t slot = (static_cast<uint32_t>(key.id & 15u) * 512u) + (static_cast<uint32_t>(key.id) >> 4);
        return (r8(g_rdram, kVa_SAVEGAME_EntityData_AtStartOfLevel + (slot >> 2)) & mask) != 0u;
    }

    bool pal_magic_stock_apply(PalMagicKey key, bool award)
    {
        if (!g_rdram || kVa_savegamedata == 0u || !pal_pickup_shared_subtype(key.subtype) ||
            !validBitmapKey(key.level, key.id))
            return false;
        uint32_t off = 0u;
        uint8_t mask = 0u;
        bitmapSlot(key.level, key.id, off, mask);
        if (key.subtype == PAL_PICKUP_HEART)
        {
            if (kVa_SAVEGAME_EntityData_AtStartOfLevel == 0u || kVa_snapshot == 0u || kVa_MAIN_uCurLevel == 0u ||
                r32(g_rdram, kVa_MAIN_uCurLevel) != key.level)
                return false;
            const uint32_t slot = (static_cast<uint32_t>(key.id & 15u) * 512u) + (static_cast<uint32_t>(key.id) >> 4);
            const uint32_t current = kVa_SAVEGAME_EntityData_AtStartOfLevel + (slot >> 2);
            const uint32_t checkpoint = kVa_snapshot + (slot >> 2);
            const bool fresh = (r8(g_rdram, current) & mask) == 0u;
            w8(g_rdram, current, static_cast<uint8_t>(r8(g_rdram, current) | mask));
            w8(g_rdram, checkpoint, static_cast<uint8_t>(r8(g_rdram, checkpoint) | mask));
            return fresh;
        }
        const uint8_t before = r8(g_rdram, kVa_savegamedata + off);
        if ((before & mask) != 0u)
            return false;
        w8(g_rdram, kVa_savegamedata + off, static_cast<uint8_t>(before | mask));
        if (award)
        {
            if (key.subtype == PAL_PICKUP_CLAPPER)
                pal_magic_stock_set_clappers(key.level, pal_magic_stock_clappers(key.level) + 1u);
            else
                pal_magic_stock_set_score(key.level, pal_magic_stock_score(key.level) + pal_magic_stock_value(key));
        }
        return true;
    }

    unsigned pal_magic_stock_score(unsigned level)
    {
        if (!g_rdram || kVa_savegamedata == 0u || level >= kLevelCount)
            return 0u;
        return r16(g_rdram, kVa_savegamedata + kSaveLevelRecBaseOff + level * kSaveLevelRecStride + kSaveMagicOff);
    }

    void pal_magic_stock_set_score(unsigned level, unsigned total)
    {
        if (!g_rdram || kVa_savegamedata == 0u || level < 3u || level >= kLevelCount)
            return;
        w16(g_rdram, kVa_savegamedata + kSaveLevelRecBaseOff + level * kSaveLevelRecStride + kSaveMagicOff,
            static_cast<uint16_t>(total));
        if (kVa_MAIN_uCurLevel != 0u && kVa_MAINHUD_uMagicCollected != 0u && r32(g_rdram, kVa_MAIN_uCurLevel) == level)
            w32(g_rdram, kVa_MAINHUD_uMagicCollected, total);
    }

    unsigned pal_magic_stock_value(PalMagicKey key)
    {
        if (!g_rdram || kVa_PICKUP_uMagicValues == 0u || key.subtype >= 4u)
            return 0u;
        return r16(g_rdram, kVa_PICKUP_uMagicValues + 2u * key.subtype);
    }

    unsigned pal_magic_stock_clappers(unsigned level)
    {
        if (!g_rdram || kVa_savegamedata == 0u || level >= kLevelCount)
            return 0u;
        return r16(g_rdram, kVa_savegamedata + kSaveLevelRecBaseOff + level * kSaveLevelRecStride + kSaveClapperOff);
    }

    void pal_magic_stock_set_clappers(unsigned level, unsigned total)
    {
        if (!g_rdram || kVa_savegamedata == 0u || level < 3u || level >= kLevelCount)
            return;
        w16(g_rdram, kVa_savegamedata + kSaveLevelRecBaseOff + level * kSaveLevelRecStride + kSaveClapperOff,
            static_cast<uint16_t>(total));
        if (kVa_MAIN_uCurLevel != 0u && kVa_MAINHUD_uClappersCollected != 0u && r32(g_rdram, kVa_MAIN_uCurLevel) == level)
            w32(g_rdram, kVa_MAINHUD_uClappersCollected, total);
    }

    // Xbox pal-magic-stock.c: the lives target is the shared count as it is (0 is a real value), and
    // only the Player's two counters are written; the save copy is stock's business.
    unsigned pal_magic_stock_lives(void)
    {
        if (!g_rdram || kVa_Player == 0u)
            return 0u;
        const unsigned v = r8(g_rdram, kVa_Player + kPlayerTargetLivesOff);
        return v <= PAL_TEAM_LIVES_MAX ? v : 0u;
    }

    void pal_magic_stock_set_lives(unsigned lives)
    {
        if (!g_rdram || kVa_Player == 0u)
            return;
        if (lives > PAL_TEAM_LIVES_MAX)
            lives = PAL_TEAM_LIVES_MAX;
        // Each stock heart already flying into the HUD increments its visible number on arrival.
        unsigned flying = 0u;
        for (unsigned i = 0u; i < 3u; ++i)
            flying += (heartFlightSlot(g_rdram, i) != 0u) ? 1u : 0u;
        w8(g_rdram, kVa_Player + kPlayerTargetLivesOff, static_cast<uint8_t>(lives));
        w8(g_rdram, kVa_Player + kPlayerLivesOff, static_cast<uint8_t>(lives >= flying ? (lives - flying) : 0u));
    }

    void pal_magic_stock_finish_heart_flights(void)
    {
        // A team wipe spends the accepted life count, not the HUD's in-flight count. -1.0 marks a free
        // HUDPICKUP slot (HUDPICKUP_Collect takes the first one whose timer is below 0), as on Xbox.
        if (!g_rdram)
            return;
        for (unsigned i = 0u; i < 3u; ++i)
        {
            const uint32_t flight = heartFlightSlot(g_rdram, i);
            if (!flight)
                continue;
            wF32(g_rdram, flight + 0x04u, -1.0f);
            w32(g_rdram, flight + 0x24u, 0u);
        }
        if (kVa_Player != 0u)
            w8(g_rdram, kVa_Player + kPlayerLivesOff, static_cast<uint8_t>(pal_magic_stock_lives()));
    }

    bool pal_magic_stock_remove(PalMagicKey key)
    {
        if (!g_rdram || !pal_magic_stock_has(key) || kVa_MAIN_uCurLevel == 0u)
            return false;
        const uint32_t lvl = r32(g_rdram, kVa_MAIN_uCurLevel);
        const uint32_t room = (kVa_LEVEL_nActiveSection != 0u) ? r32(g_rdram, kVa_LEVEL_nActiveSection) : 0u;
        if (key.level != lvl || (key.id & 15u) != room)
            return false;
        const uint32_t idx = (static_cast<uint32_t>(key.id & 15u) * 512u) + (static_cast<uint32_t>(key.id) >> 4);
        if (idx >= g_livePickups.size())
            return false;
        const uint32_t actor = g_livePickups[idx].actor;
        // Xbox pal_magic_stock_remove: retire only the live actor that still carries this key.
        PalMagicKey active{};
        if (!actor || !pal_magic_live_actor(actor, &active) || active.level != key.level || active.id != key.id ||
            active.subtype != key.subtype)
            return false;
        g_livePickups[idx].actor = 0u;
        const uint32_t attached = r32(g_rdram, actor + 0x1B8u);
        if (validVa(attached, 0x20u))
            w32(g_rdram, attached + 0x1Cu, r32(g_rdram, attached + 0x1Cu) & ~8u);
        retireActorFromLists(g_rdram, actor, kVa_PICKUP_pLiveList, kVa_PICKUP_pDeadList);
        return true;
    }

    void pal_magic_stock_sweep_box_children(void)
    {
        for (size_t i = 0u; i < g_livePickups.size(); ++i)
            if (g_livePickups[i].actor != 0u && g_livePickups[i].boxChild)
                (void)pal_magic_stock_remove(g_livePickups[i].key);
    }

    void pal_team_stock_position(float position[3])
    {
        if (!position)
            return;
        if (!g_rdram || kVa_Player == 0u)
        {
            position[0] = position[1] = position[2] = 0.0f;
            return;
        }
        std::memcpy(position, g_rdram + ((kVa_Player + kPlayerPosOff) & PS2_RAM_MASK), 3u * sizeof(float));
    }

    unsigned pal_team_stock_lives(void)
    {
        return pal_magic_stock_lives();
    }

    bool pal_team_stock_can_revive(void)
    {
        // Xbox: gameplay() and neither locked input (DYNAM_bIgnorePad = Xbox 0x262E18) nor a tube ride.
        if (!g_rdram || kVa_MAIN_uCurLevel == 0u)
            return false;
        const uint32_t lvl = r32(g_rdram, kVa_MAIN_uCurLevel);
        return lvl >= 3u && lvl < kLevelCount && teamGameplay(g_rdram) &&
               !(kVa_DYNAM_bIgnorePad != 0u && r32(g_rdram, kVa_DYNAM_bIgnorePad)) &&
               !(kVa_TELEPORTER_bActive != 0u && r32(g_rdram, kVa_TELEPORTER_bActive));
    }

    bool pal_team_stock_float_pose(void)
    {
        return g_rdram && g_level >= 3u && g_level < kLevelCount && pal_team_hold_cat(g_level, g_room);
    }

    // Xbox pal_team_stock_rail_progress, 1:1 on the Player's rail cursor (Xbox CAT_MATRIX-relative layout).
    bool pal_team_stock_rail_progress(const float target[3], PalTeamRailProgress *out)
    {
        if (!g_rdram || !out || !target || kVa_Player == 0u || !std::isfinite(target[0]) ||
            !std::isfinite(target[1]) || !std::isfinite(target[2]))
            return false;
        const uint32_t cursor = kVa_Player + kPlayerRailCursorOff;
        const uint32_t path = r32(g_rdram, kVa_Player + kPlayerRailPathOff);
        if (!validVa(path, kPathPointsOff) || !r32(g_rdram, cursor) || !r32(g_rdram, cursor + 4u))
            return false;
        if (r8(g_rdram, path + kRailPathKindOff) == kFallRail)
            return false;
        const uint32_t base = path + kPathPointsOff;
        const unsigned count = r32(g_rdram, path) & 0xFFFFu;
        const uint32_t first = r32(g_rdram, cursor);
        if (first < base || (first - base) % kPathPointSize || r32(g_rdram, cursor + 4u) != first + kPathPointSize)
            return false;
        const unsigned current = (first - base) / kPathPointSize;
        const float fraction = rF32(g_rdram, cursor + kRailFractionOff);
        if (current + 1u >= count || !(fraction >= 0.0f && fraction <= 1.0f) ||
            !validVa(base, (count + 0u) * kPathPointSize))
            return false;

        float walked = 0.0f, local = 0.0f, best = 0.0f, bestError = INFINITY;
        for (unsigned i = 0u; i + 1u < count; ++i)
        {
            float a[3]{}, b[3]{};
            readPoint(g_rdram, base + i * kPathPointSize, a);
            readPoint(g_rdram, base + (i + 1u) * kPathPointSize, b);
            const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
            const float xz = square(dx) + square(dz), length = std::sqrt(xz + square(dy));
            if (!std::isfinite(length))
                return false;
            if (i == current)
                local = walked + fraction * length;
            if (xz > 1.0f)
            {
                const float dot = (target[0] - a[0]) * dx + (target[2] - a[2]) * dz;
                const float t = std::max(0.0f, std::min(1.0f, dot / xz));
                const float lateral = square(target[0] - a[0] - t * dx) + square(target[2] - a[2] - t * dz);
                const float height = target[1] - a[1] - t * dy;
                // A target above a different floor uses the camera bearing, not this rail.
                const float error = lateral + square(height);
                if (lateral <= square(750.0f) && height >= -500.0f && height <= 1900.0f && error < bestError)
                {
                    best = walked + t * length;
                    bestError = error;
                }
            }
            walked += length;
        }
        if (!std::isfinite(bestError))
            return false;
        *out = PalTeamRailProgress{r32(g_rdram, cursor + kRailIdOff), local, best,
                                   railScreenSign(g_rdram) < 0.0f ? -1 : 1};
        return true;
    }

    int pal_team_stock_rail_direction(const float target[3])
    {
        PalTeamRailProgress progress{};
        if (!pal_team_stock_rail_progress(target, &progress))
            return 0;
        const float delta = progress.target - progress.local;
        if (std::fabs(delta) < 400.0f)
            return 0;
        return (delta > 0.0f ? 1 : -1) * progress.input_sign;
    }

    void pal_team_stock_revive(void)
    {
        if (!g_rdram || kVa_Player == 0u)
            return;
        // Xbox pal_team_stock_revive: the revived Cat returns with an empty cake plate (HP and HUD HP 0).
        // PLAYER_HurtPlayer_NO_INVULNERABLE only kills when the health target is already 0, so the next hit downs it.
        w8(g_rdram, kVa_Player + kPlayerHealthOff, 0u);
        w8(g_rdram, kVa_Player + kPlayerTargetHealthOff, 0u);
        // Xbox pal_team_stock_revive: the revived Cat gets the stock hit blink (phase 1, hit timer).
        w32(g_rdram, kVa_Player + kPlayerDamagePhaseOff, 1u);
        wF32(g_rdram, kVa_Player + kPlayerDamageTimerOff, kPlayerHitTimerStock);
        // Leave the rescue float. Like the Xbox revive clearing stale contacts, drop the fall
        // momentum and contact list gathered before the Down so the Cat resumes from the bubble.
        releaseFloatPose(g_rdram);
        if (g_runtime && g_callGuest4 && kVa_DYNAM_SoftResetPlayer != 0u)
            (void)g_callGuest4(*g_runtime, kVa_DYNAM_SoftResetPlayer, kVa_Player, 0u, 0u, 0u);
        // Xbox: rebind onto the nearest non-fall rail so a bubble popped off-rail or over a
        // fall rail does not stay glued to a stale cursor.
        if (g_runtime)
        {
            float position[3];
            readPoint(g_rdram, kVa_Player + kPlayerPosOff, position);
            bindNearestRail(*g_runtime, g_rdram, position);
        }
    }

    void pal_team_stock_wipe(int lives_after, unsigned marker, unsigned room)
    {
        // Xbox pal_team_stock_wipe, 1:1: each game runs the stock death (PLAYER_KillPlayer = Xbox CatSpendLife),
        // the host supplies the final shared count. The stock death animation then ends in the death restart
        // (LVLEXIT state 11) or, with no life left, in the stock game over.
        if (!g_rdram || kVa_Player == 0u || !g_runtime || !g_callGuest4 || kVa_PLAYER_KillPlayer == 0u)
            return;
        pal_magic_stock_finish_heart_flights();
        pal_magic_sync_team_wipe();
        pal_key_team_wipe();
        pal_switch_reset_room_applied();
        if (lives_after >= 0)
        {
            const uint8_t before = static_cast<uint8_t>(lives_after < INT8_MAX ? lives_after + 1 : INT8_MAX);
            w8(g_rdram, kVa_Player + kPlayerLivesOff, before);
            w8(g_rdram, kVa_Player + kPlayerTargetLivesOff, before);
        }
        g_teamWipeKill = true;
        g_callGuest4(*g_runtime, kVa_PLAYER_KillPlayer, 0u, 0u, 0u, 0u);
        g_teamWipeKill = false;
        if (lives_after >= 0)
        {
            w8(g_rdram, kVa_Player + kPlayerLivesOff, static_cast<uint8_t>(lives_after));
            w8(g_rdram, kVa_Player + kPlayerTargetLivesOff, static_cast<uint8_t>(lives_after));
        }
        const uint32_t curLvl = kVa_MAIN_uCurLevel != 0u ? r32(g_rdram, kVa_MAIN_uCurLevel) : 0u;
        if (marker && room < 8u && pal_team_stock_lives() && r32(g_rdram, kVa_Player + kPlayerDamagePhaseOff) == 2u)
        {
            g_wipeLevel = curLvl;
            g_wipeMarker = marker;
            g_wipeRoom = room;
        }
        std::fprintf(stderr, "[CITH-STOCK] team wipe level=%u room=%u marker=%u lives=%d\n", curLvl, room, marker,
                     lives_after);
    }

    void pal_team_stock_clear_wipe(void)
    {
        g_wipeLevel = g_wipeMarker = g_wipeRoom = 0u;
    }

    bool pal_enemy_authored_combat(uint32_t actor, PalEnemyIdentity *out)
    {
        if (!g_rdram || !out || !validVa(actor, 0x210u))
            return false;
        if (r16(g_rdram, actor + kEntityTypeOff) != kEnemyKindCombat)
            return false;
        const uint16_t id = r16(g_rdram, actor + kEntityIdOff);
        if ((id >> 4) == 0u || (id >> 4) >= kMaxIdsPerRoom)
            return false;
        const uint16_t room = entityRoomFromId(id);
        const uint16_t model = r16(g_rdram, actor + kEntitySubtypeOff);
        if (room >= kMaxRooms || !pal_enemy_combat_model(model))
            return false;
        if (kVa_CREATION_pObjectEntries == 0u)
            return false;
        const uint32_t base = r32(g_rdram, kVa_CREATION_pObjectEntries);
        const uint32_t entry = r32(g_rdram, actor + kEnemyPlacementOff);
        if (base == 0u || entry == 0u || entry < base || (entry - base) >= 0x200000u)
            return false;
        out->placement = entry - base;
        out->room = room;
        out->model = model;
        out->phase = r16(g_rdram, actor + kEnemyPhaseOff);
        return true;
    }

    void pal_enemy_lifecycle_stock_visit(uint32_t visit, PalEnemyLifecycleSink sink)
    {
        if (visit != g_lifecycleVisit)
        {
            g_lifecycleCounts.fill(0u);
            g_lifecycleVisit = visit;
        }
        g_lifecycleSink = sink;
    }

    static EnemyLifecycleEntry *findOrCreateLifecycle(const PalEnemyLifecycleEvent *ev, bool create)
    {
        if (!ev || ev->room >= kMaxRooms)
            return nullptr;
        auto &arr = g_lifecycleEntries[ev->room];
        unsigned &cnt = g_lifecycleCounts[ev->room];
        for (unsigned i = 0u; i < cnt; ++i)
            if (arr[i].placement == ev->placement && arr[i].level == ev->level && arr[i].model == ev->model)
                return &arr[i];
        if (!create || cnt >= kMaxIdsPerRoom)
            return nullptr;
        EnemyLifecycleEntry *e = &arr[cnt++];
        *e = {};
        e->placement = ev->placement;
        e->level = ev->level;
        e->model = ev->model;
        return e;
    }

    // pc is the PS2 call-site class (kLifecycle*Site), standing in for Xbox's return addresses: an ordinary
    // retirement is ENEMY_KillEnemy's swap outside BOSS_HideEnemies (Xbox 0x25A5D, not under 0x64C4D), a
    // reactivation only ENEMY_Update's respawn swap (Xbox 0x1BB58).
    void pal_enemy_lifecycle_stock_moved(uint32_t pc, uint32_t /*frame*/, uint32_t actor,
                                         uint32_t from, uint32_t to, uint32_t result)
    {
        if (!g_rdram || !g_lifecycleVisit || !g_lifecycleSink || !actor || result || actor == g_lifecycleReplayActor)
            return;
        const bool retiring = (from == kVa_ENEMY_pLiveList && to == kVa_ENEMY_pDeadList);
        const bool reactivated = pc == kLifecycleRespawnSite && from == kVa_ENEMY_pDeadList && to == kVa_ENEMY_pLiveList;
        if ((!retiring && !reactivated) || r32(g_rdram, to) != actor)
            return;
        const uint32_t lvl = r32(g_rdram, kVa_MAIN_uCurLevel);
        const uint32_t room = (kVa_LEVEL_nActiveSection != 0u) ? r32(g_rdram, kVa_LEVEL_nActiveSection) : 0u;
        if (!stockRoom(g_rdram, lvl, room))
            return;
        PalEnemyIdentity id{};
        if (!pal_enemy_authored_combat(actor, &id) || id.room != room)
            return;
        if (reactivated)
            pal_enemy_pose_stock_spawned(actor, id);
        const bool ordinary = retiring && pc == kLifecycleRetireSite && id.phase == 0u;
        PalEnemyLifecycleEvent ev{};
        ev.visit = g_lifecycleVisit;
        ev.placement = id.placement;
        ev.level = static_cast<uint16_t>(lvl);
        ev.room = id.room;
        ev.model = id.model;
        ev.kind = retiring ? PAL_ENEMY_RETIRE : PAL_ENEMY_REACTIVATE;

        EnemyLifecycleEntry *entry = findOrCreateLifecycle(&ev, ordinary);
        if (!entry)
            return;
        if (ordinary)
        {
            if (entry->retiredActor == actor)
                return;
            entry->retired = true;
            entry->retiredActor = actor;
        }
        else if (retiring)
        {
            if (entry->retiredActor == actor)
                entry->retiredActor = 0u;
            return;
        }
        else
        {
            if (id.phase != 3u || entry->retiredActor != actor || entry->generation >= 0xFFFFu)
                return;
            ++entry->generation;
            entry->retired = false;
            entry->retiredActor = 0u;
        }
        ev.generation = entry->generation;
        g_lifecycleSink(&ev);
    }

    static uint32_t findEnemyActorInList(uint32_t listVa, PalEnemyIdentity key, bool liveOnly);

    PalEnemyLifecycleResult pal_enemy_lifecycle_stock_apply(const PalEnemyLifecycleEvent *ev)
    {
        if (!g_rdram || !ev || !g_lifecycleVisit || ev->visit != g_lifecycleVisit || ev->room >= kMaxRooms ||
            ev->level < 3u || ev->level >= kLevelCount || ev->generation > 0xFFFFu ||
            (ev->kind != PAL_ENEMY_RETIRE && (ev->kind != PAL_ENEMY_REACTIVATE || ev->generation == 0u)))
            return PAL_ENEMY_LIFECYCLE_STALE;
        EnemyLifecycleEntry *entry = findOrCreateLifecycle(ev, false);
        if (entry && (ev->generation < entry->generation ||
            (ev->kind == PAL_ENEMY_REACTIVATE && ev->generation == entry->generation && entry->retired)))
            return PAL_ENEMY_LIFECYCLE_STALE;
        if (!stockRoom(g_rdram, ev->level, ev->room))
            return PAL_ENEMY_LIFECYCLE_WAIT;

        uint32_t actor = r32(g_rdram, kVa_ENEMY_pLiveList);
        uint32_t matched = 0u;
        for (unsigned i = 0u; actor != 0u && i < 256u; ++i)
        {
            PalEnemyIdentity id{};
            if (pal_enemy_authored_combat(actor, &id) && id.placement == ev->placement &&
                id.room == ev->room && id.model == ev->model)
            {
                matched = actor;
                break;
            }
            actor = r32(g_rdram, actor + kEntityNextOff);
        }
        if (!matched)
        {
            if (entry && entry->retired && entry->retiredActor != 0u &&
                findEnemyActorInList(kVa_ENEMY_pDeadList, {ev->placement, ev->room, ev->model, 0u}, false) == entry->retiredActor)
            {
                if (ev->kind == PAL_ENEMY_RETIRE && entry->generation == ev->generation)
                    return PAL_ENEMY_LIFECYCLE_DONE;
                if (ev->kind == PAL_ENEMY_REACTIVATE && ev->generation > entry->generation)
                {
                    PalEnemyIdentity id{};
                    if (pal_enemy_authored_combat(entry->retiredActor, &id) && id.phase < 2u)
                        w32(g_rdram, entry->retiredActor + kEnemyRespawnTimerOff, 0u);
                }
            }
            return PAL_ENEMY_LIFECYCLE_WAIT;
        }

        if (!entry)
            entry = findOrCreateLifecycle(ev, true);
        if (!entry)
            return PAL_ENEMY_LIFECYCLE_WAIT;

        // Xbox stock_retire: the stock kill counts only once the actor heads the dead list; otherwise wait.
        if (ev->kind == PAL_ENEMY_RETIRE)
        {
            if (!g_runtime || !g_callGuest4 || kVa_ENEMY_KillEnemy == 0u)
                return PAL_ENEMY_LIFECYCLE_WAIT;
            g_lifecycleReplayActor = matched;
            g_callGuest4(*g_runtime, kVa_ENEMY_KillEnemy, matched, 0u, 0u, 0u);
            g_lifecycleReplayActor = 0u;
            if (r32(g_rdram, kVa_ENEMY_pDeadList) != matched)
                return PAL_ENEMY_LIFECYCLE_WAIT;
        }
        entry->generation = ev->generation;
        entry->retired = (ev->kind == PAL_ENEMY_RETIRE);
        entry->retiredActor = entry->retired ? matched : 0u;
        return entry->retired ? PAL_ENEMY_LIFECYCLE_REPLAYED : PAL_ENEMY_LIFECYCLE_DONE;
    }

    void pal_enemy_capture_stock_hooks(PalEnemyCaptureHeld remote_holds, PalEnemyCaptureHeld can_launch)
    {
        g_remoteHoldsOriginal = remote_holds;
        g_canLaunchPayload = can_launch;
    }

    uint16_t pal_loose_goo_id(uint32_t actor)
    {
        if (!g_rdram || !validVa(actor, 0x100u))
            return 0u;
        if (r16(g_rdram, actor + kEntityTypeOff) != kLooseGooKind || r16(g_rdram, actor + kEntitySubtypeOff) != 0u)
            return 0u;
        const uint16_t id = r16(g_rdram, actor + kEntityIdOff);
        const uint32_t room = (kVa_LEVEL_nActiveSection != 0u) ? r32(g_rdram, kVa_LEVEL_nActiveSection) : 0u;
        return (id >= 16u && id < 0x2000u && (id & 15u) == room) ? id : 0u;
    }

    uint32_t pal_loose_goo_model(uint16_t id)
    {
        if (!g_rdram || !id)
            return 0u;
        for (uint32_t listVa : {kVa_GOOBOOM_pDeadList, kVa_GOOBOOM_pLiveList})
        {
            if (listVa == 0u)
                continue;
            uint32_t actor = r32(g_rdram, listVa);
            for (unsigned i = 0u; actor != 0u && i < 128u; ++i)
            {
                if (pal_loose_goo_id(actor) == id)
                    return actor + kEntityModelOff;
                actor = r32(g_rdram, actor + kEntityNextOff);
            }
        }
        return 0u;
    }

    bool pal_enemy_capture_stock_replaying(uint32_t actor)
    {
        return actor != 0u && actor == g_captureReplayActor;
    }

    static uint32_t findEnemyActorInList(uint32_t listVa, PalEnemyIdentity key, bool liveOnly)
    {
        if (!g_rdram || listVa == 0u)
            return 0u;
        uint32_t actor = r32(g_rdram, listVa);
        for (unsigned i = 0u; actor != 0u && i < 256u; ++i)
        {
            PalEnemyIdentity id{};
            if (pal_enemy_authored_combat(actor, &id) && id.room == key.room &&
                id.model == key.model && id.placement == key.placement)
            {
                if (!liveOnly || id.phase > 0u)
                    return actor;
            }
            actor = r32(g_rdram, actor + kEntityNextOff);
        }
        return 0u;
    }

    static uint32_t findLooseActorInList(uint32_t listVa, uint16_t id)
    {
        if (!g_rdram || listVa == 0u || id == 0u)
            return 0u;
        uint32_t actor = r32(g_rdram, listVa);
        for (unsigned i = 0u; actor != 0u && i < 128u; ++i)
        {
            if (pal_loose_goo_id(actor) == id)
                return actor;
            actor = r32(g_rdram, actor + kEntityNextOff);
        }
        return 0u;
    }

    static uint32_t findFloatBubbleForActor(uint32_t actor)
    {
        if (!g_rdram || !actor || kVa_PLAYERWEAPON_EnemyPickups == 0u)
            return 0u;
        for (unsigned i = 0u; i < kFloatPoolCount; ++i)
        {
            const uint32_t slot = kVa_PLAYERWEAPON_EnemyPickups + i * kFloatPoolStride;
            if (r32(g_rdram, slot + kFloatOriginalOff) == actor && rF32(g_rdram, slot + kFloatTimeOff) > 0.0f)
                return slot;
        }
        return 0u;
    }

    // Xbox captured_actor: the retired actor in a current shared room; an enemy only in its captured phase (1).
    static uint32_t capturedActor(uint16_t level, PalEnemyIdentity key)
    {
        if (!g_rdram || !stockRoom(g_rdram, level, key.room))
            return 0u;
        if (key.model == PAL_CAPTURE_LOOSE_GOO)
            return findLooseActorInList(kVa_GOOBOOM_pDeadList, static_cast<uint16_t>(key.placement));
        const uint32_t actor = findEnemyActorInList(kVa_ENEMY_pDeadList, key, false);
        PalEnemyIdentity id{};
        return actor && pal_enemy_authored_combat(actor, &id) && id.phase == kEnemyCapturedPhase ? actor : 0u;
    }

    // Xbox capture_original: the stock capture of a live actor; an enemy counts only once it heads the dead list.
    static bool captureOriginal(uint32_t actor, bool loose)
    {
        if (loose)
        {
            // PLAYERWEAPON_HandleCaptureBubbleCollisions 0x1676AC-0x1676E0: stop the Goo's sound, retire it,
            // then its 5 s respawn timer.
            if (g_callGuest7 && kVa_AUDIO_DestroySFXInstance != 0u)
                g_callGuest7(*g_runtime, kVa_AUDIO_DestroySFXInstance, actor + kLooseGooSoundOff, 0u, 0u, 0u, 0u, 0u, 0u);
            if (!listContains(g_rdram, kVa_GOOBOOM_pLiveList, actor))
                return false;
            retireActorFromLists(g_rdram, actor, kVa_GOOBOOM_pLiveList, kVa_GOOBOOM_pDeadList);
            wF32(g_rdram, actor + kLooseGooTimeOff, 5.0f);
            return true;
        }
        if (kVa_ENEMY_CollectEnemy == 0u)
            return false;
        g_callGuest4(*g_runtime, kVa_ENEMY_CollectEnemy, actor, 0u, 0u, 0u);
        return r32(g_rdram, kVa_ENEMY_pDeadList) == actor;
    }

    static void clearFloat(uint32_t slot)
    {
        clearCapturedParticlesForVa(slot);
        wF32(g_rdram, slot + kFloatTimeOff, 0.0f);
        w32(g_rdram, slot + kFloatOriginalOff, 0u);
    }

    static bool finiteCenter(const float position[4])
    {
        return std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]);
    }

    bool pal_enemy_capture_stock_replay(uint16_t level, PalEnemyIdentity key)
    {
        if (!g_rdram || !g_runtime || !g_callGuest4 || g_captureReplayActor != 0u ||
            !stockRoom(g_rdram, level, key.room))
            return false;
        const bool loose = (key.model == PAL_CAPTURE_LOOSE_GOO);
        const uint32_t live = loose ? findLooseActorInList(kVa_GOOBOOM_pLiveList, static_cast<uint16_t>(key.placement))
                                    : findEnemyActorInList(kVa_ENEMY_pLiveList, key, false);
        if (!live)
            return capturedActor(level, key) != 0u;
        if (!loose && r32(g_rdram, live + kActorMovementOff) == 0u)
            return false;
        g_captureReplayActor = live;
        const bool done = captureOriginal(live, loose);
        g_captureReplayActor = 0u;
        return done;
    }

    bool pal_enemy_capture_stock_float_sample(uint16_t level, PalEnemyIdentity key, float position[4])
    {
        if (!position)
            return false;
        const uint32_t slot = findFloatBubbleForActor(capturedActor(level, key));
        if (!slot)
            return false;
        std::memcpy(position, g_rdram + ((slot + kBubblePosOff) & PS2_RAM_MASK), 12);
        position[3] = rF32(g_rdram, slot + kBubbleSizeOff);
        return finiteCenter(position) && std::isfinite(position[3]) && position[3] >= 0.0f;
    }

    bool pal_enemy_capture_stock_make_float(uint16_t level, PalEnemyIdentity key, const float position[4])
    {
        if (!g_rdram || !g_runtime || !g_callGuest4 || !position || g_captureReplayActor != 0u ||
            !stockRoom(g_rdram, level, key.room) || !finiteCenter(position) || !std::isfinite(position[3]) ||
            position[3] < 0.0f || kVa_PLAYERWEAPON_TriggerPickup == 0u)
            return false;
        const bool loose = (key.model == PAL_CAPTURE_LOOSE_GOO);
        const uint32_t live = loose ? findLooseActorInList(kVa_GOOBOOM_pLiveList, static_cast<uint16_t>(key.placement))
                                    : findEnemyActorInList(kVa_ENEMY_pLiveList, key, false);
        const uint32_t actor = live ? live : capturedActor(level, key);
        if (!actor || (!loose && live && r32(g_rdram, actor + kActorMovementOff) == 0u))
            return false;
        if (findFloatBubbleForActor(actor) != 0u)
            return true;
        // A late float must not replace the exact actor in a local carry or rethrow.
        if (!live && kVa_PLAYERWEAPON_IsEntityCaptured != 0u &&
            g_callGuest4(*g_runtime, kVa_PLAYERWEAPON_IsEntityCaptured, actor, 0u, 0u, 0u) != 0u)
            return false;

        // TriggerPickup reads only the centre quadword and size, then owns a real float.
        std::memset(g_rdram + (kCoopBubbleScratchVa & PS2_RAM_MASK), 0, kCaptureBubbleStride);
        std::memcpy(g_rdram + ((kCoopBubbleScratchVa + kBubblePosOff) & PS2_RAM_MASK), position, 12);
        wF32(g_rdram, kCoopBubbleScratchVa + kBubblePosOff + 12u, 1.0f);
        wF32(g_rdram, kCoopBubbleScratchVa + kBubbleSizeOff, position[3]);

        uint32_t modelVa = actor + kEntityModelOff;
        if (!loose && kVa_ENEMY_pBubbleAD != 0u)
        {
            const uint16_t sub = r16(g_rdram, actor + kEntitySubtypeOff);
            if (sub < 64u)
            {
                const uint32_t bubbleModel = r32(g_rdram, kVa_ENEMY_pBubbleAD + static_cast<uint32_t>(sub) * 4u);
                if (validVa(bubbleModel, kModelSize))
                    modelVa = bubbleModel;
            }
        }
        g_callGuest4(*g_runtime, kVa_PLAYERWEAPON_TriggerPickup, actor, modelVa, kCoopBubbleScratchVa, loose ? 1u : 0u);
        const uint32_t made = findFloatBubbleForActor(actor);
        bool done = made != 0u;
        if (done && live)
        {
            // Xbox: the float first, then the stock capture; a failed capture takes the float back.
            g_captureReplayActor = actor;
            done = captureOriginal(actor, loose);
            g_captureReplayActor = 0u;
            if (!done)
                clearFloat(made);
        }
        stockSyncFloatTrace("remote float made actor=0x%08X sent width=%.0f slot=0x%08X done=%u", actor, position[3],
                            made, done ? 1u : 0u);
        return done;
    }

    void pal_enemy_capture_stock_move_float(uint16_t level, PalEnemyIdentity key, const float position[4], float alpha)
    {
        if (!position || !(alpha > 0.0f) || !finiteCenter(position))
            return;
        const uint32_t slot = findFloatBubbleForActor(capturedActor(level, key));
        if (!slot)
            return;
        for (unsigned i = 0u; i < 3u; ++i)
        {
            const float cur = rF32(g_rdram, slot + kBubblePosOff + i * 4u);
            const float next = (alpha < 1.0f && std::isfinite(cur))
                                   ? static_cast<float>(cur + (static_cast<double>(position[i]) - cur) * alpha)
                                   : position[i];
            wF32(g_rdram, slot + kBubblePosOff + i * 4u, next);
            // Stock draws the captive from a separate matrix, not the shell centre.
            wF32(g_rdram, slot + kBubbleModelCenterOff + i * 4u, next);
        }
    }

    void pal_enemy_capture_stock_remove_float(uint16_t level, PalEnemyIdentity key)
    {
        const uint32_t slot = findFloatBubbleForActor(capturedActor(level, key));
        if (slot)
            clearFloat(slot);
    }

    bool pal_enemy_capture_stock_local_holds(uint16_t level, PalEnemyIdentity key)
    {
        if (!g_runtime || !g_callGuest4 || kVa_PLAYERWEAPON_IsEntityCaptured == 0u)
            return false;
        const uint32_t actor = capturedActor(level, key);
        return actor != 0u && g_callGuest4(*g_runtime, kVa_PLAYERWEAPON_IsEntityCaptured, actor, 0u, 0u, 0u) != 0u;
    }

    bool pal_enemy_capture_stock_local_carries(uint16_t level, PalEnemyIdentity key)
    {
        if (!g_rdram || kVa_PLAYERWEAPON_CollectedEnemy == 0u ||
            !(rF32(g_rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryTimeOff) > 0.0f))
            return false;
        const uint32_t actor = capturedActor(level, key);
        return actor != 0u && r32(g_rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryOriginalOff) == actor;
    }

    bool pal_enemy_capture_stock_drop_carry(uint16_t level, PalEnemyIdentity key)
    {
        if (!pal_enemy_capture_stock_local_carries(level, key))
            return false;
        clearCapturedParticlesForVa(kVa_PLAYERWEAPON_CollectedEnemy);
        wF32(g_rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryTimeOff, 0.0f);
        w32(g_rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryOriginalOff, 0u);
        if (kVa_PLAYERWEAPON_bCaptureMode != 0u)
            w32(g_rdram, kVa_PLAYERWEAPON_bCaptureMode, 1u);
        return true;
    }

    bool pal_bubble_stock_pop_carry(void)
    {
        if (!g_rdram || kVa_PLAYERWEAPON_CollectedEnemy == 0u ||
            !(rF32(g_rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryTimeOff) > 0.0f))
            return false;
        pal_enemy_capture_carry_popping();
        pal_goo_carry_popping();
        // Xbox clear_carry(true): only the carried bubble, as the first step of
        // PLAYERWEAPON_KillCollectedEnemiesAndPickups does it (that routine also pops all 12 floats).
        const uint32_t carry = kVa_PLAYERWEAPON_CollectedEnemy;
        clearCapturedParticlesForVa(carry);
        wF32(g_rdram, carry + kCarryTimeOff, 0.0f);
        w32(g_rdram, carry + kCarryOriginalOff, 0u);
        if (g_runtime && g_callGuest4 && kVa_PLAYERWEAPON_TriggerPopBubbles != 0u)
            g_callGuest4(*g_runtime, kVa_PLAYERWEAPON_TriggerPopBubbles, carry, 0u, 0u, 0u);
        if (kVa_PLAYERWEAPON_bCaptureMode != 0u)
            w32(g_rdram, kVa_PLAYERWEAPON_bCaptureMode, 1u);
        return true;
    }

    static uint32_t findGooMachineActor(uint16_t id, uint32_t state)
    {
        // Xbox find_machine runs only during gameplay (gameplay(): no demo, exit, reload or death pending).
        if (!g_rdram || kVa_OBJINT_pLiveList == 0u || kVa_MAIN_uCurLevel == 0u || !levelReady(g_rdram) ||
            (kVa_Player != 0u && r32(g_rdram, kVa_Player + kPlayerDamagePhaseOff) >= 2u))
            return 0u;
        const uint32_t room = (kVa_LEVEL_nActiveSection != 0u) ? r32(g_rdram, kVa_LEVEL_nActiveSection) : 0u;
        uint32_t actor = r32(g_rdram, kVa_OBJINT_pLiveList);
        for (unsigned i = 0u; actor != 0u && i < 1024u; ++i)
        {
            if (validVa(actor, 0x200u) && r16(g_rdram, actor + kEntityTypeOff) == kGooInteractiveKind &&
                r16(g_rdram, actor + kEntitySubtypeOff) == kGooMachineSubtype)
            {
                const uint16_t aid = r16(g_rdram, actor + kEntityIdOff);
                if ((aid & 15u) == room && aid >= 16u && aid < 0x2000u && (id == 0u || id == aid))
                {
                    const uint32_t st = r32(g_rdram, actor + kGooMachineStateOff);
                    if (st != 0u && (state == 0u || state == st))
                        return actor;
                }
            }
            actor = validVa(actor, 0x100u) ? r32(g_rdram, actor + kEntityNextOff) : 0u;
        }
        return 0u;
    }

    uint32_t pal_goo_stock_spawn(uint16_t machine)
    {
        if (!g_rdram || !g_runtime || !g_callGuest4 || machine == 0u)
            return 0u;
        const uint32_t actor = findGooMachineActor(machine, 0u);
        if (!actor)
            return 0u;
        const uint32_t st = r32(g_rdram, actor + kGooMachineStateOff);
        if (!validVa(st, 0x140u))
            return 0u;
        // Xbox pal_goo_stock_spawn: the machine's own output is already live, so it is the shared one.
        const uint32_t current = r32(g_rdram, st + kGooStateOutputOff);
        if (validVa(current, kFloatPoolStride) && r32(g_rdram, current + kFloatOriginalOff) == st &&
            rF32(g_rdram, current + kFloatTimeOff) > 0.0f)
            return current;
        // A genuine stock deposit is already on its way to dispensing.
        if (r32(g_rdram, st + kGooStateInputOff) != 0u)
            return 0u;
        if (kVa_PLAYERWEAPON_TriggerPickupFromGooBoomDispenser != 0u)
        {
            g_replayingGooSpawn = true;
            const uint32_t slot = g_callGuest4(*g_runtime, kVa_PLAYERWEAPON_TriggerPickupFromGooBoomDispenser, st, 0u, 0u, 0u);
            g_replayingGooSpawn = false;
            if (validVa(slot, kFloatPoolStride) && r32(g_rdram, slot + kFloatOriginalOff) == st &&
                rF32(g_rdram, slot + kFloatTimeOff) > 0.0f)
            {
                w32(g_rdram, st + kGooStateOutputSpeedOff, 0u);
                w32(g_rdram, st + kGooStateOutputOff, slot);
                return slot;
            }
        }
        return 0u;
    }

    bool pal_goo_stock_free(uint16_t machine, uint32_t slot)
    {
        if (!g_rdram || machine == 0u || !validVa(slot, 0x200u))
            return false;
        const uint32_t actor = findGooMachineActor(machine, 0u);
        if (!actor)
            return false;
        const uint32_t st = r32(g_rdram, actor + kGooMachineStateOff);
        return st != 0u && r32(g_rdram, slot + kFloatOriginalOff) == st && rF32(g_rdram, slot + kFloatTimeOff) > 0.0f;
    }

    bool pal_goo_stock_remove(uint16_t machine, uint32_t slot)
    {
        if (!pal_goo_stock_free(machine, slot))
            return false;
        const uint32_t actor = findGooMachineActor(machine, 0u);
        const uint32_t st = actor ? r32(g_rdram, actor + kGooMachineStateOff) : 0u;
        clearCapturedParticlesForVa(slot);
        wF32(g_rdram, slot + kFloatTimeOff, 0.0f);
        w32(g_rdram, slot + kFloatOriginalOff, 0u);
        if (st && r32(g_rdram, st + kGooStateOutputOff) == slot)
            w32(g_rdram, st + kGooStateOutputOff, 0u);
        return true;
    }

    uint16_t pal_goo_stock_source(uint32_t state)
    {
        if (!state || !g_rdram)
            return 0u;
        const uint32_t actor = findGooMachineActor(0u, state);
        return actor ? r16(g_rdram, actor + kEntityIdOff) : 0u;
    }

    uint16_t pal_goo_stock_held(void)
    {
        if (!g_rdram || kVa_PLAYERWEAPON_CollectedEnemy == 0u)
            return 0u;
        if (!(rF32(g_rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryTimeOff) > 0.0f))
            return 0u;
        return pal_goo_stock_source(r32(g_rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryOriginalOff));
    }

    bool pal_goo_stock_drop(uint16_t machine)
    {
        if (!machine || machine != pal_goo_stock_held())
            return false;
        clearCapturedParticlesForVa(kVa_PLAYERWEAPON_CollectedEnemy);
        wF32(g_rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryTimeOff, 0.0f);
        w32(g_rdram, kVa_PLAYERWEAPON_CollectedEnemy + kCarryOriginalOff, 0u);
        if (kVa_PLAYERWEAPON_bCaptureMode != 0u)
            w32(g_rdram, kVa_PLAYERWEAPON_bCaptureMode, 1u);
        return true;
    }

    static bool carryHasClip(const uint8_t *rdram, uint32_t resourceVa, uint16_t clip)
    {
        if (!validVa(resourceVa, 0x20u))
            return false;
        if (clip >= r16(rdram, resourceVa + kResourceClipCountOff))
            return false;
        const uint32_t clipsVa = r32(rdram, resourceVa + kResourceClipsOff);
        if (!validVa(clipsVa + 4u * clip, 4u))
            return false;
        const uint32_t entryVa = r32(rdram, clipsVa + 4u * clip);
        if (!validVa(entryVa, kClipFrameCountOff + 2u))
            return false;
        return r16(rdram, entryVa + kClipFrameCountOff) != 0u;
    }

    static uint32_t carryModelForAuthoredEnemy(const uint8_t *rdram, uint16_t authoredId, uint32_t room, unsigned &outModel)
    {
        const uint32_t lists[2]{kVa_ENEMY_pDeadList, kVa_ENEMY_pLiveList};
        for (unsigned l = 0u; l < 2u; ++l)
        {
            if (lists[l] == 0u)
                continue;
            uint32_t actor = r32(rdram, lists[l]);
            for (unsigned i = 0u; actor != 0u && i < 256u && validVa(actor, 0x1A0u); ++i)
            {
                PalEnemyIdentity id{};
                if (r16(rdram, actor + kEntityIdOff) == authoredId &&
                    pal_enemy_authored_combat(actor, &id) && id.room == room)
                {
                    outModel = id.model;
                    if (kVa_ENEMY_pBubbleAD != 0u && outModel < 64u)
                    {
                        const uint32_t tmpl = r32(rdram, kVa_ENEMY_pBubbleAD + outModel * 4u);
                        if (validVa(tmpl, kModelSize))
                            return tmpl;
                    }
                    return actor + kEntityModelOff;
                }
                actor = r32(rdram, actor + kEntityNextOff);
            }
        }
        return 0u;
    }

    unsigned pal_bubble_stock_carrier_seat(uint32_t model)
    {
        if (model == 0u)
            return 0u;
        for (unsigned i = 0u; i < PAL_PLAYER_SEATS; ++i)
        {
            if (g_carrySeatModels[i] == model)
                return i + 1u;
        }
        return 0u;
    }
} // extern "C"

namespace cith
{
    void stockSyncAfterPlayerWeaponUpdate(uint8_t *rdram)
    {
        g_rdram = rdram;
        if (!pal_player_sync_enabled() || kVa_MAIN_uCurLevel == 0u || kVa_LEVEL_nActiveSection == 0u)
            return;
        const uint32_t curLvl = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t curRoom = r32(rdram, kVa_LEVEL_nActiveSection);
        if (!inCampaignPlayableLevel(curLvl, curRoom) || !pal_bubble_visual_enabled(curLvl, curRoom))
            return;
        captureLocalBubblesForVisual(rdram, curRoom);
    }

    void stockSyncAfterPlayerWeaponRender(uint8_t *rdram, PS2Runtime &runtime)
    {
        g_rdram = rdram;
        g_runtime = &runtime;
        g_carrySeatModels.fill(0u);
        g_bubbleDrawFrame.ready = false;

        if (!g_callGuest4 || !pal_player_sync_enabled() || kVa_ANIM_Render == 0u ||
            kVa_MAIN_uCurLevel == 0u || kVa_LEVEL_nActiveSection == 0u)
            return;

        const uint32_t curLvl = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t curRoom = r32(rdram, kVa_LEVEL_nActiveSection);
        if (!inCampaignPlayableLevel(curLvl, curRoom) || !pal_bubble_visual_enabled(curLvl, curRoom))
            return;

        const uint64_t nowMs = pal_monotonic_ms();
        g_bubbleDrawFrame.level = curLvl;
        g_bubbleDrawFrame.room = curRoom;
        g_bubbleDrawFrame.count = pal_bubble_visual_replicas(curLvl, curRoom, g_bubbleDrawFrame.replicas, nowMs);
        g_bubbleDrawFrame.ready = true;
        if (g_bubbleDrawFrame.count == 0u)
            return;

        const float wobbleCos = (kVa_PLAYERWEAPON_fWobbleCos != 0u) ? (50.0f * rF32(rdram, kVa_PLAYERWEAPON_fWobbleCos)) : 0.0f;
        const float wobbleSin = (kVa_PLAYERWEAPON_fWobbleSin != 0u) ? (50.0f * rF32(rdram, kVa_PLAYERWEAPON_fWobbleSin)) : 0.0f;
        const float bob = (kVa_PLAYERWEAPON_fBubbleOffsetY != 0u) ? rF32(rdram, kVa_PLAYERWEAPON_fBubbleOffsetY) : 0.0f;

        for (unsigned i = 0u; i < g_bubbleDrawFrame.count; ++i)
        {
            const PalBubbleVisualReplica &rep = g_bubbleDrawFrame.replicas[i];
            const PalBubbleVisualRow &row = rep.row;
            if (row.kind != 2u || rep.seat < 1u || rep.seat > PAL_PLAYER_SEATS)
                continue;
            if (!(row.radius > 0.0f) || !std::isfinite(row.radius) ||
                !std::isfinite(row.xyz[0]) || !std::isfinite(row.xyz[1]) || !std::isfinite(row.xyz[2]))
                continue;

            float view[3]{};
            if (pal_sprite_project(row.xyz, view))
            {
                view[0] += wobbleCos;
                view[1] += wobbleSin;
                if (std::isfinite(view[0]) && std::isfinite(view[1]))
                    pal_avatar_fade_carry(rep.seat, view, row.radius);
            }

            if ((row.authored_id & PAL_BUBBLE_GOO_TAG) != 0u || row.authored_id == 0u)
                continue;

            unsigned modelSubtype = 0u;
            const uint32_t srcModelVa = (row.authored_id & PAL_BUBBLE_LOOSE_GOO_TAG) != 0u
                                            ? pal_loose_goo_model(static_cast<uint16_t>(row.authored_id & ~PAL_BUBBLE_LOOSE_GOO_TAG))
                                            : carryModelForAuthoredEnemy(rdram, row.authored_id, curRoom, modelSubtype);
            if (!validVa(srcModelVa, kModelSize))
                continue;

            const uint32_t resourceVa = r32(rdram, srcModelVa + kModelResourceOff);
            if (!validVa(resourceVa, 0x20u))
                continue;

            const bool animated = (r32(rdram, srcModelVa) != 2u);
            uint16_t clip = 0u;
            if (animated)
            {
                clip = carryHasClip(rdram, resourceVa, 3u) ? 3u : 0u;
                if (clip == 0u && !carryHasClip(rdram, resourceVa, 0u))
                    continue;
            }

            const float radius = rF32(rdram, srcModelVa + kModelRadiusOff);
            const float scale = (radius > 0.0f && std::isfinite(radius)) ? (400.0f / radius) : 0.5f;
            if (!(scale > 0.0f) || !std::isfinite(scale) || !std::isfinite(row.xyz[1] + bob))
                continue;

            const float matrix[16]{
                scale, 0.0f, 0.0f, 0.0f,
                0.0f, scale, 0.0f, 0.0f,
                0.0f, 0.0f, scale, 0.0f,
                row.xyz[0], row.xyz[1] + bob, row.xyz[2], 1.0f,
            };

            const uint32_t dstModelVa = kCoopCarryPartsBase + (rep.seat - 1u) * 0x100u;
            const uint32_t dstMatVa = dstModelVa + kModelSize;
            std::memcpy(rdram + (dstModelVa & PS2_RAM_MASK), rdram + (srcModelVa & PS2_RAM_MASK), kModelSize);
            std::memcpy(rdram + (dstMatVa & PS2_RAM_MASK), matrix, sizeof(matrix));
            if (animated)
            {
                w16(rdram, dstModelVa + kModelClipOff, clip);
                w16(rdram, dstModelVa + kModelFrameOff, 0u);
                wF32(rdram, dstModelVa + kModelFracOff, 0.0f);
                w16(rdram, dstModelVa + kModelBlendFlagsOff,
                    static_cast<uint16_t>(r16(rdram, dstModelVa + kModelBlendFlagsOff) & ~1u));
            }
            std::memset(rdram + ((dstModelVa + kModelOverridesOff) & PS2_RAM_MASK), 0, 8u);
            w32(rdram, dstModelVa + kModelScalePtrOff, 0u);

            g_carrySeatModels[rep.seat - 1u] = dstModelVa;
            g_callGuest4(runtime, kVa_ANIM_Render, dstModelVa, dstMatVa, 0u, 0u);
            pal_bubble_visual_payload_drawn(&rep, modelSubtype);
        }
    }

    void stockSyncAfterRenderBubbles(uint8_t *rdram, PS2Runtime &runtime, uint32_t /*drawCtx*/, StockCallGuestPtrFloat3Fn /*callPtrFloat3Fn*/)
    {
        g_rdram = rdram;
        g_runtime = &runtime;
        const bool reusable = g_bubbleDrawFrame.ready;
        g_bubbleDrawFrame.ready = false;

        if (!pal_player_sync_enabled() ||
            kVa_MAIN_uCurLevel == 0u || kVa_LEVEL_nActiveSection == 0u ||
            kVa_PLAYERWEAPON_pShotBubbleTexture == 0u)
            return;

        const uint32_t curLvl = r32(rdram, kVa_MAIN_uCurLevel);
        const uint32_t curRoom = r32(rdram, kVa_LEVEL_nActiveSection);
        if (!inCampaignPlayableLevel(curLvl, curRoom) || !pal_bubble_visual_enabled(curLvl, curRoom))
            return;

        if (!reusable || g_bubbleDrawFrame.level != curLvl || g_bubbleDrawFrame.room != curRoom)
        {
            const uint64_t nowMs = pal_monotonic_ms();
            g_bubbleDrawFrame.level = curLvl;
            g_bubbleDrawFrame.room = curRoom;
            g_bubbleDrawFrame.count = pal_bubble_visual_replicas(curLvl, curRoom, g_bubbleDrawFrame.replicas, nowMs);
        }
        if (g_bubbleDrawFrame.count == 0u)
            return;

        uint32_t bubbleTex = cithGlGsGetBubbleTextureHandle();
        if (bubbleTex == 0u && g_callGuest4 && kVa_BLIT_UploadTextureSPDMA != 0u)
        {
            const uint32_t texPtr = r32(rdram, kVa_PLAYERWEAPON_pShotBubbleTexture);
            if (texPtr != 0u)
            {
                g_callGuest4(runtime, kVa_BLIT_UploadTextureSPDMA, texPtr, 0u, 0u, 0u);
                if (kVa_SPDMA_StartDMA != 0u)
                    g_callGuest4(runtime, kVa_SPDMA_StartDMA, 0u, 0u, 0u, 0u);
                bubbleTex = cithGlGsCaptureActiveTex0AsBubble();
            }
        }
        if (bubbleTex == 0u)
            return;

        const float wobbleX = (kVa_PLAYERWEAPON_fWobbleCos != 0u) ? (50.0f * rF32(rdram, kVa_PLAYERWEAPON_fWobbleCos)) : 0.0f;
        const float wobbleY = (kVa_PLAYERWEAPON_fWobbleSin != 0u) ? (50.0f * rF32(rdram, kVa_PLAYERWEAPON_fWobbleSin)) : 0.0f;
        const float bob = (kVa_PLAYERWEAPON_fBubbleOffsetY != 0u) ? rF32(rdram, kVa_PLAYERWEAPON_fBubbleOffsetY) : 0.0f;

        PalSpriteQuad quads[PAL_BUBBLE_VISUAL_REPLICAS]{};
        unsigned source[PAL_BUBBLE_VISUAL_REPLICAS]{};
        unsigned visible = 0u;
        for (unsigned i = 0u; i < g_bubbleDrawFrame.count && visible < PAL_BUBBLE_VISUAL_REPLICAS; ++i)
        {
            const PalBubbleVisualReplica &rep = g_bubbleDrawFrame.replicas[i];
            const PalBubbleVisualRow &row = rep.row;
            if (row.kind > 2u || !(row.radius > 0.0f) || !std::isfinite(row.radius) ||
                !std::isfinite(row.xyz[0]) || !std::isfinite(row.xyz[1]) || !std::isfinite(row.xyz[2]))
                continue;
            const float center[3]{row.xyz[0], row.xyz[1] + (row.kind == 1u ? bob : 0.0f), row.xyz[2]};
            float view[3]{};
            if (!pal_sprite_project(center, view))
                continue;
            if (!std::isfinite(view[0]) || !std::isfinite(view[1]))
                continue;
            uint32_t color = (row.kind == 0u && row.slot >= PAL_BUBBLE_EMPTY_SLOTS) ? 0x7FFFFFFFu : 0x5FFFFFFFu;
            if (row.kind == 2u)
                color = pal_avatar_fade_argb(color, pal_avatar_carry_opacity(rep.seat));
            // Rows carry the Xbox shell radius (1.5 x width). PS2's own shells
            // (PLAYERBUBBLE_RenderPlasmaBubble from PLAYERWEAPON_RenderBubbles) use the width itself
            // as radius, with the wobble added to the size: match them so both players' bubbles
            // look the same here.
            const float width = row.radius / 1.5f;
            const float rx = width + wobbleX, ry = width + wobbleY;
            PalSpriteQuad q = pal_sprite_billboard(view, width, color);
            q.vertex[0].x = q.vertex[3].x = view[0] - rx;
            q.vertex[1].x = q.vertex[2].x = view[0] + rx;
            q.vertex[0].y = q.vertex[1].y = view[1] + ry;
            q.vertex[2].y = q.vertex[3].y = view[1] - ry;
            source[visible] = i;
            quads[visible++] = q;
        }

        if (visible > 0u)
        {
            cithGlGsSetSpriteShader(CithPs2SpriteShader::Stock, 0.0f);
            if (pal_sprite_draw(bubbleTex, -60.0f, quads, visible))
            {
                for (unsigned i = 0u; i < visible; ++i)
                    pal_bubble_visual_drawn(&g_bubbleDrawFrame.replicas[source[i]]);
            }
        }
    }
} // namespace cith

extern "C"
{
    bool pal_enemy_physics_enabled(void) { return true; }

    bool pal_pause_menu_open(void) { return g_localPauseOpen; }
    bool pal_host_pause_visible(void) { return currentRole() == 2 && g_hostPauseVisible; }
    bool pal_pause_cat_frozen(void)
    {
        if (!g_rdram || kVa_MAIN_uCurLevel == 0u)
            return false;
        const uint32_t lvl = r32(g_rdram, kVa_MAIN_uCurLevel);
        if (lvl < 3u || lvl >= kLevelCount || !levelReady(g_rdram))
            return false;
        if (pal_is_bonus_level(lvl))
            return g_bonusStartHeld || bonusCatWaiting(g_rdram);
        return pal_host_pause_visible() || pal_boss_hold_cat() || pal_boss_wait_retry() ||
               (currentRole() == 2 && pal_pause_menu_open());
    }

    // ---- Phase 1 Shared Box / Key / Switch / Finish / Dialogue Bridges ----
    bool pal_key_stock_active(uint32_t *out_level, uint32_t *out_room)
    {
        if (!g_rdram || kVa_MAIN_uCurLevel == 0u)
            return false;
        if (out_level)
            *out_level = r32(g_rdram, kVa_MAIN_uCurLevel);
        if (out_room)
            *out_room = (kVa_LEVEL_nActiveSection != 0u) ? r32(g_rdram, kVa_LEVEL_nActiveSection) : 0u;
        return true;
    }

    void pal_key_stock_read_bits(uint8_t out_key[2][47])
    {
        if (!out_key)
            return;
        std::memset(out_key, 0, 2u * 47u);
        if (!g_rdram || kVa_savegamedata == 0u)
            return;
        for (uint32_t lvl = 0u; lvl < kLevelCount; ++lvl)
        {
            const uint32_t recVa = kVa_savegamedata + kSaveLevelRecBaseOff + lvl * kSaveLevelRecStride;
            out_key[0][lvl] = static_cast<uint8_t>(r8(g_rdram, recVa + kSaveKeysHeldOff) & 0x0Fu);
            out_key[1][lvl] = static_cast<uint8_t>(r8(g_rdram, recVa + kSaveKeysDoorOff) & 0x0Fu);
        }
    }

    void pal_key_stock_write_bits(const uint8_t key[2][47])
    {
        if (!key || !g_rdram || kVa_savegamedata == 0u)
            return;
        const uint32_t curLvl = (kVa_MAIN_uCurLevel != 0u) ? r32(g_rdram, kVa_MAIN_uCurLevel) : 0u;
        for (uint32_t lvl = 3u; lvl < kLevelCount; ++lvl)
        {
            const uint32_t recVa = kVa_savegamedata + kSaveLevelRecBaseOff + lvl * kSaveLevelRecStride;
            const uint8_t addHeld = static_cast<uint8_t>(key[0][lvl] & 0x0Fu);
            const uint8_t addDoor = static_cast<uint8_t>(key[1][lvl] & 0x0Fu);
            if (addHeld)
                w8(g_rdram, recVa + kSaveKeysHeldOff, static_cast<uint8_t>(r8(g_rdram, recVa + kSaveKeysHeldOff) | addHeld));
            if (addDoor)
                w8(g_rdram, recVa + kSaveKeysDoorOff, static_cast<uint8_t>(r8(g_rdram, recVa + kSaveKeysDoorOff) | addDoor));
        }
        if (curLvl >= 3u && curLvl < kLevelCount && kVa_MAINHUD_uKeysCollected != 0u)
        {
            const uint32_t base = curLvl - (curLvl % 3u);
            const uint8_t held = r8(g_rdram, kVa_savegamedata + kSaveLevelRecBaseOff + base * kSaveLevelRecStride + kSaveKeysHeldOff) |
                                 r8(g_rdram, kVa_savegamedata + kSaveLevelRecBaseOff + (base + 1u) * kSaveLevelRecStride + kSaveKeysHeldOff);
            const uint8_t door = r8(g_rdram, kVa_savegamedata + kSaveLevelRecBaseOff + base * kSaveLevelRecStride + kSaveKeysDoorOff) |
                                 r8(g_rdram, kVa_savegamedata + kSaveLevelRecBaseOff + (base + 1u) * kSaveLevelRecStride + kSaveKeysDoorOff);
            const uint8_t mask = static_cast<uint8_t>((held & ~door) & 0x0Fu);
            unsigned cnt = 0u;
            for (unsigned b = 0u; b < 4u; ++b)
                cnt += (mask >> b) & 1u;
            w32(g_rdram, kVa_MAINHUD_uKeysCollected, cnt);
        }
    }

    // Xbox pal-key.c project_keys, in the same order: door keys, Things, loose key pickups.
    void pal_key_stock_project_scene(uint32_t level, uint32_t room, uint8_t acquired, uint8_t inserted, uint8_t thingDropped)
    {
        if (!g_rdram || level < 3u || level >= kLevelCount || room >= kMaxRooms)
            return;
        const uint8_t collected = static_cast<uint8_t>((acquired | inserted) & 0x0Fu);
        const uint8_t dropped = static_cast<uint8_t>(thingDropped & ~collected & 0x0Fu);
        if (!collected && !dropped)
            return;
        // project_door_keys: what LVLEXITDOOR_TransferKeyToDoor does to the door actors, without its
        // sound or SAVEGAME_PutKeyInDoor (the inserted bit is already in the shared ledger).
        for (unsigned k = 0u; k < 4u && kVa_KEY_pKeyInDoor != 0u && kVa_KEY_pKeyPickup != 0u; ++k)
        {
            if ((inserted & (1u << k)) == 0u)
                continue;
            const uint32_t keyInDoor = r32(g_rdram, kVa_KEY_pKeyInDoor + 4u * k);
            const uint32_t lock = r32(g_rdram, kVa_KEY_pKeyPickup + 4u * k);
            if (validVa(keyInDoor, 0x100u) && (r16(g_rdram, keyInDoor + kEntityFlags16Off) & 1u) != 0u)
            {
                w16(g_rdram, keyInDoor + kEntityFlags16Off,
                    static_cast<uint16_t>(r16(g_rdram, keyInDoor + kEntityFlags16Off) & ~1u));
                if (validVa(lock, 0x100u))
                    for (uint32_t o = 0u; o < 16u; o += 4u)
                        w32(g_rdram, keyInDoor + 0x40u + o, r32(g_rdram, lock + 0x40u + o));
                if (g_runtime && g_callGuest4 && kVa_OBJTREEREND_UpdateEntity != 0u)
                    g_callGuest4(*g_runtime, kVa_OBJTREEREND_UpdateEntity, keyInDoor, 0u, 0u, 0u);
                if (g_runtime && g_callGuest4 && kVa_OBJTREECOL_UpdateEntity != 0u)
                    g_callGuest4(*g_runtime, kVa_OBJTREECOL_UpdateEntity, keyInDoor, 0u, 0u, 0u);
            }
            if (validVa(lock, 0x1A8u) && (r16(g_rdram, lock + kEntityFlags16Off) & 1u) == 0u)
            {
                w16(g_rdram, lock + kEntityFlags16Off, static_cast<uint16_t>(r16(g_rdram, lock + kEntityFlags16Off) | 1u));
                w32(g_rdram, lock + 0x1A0u, 0u);
                w32(g_rdram, lock + 0x1A4u, 0u);
            }
        }
        // Things (THING_Create/THING_Hit): a Thing still holding a key the team already has gets it
        // back as a pickup with its placement bit set, so THING_Create disables the Thing and retires
        // the key; a key the partner knocked out of its Thing is knocked out here too.
        if (kVa_ENEMY_pLiveList != 0u && g_runtime && g_callGuest4)
        {
            uint32_t next = r32(g_rdram, kVa_ENEMY_pLiveList);
            for (unsigned guard = 0u; next != 0u && guard < 2048u; ++guard)
            {
                const uint32_t thing = next;
                if (!validVa(thing, kThingChildOff + 4u))
                    break;
                next = r32(g_rdram, thing + kEntityNextOff);
                if (!isThing(thing) || r32(g_rdram, thing + kThingMoverOff) == 0u)
                    continue;
                const uint8_t held = thingHeldColors(thing, room);
                if ((held & collected) != 0u && kVa_THING_Create != 0u)
                {
                    for (uint32_t key = r32(g_rdram, thing + kThingChildOff), n = 0u; key != 0u && n < 16u; key = r32(g_rdram, key + kEntityNextOff), ++n)
                    {
                        if (!validVa(key, 0x100u) || (pickupKeyColor(key, 10u, 26u, room) & collected) == 0u)
                            continue;
                        markPlacementCollected(level, r16(g_rdram, key + kEntityIdOff));
                        if (kVa_OBJTREEREND_RemoveEntityFromTree != 0u)
                            g_callGuest4(*g_runtime, kVa_OBJTREEREND_RemoveEntityFromTree, key, 0u, 0u, 0u);
                        if (kVa_OBJTREECOL_RemoveEntityFromTree != 0u)
                            g_callGuest4(*g_runtime, kVa_OBJTREECOL_RemoveEntityFromTree, key, 0u, 0u, 0u);
                        w16(g_rdram, key + kEntityTypeOff, 0u);
                        w16(g_rdram, key + kEntitySubtypeOff, static_cast<uint16_t>(r16(g_rdram, key + kEntitySubtypeOff) - 18u));
                    }
                    g_callGuest4(*g_runtime, kVa_THING_Create, thing, 0u, 0u, 0u);
                }
                if ((held & dropped) != 0u && r16(g_rdram, thing + kThingPhaseOff) != kThingDisabled && kVa_THING_Hit != 0u)
                {
                    g_replayingThingHit = true;
                    g_callGuest4(*g_runtime, kVa_THING_Hit, thing, 0u, 0u, 0u);
                    g_replayingThingHit = false;
                }
            }
        }
        if (collected != 0u && kVa_PICKUP_pLiveList != 0u && kVa_PICKUP_pDeadList != 0u)
        {
            uint32_t next = r32(g_rdram, kVa_PICKUP_pLiveList);
            for (unsigned guard = 0u; next != 0u && guard < 2048u; ++guard)
            {
                const uint32_t actor = next;
                if (!validVa(actor, 0x200u))
                    break;
                next = r32(g_rdram, actor + kEntityNextOff);
                // Same filter as Xbox pal-key.c color(key, 0, 8, room): colored keys are pickup
                // subtypes 8..11 (PICKUP_Collect_Key does subtype - 8); 12..15 are other pickups.
                const uint16_t id = r16(g_rdram, actor + kEntityIdOff);
                if ((pickupKeyColor(actor, 0u, 8u, room) & collected) != 0u && validBitmapKey(level, id))
                {
                    markPlacementCollected(level, id);
                    cancelPickupDropArc(actor);
                    const uint32_t attached = r32(g_rdram, actor + 0x1B8u);
                    if (validVa(attached, 0x20u))
                        w32(g_rdram, attached + 0x1Cu, r32(g_rdram, attached + 0x1Cu) & ~8u);
                    retireActorFromLists(g_rdram, actor, kVa_PICKUP_pLiveList, kVa_PICKUP_pDeadList);
                }
            }
        }
        if (kVa_MAIN_uCurLevel != 0u && kVa_MAINHUD_uKeysCollected != 0u && r32(g_rdram, kVa_MAIN_uCurLevel) == level)
        {
            const uint8_t mask = static_cast<uint8_t>((acquired & ~inserted) & 0x0Fu);
            unsigned cnt = 0u;
            for (unsigned b = 0u; b < 4u; ++b)
                cnt += (mask >> b) & 1u;
            w32(g_rdram, kVa_MAINHUD_uKeysCollected, cnt);
        }
    }

    bool pal_switch_stock_ready(uint32_t level)
    {
        return g_rdram && kVa_MAIN_uCurLevel != 0u &&
               r32(g_rdram, kVa_MAIN_uCurLevel) == level && g_room < kMaxRooms;
    }

    bool pal_switch_stock_apply(uint16_t id, uint16_t value, uint32_t /*start_ms*/)
    {
        if (!g_rdram || kVa_SWITCH_Lists == 0u || !g_runtime || !g_callGuest4 || entityRoomFromId(id) != g_room)
            return false;
        for (uint32_t listIdx = 0u; listIdx < 8u; ++listIdx)
        {
            uint32_t sw = r32(g_rdram, kVa_SWITCH_Lists + listIdx * 4u);
            for (unsigned guard = 0u; sw != 0u && guard < 128u; ++guard)
            {
                if (!validVa(sw, kSwitchCameraOff + 4u))
                    break;
                const uint32_t next = r32(g_rdram, sw + kEntityNextOff);
                if (r16(g_rdram, sw + kEntityIdOff) == id)
                {
                    SwitchPlacement *p = liveSwitchPlacement(g_rdram, sw, true);
                    if (!p && !sharedSwitch(g_rdram, sw))
                        return false;
                    // Xbox replay(): 5..7 are shot switches; a one-shot contact never turns off again.
                    const uint16_t subtype = r16(g_rdram, sw + kEntitySubtypeOff);
                    const bool on = (value & 1u) != 0u;
                    const bool shot = subtype >= kSwitchFirstShoot;
                    if (p && on == p->applied)
                        return true;
                    if (!on && subtype == kSwitchOneShotContact)
                        return true;
                    const uint32_t latch = on ? (r32(g_rdram, sw + kSwitchModeOff) & 3u) : 0u;
                    if (latch != 0u)
                    {
                        if (!p || latch != kSwitchStarted || !p->spline || switchCameraPending(g_rdram, *p))
                            return false;
                        if (switchSplinesStarted(g_rdram, *p))
                        {
                            p->applied = true;
                            return true;
                        }
                        if (kVa_SWITCH_TriggerListContents != 0u)
                        {
                            g_callGuest4(*g_runtime, kVa_SWITCH_TriggerListContents, p->children, p->count, 0u, 0u);
                            if (switchSplinesStarted(g_rdram, *p))
                                observeSwitchPlacement(g_rdram, *p, true, false);
                            return true;
                        }
                        return false;
                    }
                    // Run native switch feedback without starting the shooter's camera on this peer.
                    const uint32_t camVa = r32(g_rdram, sw + kSwitchCameraOff);
                    w32(g_rdram, sw + kSwitchCameraOff, 0u);
                    uint32_t fn = on
                        ? (shot ? kVa_WALLSWITCH_Trigger : kVa_BUTTSWITCH_Trigger)
                        : (shot ? kVa_WALLSWITCH_TurnOff : kVa_BUTTSWITCH_TurnOff);
                    if (fn == 0u)
                        fn = on ? kVa_SWITCH_TurnOn : kVa_SWITCH_TurnOff;
                    if (fn != 0u)
                        g_callGuest4(*g_runtime, fn, sw, 0u, 0u, 0u);
                    w32(g_rdram, sw + kSwitchCameraOff, camVa);
                    if (on && shot && (!p || p->applied))
                        w32(g_rdram, sw + kSwitchElapsedOff, 0u);
                    return fn != 0u;
                }
                sw = next;
            }
        }
        return false;
    }

    bool pal_finish_stock_live(uint32_t active_level)
    {
        return g_rdram && kVa_MAIN_uCurLevel != 0u &&
               pal_team_level_scope(r32(g_rdram, kVa_MAIN_uCurLevel)) == active_level &&
               g_room < kMaxRooms;
    }

    uint16_t pal_finish_stock_story(void)
    {
        return (g_rdram && kVa_savegamedata != 0u) ? r16(g_rdram, kVa_savegamedata + kSaveStoryOff) : 0u;
    }

    uint32_t pal_finish_stock_story_level(unsigned index)
    {
        return (g_rdram && kVa_LVLDATA_uLevelProgression != 0u && index < 14u)
                   ? r32(g_rdram, kVa_LVLDATA_uLevelProgression + index * 4u)
                   : 0u;
    }

    void pal_finish_stock_set_story(uint16_t story)
    {
        if (g_rdram && kVa_savegamedata != 0u)
            w16(g_rdram, kVa_savegamedata + kSaveStoryOff, story);
    }

    bool pal_dialogue_stock_capture(PalDialogueStockCapture *out)
    {
        if (!out)
            return false;
        std::memset(out, 0, sizeof(*out));
        if (!g_rdram || kVa_COMMS_Hud == 0u || kVa_COMMS_Teletyper == 0u)
            return false;
        if (r32(g_rdram, kVa_COMMS_Hud + 0x00u) != 2u)
            return false;
        const uint32_t activeText = r32(g_rdram, kVa_COMMS_Hud + 0x30u);
        const uint32_t activeLen = r32(g_rdram, kVa_COMMS_Hud + 0x34u);
        const uint32_t activeLines = r32(g_rdram, kVa_COMMS_Hud + 0x38u);
        const uint32_t speaker = r32(g_rdram, kVa_COMMS_Hud + 0x3Cu);
        const uint32_t style = r32(g_rdram, kVa_COMMS_Teletyper + 0x00u);
        const uint32_t offset = r32(g_rdram, kVa_COMMS_Teletyper + 0x08u);
        const uint32_t line = r32(g_rdram, kVa_COMMS_Teletyper + 0x0Cu);
        const uint32_t reveal = r32(g_rdram, kVa_COMMS_Teletyper + 0x10u);
        const uint32_t pageText = r32(g_rdram, kVa_COMMS_Teletyper + 0x24u);
        if (!validVa(pageText, 1u) || offset >= activeLen)
            return false;

        uint16_t locTable = 0u, locIndex = 0u;
        const bool haveLoc = lstringsFindLocId(g_rdram, activeText, &locTable, &locIndex);
        uint32_t count = reveal;
        if (count > activeLen - offset)
            count = activeLen - offset;
        if (count > sizeof(out->text))
            count = sizeof(out->text);

        out->visible = true;
        out->typing = (style == 1u);
        out->has_loc_id = haveLoc;
        out->speaker = speaker;
        out->page_line = line;
        out->active_lines = activeLines;
        out->str_table = locTable;
        out->str_index = locIndex;
        uint16_t copied = 0u;
        for (uint32_t i = 0u; i < count; ++i)
        {
            const uint8_t ch = r8(g_rdram, pageText + i);
            if (ch == 0u)
                break;
            out->text[copied++] = ch;
        }
        out->text_len = copied;
        return true;
    }

    bool pal_dialogue_stock_local_active(void)
    {
        return g_rdram && kVa_COMMS_Hud != 0u && r32(g_rdram, kVa_COMMS_Hud + 0x00u) != 0u;
    }

    void pal_dialogue_stock_draw(const PalDialogueStockView *view, void (*draw_stock)(void))
    {
        if (!g_rdram || !g_runtime || !view || !draw_stock || kVa_COMMS_Hud == 0u || kVa_COMMS_Teletyper == 0u)
            return;

        const uint32_t hudOffs[5] = {0x00u, 0x30u, 0x34u, 0x38u, 0x3Cu};
        const uint32_t teleOffs[6] = {0x00u, 0x04u, 0x08u, 0x0Cu, 0x10u, 0x24u};
        uint32_t oldHud[5]{};
        uint32_t oldTele[6]{};
        for (unsigned i = 0u; i < 5u; ++i)
            oldHud[i] = r32(g_rdram, kVa_COMMS_Hud + hudOffs[i]);
        for (unsigned i = 0u; i < 6u; ++i)
            oldTele[i] = r32(g_rdram, kVa_COMMS_Teletyper + teleOffs[i]);

        uint8_t oldStyle[0x28]{};
        uint8_t oldFadePoly[0x7Cu]{};
        if (kVa_STRING_Format != 0u)
            std::memcpy(oldStyle, g_rdram + (kVa_STRING_Format & PS2_RAM_MASK), sizeof(oldStyle));
        if (kVa_COMMS_FadePolyData != 0u)
            std::memcpy(oldFadePoly, g_rdram + (kVa_COMMS_FadePolyData & PS2_RAM_MASK), sizeof(oldFadePoly));

        const uint16_t fallbackLen = std::min<uint16_t>(view->fallback_len, 512u);
        std::memset(g_rdram + (kCoopDialogueTextVa & PS2_RAM_MASK), 0, 516u);
        if (view->fallback && fallbackLen > 0u)
            std::memcpy(g_rdram + (kCoopDialogueTextVa & PS2_RAM_MASK), view->fallback, fallbackLen);

        uint32_t activeText = kCoopDialogueTextVa;
        uint32_t activeLen = fallbackLen;
        uint32_t activeLines = 0u;
        uint32_t pageText = kCoopDialogueTextVa;
        uint32_t pageOffset = 0u;
        uint32_t pageLine = 0u;
        uint32_t pageReveal = fallbackLen;

        uint32_t localVa = 0u;
        if (view->has_loc_id && kVa_STRING_Format != 0u && kVa_VRAM_GetScreenDimensions != 0u &&
            kVa_COMMS_GetNumTextLines != 0u && kVa_COMMS_GetLine != 0u && g_callGuest4 &&
            lstringsEntryVa(g_rdram, view->str_table, view->str_index, &localVa))
        {
            uint32_t localLen = 0u;
            while (localLen < 4096u && validVa(localVa + localLen, 1u) && r8(g_rdram, localVa + localLen) != 0u)
                ++localLen;
            if (localLen > 0u)
            {
                w8(g_rdram, kVa_STRING_Format + 0x24u, 1u);
                w16(g_rdram, kVa_STRING_Format + 0x04u, static_cast<uint16_t>(r16(g_rdram, kVa_STRING_Format + 0x04u) | 0x1Au));
                w32(g_rdram, kVa_STRING_Format + 0x08u, 0x3F400000u);
                w32(g_rdram, kVa_STRING_Format + 0x18u, 1u);

                const uint32_t wVa = kCoopDialogueScratchVa;
                const uint32_t hVa = kCoopDialogueScratchVa + 4u;
                const uint32_t ptrVa = kCoopDialogueScratchVa + 8u;
                const uint32_t lenVa = kCoopDialogueScratchVa + 12u;
                w32(g_rdram, wVa, 640u);
                w32(g_rdram, hVa, 480u);
                g_callGuest4(*g_runtime, kVa_VRAM_GetScreenDimensions, wVa, hVa, 0u, 0u);
                const uint32_t screenW = r32(g_rdram, wVa);
                const uint32_t screenH = r32(g_rdram, hVa);
                const uint16_t left = (view->speaker > 0u && kVa_HUB_ACTOR_CLIP_X != 0u)
                    ? r16(g_rdram, kVa_HUB_ACTOR_CLIP_X)
                    : 90u;
                const uint16_t right = static_cast<uint16_t>(screenW > 90u ? (screenW - 90u) : screenW);
                w16(g_rdram, kVa_STRING_Format + 0x10u, left);
                w16(g_rdram, kVa_STRING_Format + 0x12u, 0u);
                w16(g_rdram, kVa_STRING_Format + 0x14u, right);
                w16(g_rdram, kVa_STRING_Format + 0x16u, static_cast<uint16_t>(screenH));

                w32(g_rdram, kVa_COMMS_Hud + 0x30u, localVa);
                w32(g_rdram, kVa_COMMS_Hud + 0x34u, localLen);
                const uint32_t localLines = g_callGuest4(*g_runtime, kVa_COMMS_GetNumTextLines, localVa, localLen, localLen, 0u);
                if (localLines == 0u)
                {
                    activeText = pageText = localVa;
                    activeLen = pageReveal = localLen;
                    activeLines = pageOffset = pageLine = 0u;
                }
                else
                {
                    w32(g_rdram, kVa_COMMS_Hud + 0x38u, localLines);
                    const uint32_t localPages = (localLines + 2u) / 3u;
                    const uint32_t targetPage = (view->page_index < localPages) ? view->page_index : (localPages - 1u);
                    const uint32_t startLine = targetPage * 3u;
                    w32(g_rdram, ptrVa, 0u);
                    w32(g_rdram, lenVa, 0u);
                    const uint32_t startOff = g_callGuest4(*g_runtime, kVa_COMMS_GetLine, ptrVa, lenVa, startLine, 0u);
                    const uint32_t pagePtr = r32(g_rdram, ptrVa);
                    uint32_t endOff = localLen;
                    if (startLine + 3u < localLines)
                    {
                        w32(g_rdram, ptrVa, 0u);
                        w32(g_rdram, lenVa, 0u);
                        const uint32_t nextOff = g_callGuest4(*g_runtime, kVa_COMMS_GetLine, ptrVa, lenVa, startLine + 3u, 0u);
                        if (nextOff > startOff && nextOff <= localLen)
                            endOff = nextOff;
                    }
                    activeText = localVa;
                    activeLen = localLen;
                    activeLines = localLines;
                    if (pagePtr != 0u && endOff > startOff && endOff <= localLen)
                    {
                        pageText = pagePtr;
                        pageOffset = startOff;
                        pageLine = startLine;
                        pageReveal = endOff - startOff;
                    }
                    else
                    {
                        pageText = localVa;
                        pageOffset = 0u;
                        pageLine = 0u;
                        pageReveal = localLen;
                    }
                }
            }
        }

        const uint32_t newHud[5] = {2u, activeText, activeLen, activeLines, view->speaker};
        const uint32_t newTele[6] = {0u, 0u, pageOffset, pageLine, pageReveal, pageText};
        for (unsigned i = 0u; i < 5u; ++i)
            w32(g_rdram, kVa_COMMS_Hud + hudOffs[i], newHud[i]);
        for (unsigned i = 0u; i < 6u; ++i)
            w32(g_rdram, kVa_COMMS_Teletyper + teleOffs[i], newTele[i]);

        if (kVa_COMMS_FadePolyData != 0u)
            w32(g_rdram, kVa_COMMS_FadePolyData + 0x70u, 0u);
        if (g_callGuestFloat1 && kVa_COMMS_UpdateFadePolyPos != 0u)
            g_callGuestFloat1(*g_runtime, kVa_COMMS_UpdateFadePolyPos, 1.0f);

        draw_stock();

        for (unsigned i = 0u; i < 5u; ++i)
            w32(g_rdram, kVa_COMMS_Hud + hudOffs[i], oldHud[i]);
        for (unsigned i = 0u; i < 6u; ++i)
            w32(g_rdram, kVa_COMMS_Teletyper + teleOffs[i], oldTele[i]);
        if (kVa_STRING_Format != 0u)
            std::memcpy(g_rdram + (kVa_STRING_Format & PS2_RAM_MASK), oldStyle, sizeof(oldStyle));
        if (kVa_COMMS_FadePolyData != 0u)
            std::memcpy(g_rdram + (kVa_COMMS_FadePolyData & PS2_RAM_MASK), oldFadePoly, sizeof(oldFadePoly));
    }

    // ---- Phase 2 Stock Callbacks for Shared pal-rider / pal-platform-trace / pal-hazard ----
    uint8_t *pal_ps2_rdram(void)
    {
        return g_rdram;
    }

    uint32_t pal_platform_stock_level(void)
    {
        return (g_rdram && kVa_MAIN_uCurLevel != 0u) ? r32(g_rdram, kVa_MAIN_uCurLevel) : 0u;
    }

    uint32_t pal_platform_stock_room(void)
    {
        return (g_rdram && kVa_LEVEL_nActiveSection != 0u) ? r32(g_rdram, kVa_LEVEL_nActiveSection) : 0u;
    }

    uint32_t pal_platform_stock_live_list(void)
    {
        return (g_rdram && kVa_PLATFORM_pList != 0u) ? r32(g_rdram, kVa_PLATFORM_pList) : 0u;
    }

    uint32_t pal_platform_stock_cat_support(void)
    {
        return (g_rdram && kVa_PLATFORM_pPlatformPlayerOn != 0u) ? r32(g_rdram, kVa_PLATFORM_pPlatformPlayerOn) : 0u;
    }

    double pal_platform_stock_game_time(void)
    {
        return (g_rdram && kVa_CLOCK_VirtualWorldTimer != 0u)
            ? rF64(g_rdram, kVa_CLOCK_VirtualWorldTimer + 0x10u) : 0.0;
    }

    float pal_platform_stock_game_dt(void)
    {
        return (g_rdram && kVa_CLOCK_VirtualWorldTimer != 0u)
            ? rF32(g_rdram, kVa_CLOCK_VirtualWorldTimer + 0x08u) : 0.0f;
    }

    uint32_t pal_platform_stock_placements(void)
    {
        return (g_rdram && kVa_CREATION_pObjectEntries != 0u) ? r32(g_rdram, kVa_CREATION_pObjectEntries) : 0u;
    }

    uint32_t pal_platform_stock_emitter_node_cb(void)
    {
        return kVa_OBJEMIT_HitPathPoint;
    }

    float pal_platform_stock_warning_time(void)
    {
        return (g_rdram && kVa_PLATFORM_fCrumbleTime != 0u) ? rF32(g_rdram, kVa_PLATFORM_fCrumbleTime) : 0.0f;
    }

    float pal_platform_stock_fall_time(void)
    {
        return 0.25f;
    }

    float pal_platform_stock_respawn_factor(void)
    {
        return (g_rdram && kVa_PLATFORM_fCrumbleRespawnTime != 0u)
            ? rF32(g_rdram, kVa_PLATFORM_fCrumbleRespawnTime) : 0.0f;
    }

    void pal_platform_stock_crumble_anim(uint32_t model, bool set_clip, uint32_t clip)
    {
        if (!g_runtime || !g_callGuestArgsFloatRet || model == 0u)
            return;
        if (set_clip)
        {
            if (kVa_ANIM_QueueNextAnim != 0u)
                g_callGuestArgsFloatRet(*g_runtime, kVa_ANIM_QueueNextAnim, model, clip, 0u, 0.0f);
        }
        else if (kVa_ANIM_ChangeAnimNow != 0u)
        {
            g_callGuestArgsFloatRet(*g_runtime, kVa_ANIM_ChangeAnimNow, model, 0u, 0u, 0.0f);
        }
    }

    uint32_t pal_hazard_stock_level(void)
    {
        return pal_platform_stock_level();
    }

    uint32_t pal_hazard_stock_room(void)
    {
        return pal_platform_stock_room();
    }

    uint32_t pal_hazard_stock_placements(void)
    {
        return pal_platform_stock_placements();
    }

    double pal_hazard_stock_period(uint32_t actor, uint32_t timeline)
    {
        if (!g_runtime || !g_callGuestArgsFloatRet || kVa_OBJSCRIPT_VerifyScript == 0u)
            return 0.0;
        return static_cast<double>(g_callGuestArgsFloatRet(*g_runtime, kVa_OBJSCRIPT_VerifyScript, actor, timeline, 0u, 0.0f));
    }

    void pal_hazard_stock_seek(uint32_t actor, uint32_t timeline, float offset, unsigned /*kind*/)
    {
        if (!g_runtime || !g_callGuestArgsFloatRet || kVa_OBJSCRIPT_InitialiseScriptedObject == 0u)
            return;
        g_callGuestArgsFloatRet(*g_runtime, kVa_OBJSCRIPT_InitialiseScriptedObject, actor, timeline, 0u, offset);
    }

    float pal_hazard_stock_on_duration(uint32_t actor, uint32_t timeline, uint32_t row)
    {
        if (!g_runtime || !g_callGuestArgsFloatRet || kVa_OBJSCRIPT_GetEmitTime == 0u)
            return 0.0f;
        return g_callGuestArgsFloatRet(*g_runtime, kVa_OBJSCRIPT_GetEmitTime, actor, timeline, row, 0.0f);
    }

    void pal_hazard_stock_emit_start(uint32_t actor, uint32_t row, float full)
    {
        if (!g_runtime || !g_callGuestArgsFloatRet || kVa_OBJEMIT_BeginEmitting == 0u)
            return;
        g_callGuestArgsFloatRet(*g_runtime, kVa_OBJEMIT_BeginEmitting, actor, row, 0u, full);
    }

    void pal_hazard_stock_emit_stop(uint32_t actor)
    {
        if (!g_runtime || !g_callGuestArgsFloatRet || kVa_OBJEMIT_CeaseEmitting == 0u)
            return;
        g_callGuestArgsFloatRet(*g_runtime, kVa_OBJEMIT_CeaseEmitting, actor, 0u, 0u, 0.0f);
    }

    void pal_hazard_stock_grate_clear(uint32_t actor)
    {
        if (!g_runtime || !g_callGuestArgsFloatRet)
            return;
        if (kVa_FLOORGRID_SwitchSmoke != 0u)
            g_callGuestArgsFloatRet(*g_runtime, kVa_FLOORGRID_SwitchSmoke, actor, 0u, 0u, 0.0f);
        if (kVa_FLOORGRID_SwitchFire != 0u)
            g_callGuestArgsFloatRet(*g_runtime, kVa_FLOORGRID_SwitchFire, actor, 0u, 0u, 0.0f);
        if (kVa_FLOORGRID_SwitchSmokeWarning != 0u)
            g_callGuestArgsFloatRet(*g_runtime, kVa_FLOORGRID_SwitchSmokeWarning, actor, 0u, 0u, 0.0f);
    }

    void pal_hazard_stock_grate_step(uint32_t actor, float dt)
    {
        if (!g_runtime || !g_callGuestArgsFloatRet || kVa_FLOORGRID_Update == 0u)
            return;
        g_callGuestArgsFloatRet(*g_runtime, kVa_FLOORGRID_Update, actor, 0u, 0u, dt);
    }

    // ---- Phase 3 Shared Enemy Pose / Enemy Stock / Projectile / Bonus Bridges ----
    bool pal_enemy_pose_stock_room(uint32_t level, uint32_t room)
    {
        return g_rdram && kVa_MAIN_uCurLevel != 0u && kVa_LEVEL_nActiveSection != 0u &&
               levelReady(g_rdram) &&
               r32(g_rdram, kVa_MAIN_uCurLevel) == level &&
               r32(g_rdram, kVa_LEVEL_nActiveSection) == room &&
               room < kMaxRooms;
    }

    uint32_t pal_enemy_pose_stock_live_head(void)
    {
        return (g_rdram && kVa_ENEMY_pLiveList != 0u) ? r32(g_rdram, kVa_ENEMY_pLiveList) : 0u;
    }

    uint32_t pal_enemy_pose_stock_retired_head(void)
    {
        return (g_rdram && kVa_ENEMY_pDeadList != 0u) ? r32(g_rdram, kVa_ENEMY_pDeadList) : 0u;
    }

    uint32_t pal_enemy_stock_level(void)
    {
        return (g_rdram && kVa_MAIN_uCurLevel != 0u) ? r32(g_rdram, kVa_MAIN_uCurLevel) : 0u;
    }

    float pal_enemy_stock_dt(void)
    {
        return (g_rdram && kVa_CLOCK_VirtualWorldTimer != 0u) ? rF32(g_rdram, kVa_CLOCK_VirtualWorldTimer + 8u) : 0.0f;
    }

    void pal_enemy_stock_set_clip(uint32_t model, unsigned clip, bool blend)
    {
        if (!g_runtime || !g_callGuest4 || model == 0u)
            return;
        const uint32_t queueFn = blend ? kVa_ANIM_QueueNextAnimBlended : kVa_ANIM_QueueNextAnim;
        if (queueFn != 0u)
            g_callGuest4(*g_runtime, queueFn, model, clip, 0u, 0u);
        if (kVa_ANIM_ChangeAnimNow != 0u)
            g_callGuest4(*g_runtime, kVa_ANIM_ChangeAnimNow, model, 0u, 0u, 0u);
    }

    void pal_enemy_stock_reset_spline_target(uint32_t mover, uint32_t rail,
                                             unsigned target, uint32_t previous_events)
    {
        if (!g_rdram || !g_runtime || !g_callGuest4 || kVa_PATH_SetTargetPoint == 0u)
            return;
        w16(g_rdram, kCoopPathEmptyEventsVa, 0xFFFFu);
        const uint32_t events = previous_events ? previous_events : kCoopPathEmptyEventsVa;
        g_callGuest4(*g_runtime, kVa_PATH_SetTargetPoint, mover, rail, target, events);
    }

    uint32_t pal_enemy_proj_stock_fire_cb(unsigned model)
    {
        // The PS2 enemy type table (stride 0x5C from 0x2370A8): model 14 SPIKEDSHOOTER fires through
        // SHOOTER_FireWeapon, 15 Snail and 16 Hurler through THROWER_FireWeapon (Xbox SPIKSHOT_FIRE / CANNON_FIRE).
        if (model == PAL_ENEMY_GOO_DROPPER)
            return kVa_DROPPER_FireWeapon;
        if (model == kSpikshotModel)
            return kVa_SHOOTER_FireWeapon;
        return kVa_THROWER_FireWeapon;
    }

    uint32_t pal_enemy_proj_stock_launch(uint32_t desc, uint32_t actor,
                                         const float vectors[4][4], float speed, bool dropper)
    {
        if (!g_rdram || !g_runtime || !g_callGuest7 || kVa_WEAPONS_Create == 0u ||
            !validVa(desc, 0x20u) || !validVa(actor, 0x100u))
            return 0u;
        std::memcpy(g_rdram + (kCoopProjVectorsVa & PS2_RAM_MASK), vectors, 64u);
        const uint32_t savedSpeed = r32(g_rdram, desc + 0x14u);
        wF32(g_rdram, desc + 0x14u, speed);
        g_inProjReplay = true;
        const uint32_t ret = g_callGuest7(*g_runtime, kVa_WEAPONS_Create,
                                          desc, actor, 0u,
                                          kCoopProjVectorsVa,
                                          kCoopProjVectorsVa + 16u,
                                          kCoopProjVectorsVa + 32u,
                                          dropper ? (kCoopProjVectorsVa + 48u) : (actor + 0x10u));
        g_inProjReplay = false;
        w32(g_rdram, desc + 0x14u, savedSpeed);
        return ret;
    }

    void pal_enemy_proj_stock_muzzle_burst(const float muzzle[4], const float axis[4])
    {
        if (!g_rdram || !g_runtime || !g_callGuest4 || kVa_SNAIL_CreateWeaponParticleEffect == 0u)
            return;
        std::memcpy(g_rdram + (kCoopProjVectorsVa & PS2_RAM_MASK), muzzle, 16u);
        std::memcpy(g_rdram + ((kCoopProjVectorsVa + 48u) & PS2_RAM_MASK), axis, 16u);
        g_inProjReplay = true;
        g_callGuest4(*g_runtime, kVa_SNAIL_CreateWeaponParticleEffect,
                     kCoopProjVectorsVa, kCoopProjVectorsVa + 48u, 0u, 0u);
        g_inProjReplay = false;
    }

    void pal_enemy_proj_stock_play_sfx(uint16_t sound, uint32_t flag, const float pos[4])
    {
        if (!g_rdram || !g_runtime || !g_callGuest7 || kVa_AUDIO_PlaySFXPoint == 0u)
            return;
        std::memcpy(g_rdram + (kCoopProjVectorsVa & PS2_RAM_MASK), pos, 16u);
        g_inProjReplay = true;
        g_callGuest7(*g_runtime, kVa_AUDIO_PlaySFXPoint,
                     0u, 4u, static_cast<uint32_t>(sound), flag,
                     kCoopProjVectorsVa, 0u, 0u);
        g_inProjReplay = false;
    }

    uint32_t pal_bonus_sync_stock_level(void)
    {
        return (g_rdram && kVa_MAIN_uCurLevel != 0u) ? r32(g_rdram, kVa_MAIN_uCurLevel) : 0u;
    }

    bool pal_bonus_sync_stock_has_gem(unsigned level)
    {
        if (!g_rdram || kVa_savegamedata == 0u || level >= kLevelCount)
            return false;
        const uint32_t recVa = kVa_savegamedata + kSaveLevelRecBaseOff + level * kSaveLevelRecStride;
        return r16(g_rdram, recVa + kSaveGemOff) != 0u;
    }

    void pal_bonus_sync_stock_award_gem(unsigned bonus)
    {
        if (!g_rdram || kVa_savegamedata == 0u || bonus >= kLevelCount)
            return;
        const uint32_t recVa = kVa_savegamedata + kSaveLevelRecBaseOff + bonus * kSaveLevelRecStride;
        if (r16(g_rdram, recVa + kSaveGemOff) == 0u)
        {
            w16(g_rdram, recVa + kSaveGemOff, 1u);
            g_campaignDirty = true;
        }
    }

    void pal_bonus_sync_stock_enter(unsigned bonus, unsigned parent, unsigned room, unsigned marker)
    {
        if (!g_rdram)
            return;
        if (kVa_savegamedata != 0u)
        {
            w8(g_rdram, kVa_savegamedata + kSaveReturnOff, static_cast<uint8_t>(parent));
            w8(g_rdram, kVa_savegamedata + kSaveReturnOff + 1u, static_cast<uint8_t>(room));
            w8(g_rdram, kVa_savegamedata + kSaveReturnOff + 2u, static_cast<uint8_t>(marker));
        }
        if (kVa_LEVELEXIT_uRequestedLevel != 0u)
            w32(g_rdram, kVa_LEVELEXIT_uRequestedLevel, bonus);
        if (kVa_LEVELEXIT_eExitState != 0u)
            w32(g_rdram, kVa_LEVELEXIT_eExitState, 3u);
    }

    uint32_t pal_bonus_chase_stock_water_speed_get(void)
    {
        return (g_rdram && kVa_LVLWATER_uStatus != 0u) ? r32(g_rdram, kVa_LVLWATER_uStatus) : UINT32_MAX;
    }

    void pal_bonus_chase_stock_water_speed_set(uint32_t value)
    {
        if (g_rdram && kVa_LVLWATER_uStatus != 0u)
            w32(g_rdram, kVa_LVLWATER_uStatus, value);
    }

    uint32_t pal_bonus_chase_stock_dt_bits_get(void)
    {
        return (g_rdram && kVa_CLOCK_VirtualWorldTimer != 0u)
            ? r32(g_rdram, kVa_CLOCK_VirtualWorldTimer + 8u) : 0u;
    }

    void pal_bonus_chase_stock_dt_bits_set(uint32_t bits)
    {
        if (g_rdram && kVa_CLOCK_VirtualWorldTimer != 0u)
            w32(g_rdram, kVa_CLOCK_VirtualWorldTimer + 8u, bits);
    }

    void pal_bonus_stock_clear(void)
    {
        g_bonusGroup = {};
    }

    void pal_bonus_stock_bind(unsigned level, unsigned parent, unsigned room, unsigned marker, bool host)
    {
        if (!pal_is_bonus_level(level) || parent < level - 2u || parent >= level || room >= 8u || marker > 255u)
            return;
        if (g_bonusGroup.level == level && g_bonusGroup.parent == parent &&
            g_bonusGroup.room == room && g_bonusGroup.marker == marker && g_bonusGroup.host == host)
            return;
        pal_bonus_stock_clear();
        g_bonusGroup.level = level;
        g_bonusGroup.parent = parent;
        g_bonusGroup.room = room;
        g_bonusGroup.marker = marker;
        g_bonusGroup.host = host;
    }

    bool pal_bonus_stock_retry(void)
    {
        if (g_bonusGroup.retryArmed)
            return true;
        if (!g_rdram || !g_runtime || !g_callGuest4 || !readyToExitBonus(g_rdram))
            return false;
        g_bonusGroup.retryArmed = true;
        if (kVa_LVLEXIT_PlayerWonBonus != 0u)
            w32(g_rdram, kVa_LVLEXIT_PlayerWonBonus, 0u);
        if (kVa_LVLEXIT_GotRealCrystal != 0u)
            w32(g_rdram, kVa_LVLEXIT_GotRealCrystal, 0u);
        g_bonusStockCallingHurt = true;
        if (kVa_PLAYER_HurtInBonusLevel != 0u)
            g_callGuest4(*g_runtime, kVa_PLAYER_HurtInBonusLevel, 0u, 0u, 0u, 0u);
        g_bonusStockCallingHurt = false;
        g_bonusGroup.retryArmed = (kVa_LEVELEXIT_eExitState != 0u && r32(g_rdram, kVa_LEVELEXIT_eExitState) == 9u);
        return g_bonusGroup.retryArmed;
    }

    bool pal_bonus_stock_leave(void)
    {
        return returnToBonusDoor(false);
    }

    bool pal_bonus_stock_complete(void)
    {
        return returnToBonusDoor(true);
    }

    bool pal_bonus_stock_take_leave_request(void)
    {
        const bool requested = g_bonusGroup.leaveRequested;
        g_bonusGroup.leaveRequested = false;
        return requested;
    }

    bool pal_bonus_stock_button(uint32_t /*caller*/, int * /*pressed*/)
    {
        return false;
    }

    void pal_bonus_button_result(uint32_t /*caller*/, bool /*pressed*/)
    {
    }

    // ---- Phase 4 Shared Boss & Boss Supply Stock Adapters ----
    uint8_t *pal_boss_stock_rdram(void)
    {
        return g_rdram;
    }

    const PalBossStockAddrs *pal_boss_stock_addrs(void)
    {
        static const PalBossStockAddrs kAddrs = [] {
            PalBossStockAddrs a{};
            a.level = kVa_MAIN_uCurLevel;
            a.state_table = kVa_GAMESTATE_pFSM;
            a.comms_state = kVa_COMMS_Hud ? (kVa_COMMS_Hud + 0x00u) : 0u;
            a.comms_fade = kVa_COMMS_Hud ? (kVa_COMMS_Hud + 0x28u) : 0u;
            a.comms_fade_duration = kVa_COMMS_Hud ? (kVa_COMMS_Hud + 0x2Cu) : 0u;
            a.comms_active = kVa_COMMS_Hud ? (kVa_COMMS_Hud + 0x30u) : 0u;
            a.comms_queue = kVa_COMMS_Queue;
            a.arena_descriptor = kVa_BOSS_pController;
            a.phase_table = kVa_BOSS_pStates;
            a.phase_count = kVa_BOSS_uNumStates;
            a.phase_entry = kVa_BOSS_pActiveState;
            a.spin_angle = kVa_BOSS_fTargetAngle;
            a.spin_direction = kVa_BOSS_fTurnDirection;
            a.spin_dt = kVa_CLOCK_VirtualWorldTimer ? (kVa_CLOCK_VirtualWorldTimer + 0x08u) : 0u;
            a.game_dt = kVa_CLOCK_VirtualWorldTimer ? (kVa_CLOCK_VirtualWorldTimer + 0x08u) : 0u;
            a.sweep_records = kVa_BOSS_WeaponLaser;
            a.hit_count = kVa_BOSS_uHitCount;
            a.hit_flash = kVa_BOSS_WEAPON_fDamagedParticleTimer;
            a.claps_launched = kVa_BOSS_TV_uRingCount;
            a.random_seed = kVa_randseed;
            a.hail_launched = kVa_BOSS_COOKER_uNumMortars;
            a.hail_alternation = kVa_BOSS_COOKER_bMortarsGoLeft;
            a.hail_variant = kVa_BOSS_COOKER_uNumMortarRounds;
            a.hail_rows = kVa_BOSS_WeaponMortar;
            a.hail_lane_seed = kVa_BOSS_WEAPON_fMortarAngle;
            a.hail_lane_mode = kVa_BOSS_WEAPON_bSpawnStunnedParrot;
            a.hail_center = kVa_BOSS_vOrigin;
            a.funnel_rate = kVa_BOSS_TV_fSpinRate;
            a.finale_pickup_active = kVa_BOSS_CrabLock ? (kVa_BOSS_CrabLock + 0x544u) : 0u;
            a.finale_pickup_collected = kVa_BOSS_CrabLock ? (kVa_BOSS_CrabLock + 0x548u) : 0u;
            a.finale_pickup_draw = kVa_BOSS_bRenderCrablock;
            a.finale_part = kVa_BOSS_CrabLock ? (kVa_BOSS_CrabLock + 0x540u) : 0u;
            a.finale_part_attached = kVa_BOSS_CrabLock ? (kVa_BOSS_CrabLock + 0x468u) : 0u;
            a.finale_source = kVa_BOSS_CrabLock ? (kVa_BOSS_CrabLock + 0x550u) : 0u;
            a.finale_destination = kVa_BOSS_CrabLock ? (kVa_BOSS_CrabLock + 0x560u) : 0u;
            a.finale_spin = kVa_BOSS_CrabLock ? (kVa_BOSS_CrabLock + 0x580u) : 0u;
            a.finale_remaining = kVa_BOSS_CrabLock ? (kVa_BOSS_CrabLock + 0x584u) : 0u;
            a.finale_duration = kVa_BOSS_CrabLock ? (kVa_BOSS_CrabLock + 0x588u) : 0u;
            a.phase_time = kVa_BOSS_fTimer;
            a.phase_duration = kVa_BOSS_fMaxTimer;
            a.root_position = kVa_BOSS_Boss ? (kVa_BOSS_Boss + 0x30u) : 0u;
            a.palm_lightning = kVa_BOSS_bArcActive;
            a.palm_lightning_sound = kVa_BOSS_Boss ? (kVa_BOSS_Boss + 0x19Cu) : 0u;
            a.platform_list = kVa_PLATFORM_pList;
            a.crablock_owned = kVa_savegamedata ? (kVa_savegamedata + 0xB6u) : 0u;
            return a;
        }();
        return &kAddrs;
    }

    bool pal_boss_stock_react_to_hit(bool crablock)
    {
        if (!g_rdram || !g_runtime || !g_callGuest7 || kVa_BOSS_pController == 0u)
            return false;
        const uint32_t descriptor = r32(g_rdram, kVa_BOSS_pController);
        const uint32_t fnVa = validVa(descriptor, 0x18u) ? r32(g_rdram, descriptor + (crablock ? 0x14u : 0x10u)) : 0u;
        if (fnVa == 0u)
            return false;
        const uint32_t ret = g_callGuest7(*g_runtime, fnVa, 0u, 0u, 0u, 0u, 0u, 0u, 0u);
        if (!crablock)
            return ret != 0u;
        const uint32_t level = (kVa_MAIN_uCurLevel != 0u) ? r32(g_rdram, kVa_MAIN_uCurLevel) : 0u;
        const uint32_t window = (level == 33u) ? 24u : (level == 34u ? 18u : (level == 35u ? 19u : 0u));
        const uint32_t entry = (kVa_BOSS_pActiveState != 0u) ? r32(g_rdram, kVa_BOSS_pActiveState) : 0u;
        const uint32_t phase = validVa(entry) ? r32(g_rdram, entry) : 0xFFFFFFFFu;
        return window != 0u && phase == window + 3u;
    }

    void pal_boss_stock_stop_palm_sound(uint32_t sound_ptr_va)
    {
        if (g_runtime && g_callGuest7 && kVa_AUDIO_DestroySFXInstance != 0u && sound_ptr_va != 0u)
            g_callGuest7(*g_runtime, kVa_AUDIO_DestroySFXInstance, sound_ptr_va, 0u, 0u, 0u, 0u, 0u, 0u);
    }

    bool pal_boss_stock_request_phase(uint32_t phase)
    {
        return g_runtime && g_callBossPhaseOrig && g_callBossPhaseOrig(*g_runtime, phase) != 0u;
    }

    uint8_t *pal_boss_supply_stock_rdram(void)
    {
        return g_rdram;
    }

    const PalBossSupplyStockAddrs *pal_boss_supply_stock_addrs(void)
    {
        static const PalBossSupplyStockAddrs kAddrs = [] {
            PalBossSupplyStockAddrs a{};
            a.level = kVa_MAIN_uCurLevel;
            a.room = kVa_LEVEL_nActiveSection;
            a.crate = kVa_BOSS_pHealthContainer;
            a.drop = kVa_BOSS_pHealthPickup;
            a.spawn_timer = kVa_BOSS_HealthContainerController;
            a.hp = kVa_Player ? (kVa_Player + 0x31Fu) : 0u;
            a.cat_x = kVa_Player ? (kVa_Player + 0x30u) : 0u;
            a.cat_z = kVa_Player ? (kVa_Player + 0x38u) : 0u;
            a.level_info = kVa_PLAYERPATH_pData;
            a.level_markers = kVa_MARKER_List;
            a.active_boxes = kVa_CONTAINER_pLiveList;
            a.retired_boxes = kVa_CONTAINER_pDeadList;
            a.active_items = kVa_PICKUP_pLiveList;
            a.retired_items = kVa_PICKUP_pDeadList;
            return a;
        }();
        return &kAddrs;
    }

    void pal_boss_supply_stock_retire_drop(uint32_t actor)
    {
        if (!g_rdram || !g_runtime || !validVa(actor, 0x200u) || !g_callSwapListsOrig ||
            !listContains(g_rdram, kVa_PICKUP_pLiveList, actor))
            return;
        if (g_callSwapListsOrig(*g_runtime, actor, kVa_PICKUP_pLiveList, kVa_PICKUP_pDeadList) == 0u)
        {
            const uint32_t attached = r32(g_rdram, actor + 0x1B8u);
            if (validVa(attached, 0x20u))
                w32(g_rdram, attached + 0x1Cu, r32(g_rdram, attached + 0x1Cu) & ~8u);
            if (g_callGuest7 && kVa_OBJTREECOL_RemoveEntityFromTree != 0u)
                g_callGuest7(*g_runtime, kVa_OBJTREECOL_RemoveEntityFromTree, actor, 0u, 0u, 0u, 0u, 0u, 0u);
            if (g_callGuest7 && kVa_OBJTREEREND_RemoveEntityFromTree != 0u)
                g_callGuest7(*g_runtime, kVa_OBJTREEREND_RemoveEntityFromTree, actor, 0u, 0u, 0u, 0u, 0u, 0u);
        }
    }
} // extern "C"
