#pragma once

#include <cstdint>

extern "C"
{
#include "pal-boss.h"
#include "pal-boss-supply.h"
#include "pal-platform-trace.h"
#include "pal-hazard.h"
#include "pal-magic-stock.h"
}

class PS2Runtime;

namespace cith
{
    using StockCallGuest4Fn = uint32_t (*)(PS2Runtime &, uint32_t fnVa, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);
    using StockCallGuest7Fn = uint32_t (*)(PS2Runtime &, uint32_t fnVa, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5, uint32_t a6);
    using StockCallGuestFloat1Fn = void (*)(PS2Runtime &, uint32_t fnVa, float f12);
    using StockCallGuestPtrFloat3Fn = void (*)(PS2Runtime &, uint32_t fnVa, uint32_t a0, float f12, float f13, float f14);
    using StockCallGuestArgsFloatRetFn = float (*)(PS2Runtime &, uint32_t fnVa, uint32_t a0, uint32_t a1, uint32_t a2, float f12);
    using StockCallBossPhaseOrigFn = uint32_t (*)(PS2Runtime &, uint32_t phase);
    using StockSwapListsOrigFn = uint32_t (*)(PS2Runtime &, uint32_t actor, uint32_t fromList, uint32_t toList);

    void stockSyncInit(uint8_t *rdram, PS2Runtime *runtime, StockCallGuest4Fn callGuest4Fn,
                       StockCallGuest7Fn callGuest7Fn,
                       StockCallGuestFloat1Fn callGuestFloat1Fn,
                       StockCallGuestArgsFloatRetFn callGuestArgsFloatRetFn,
                       StockCallBossPhaseOrigFn callBossPhaseOrigFn,
                       StockSwapListsOrigFn callSwapListsOrigFn);
    void stockSyncResetSession();
    void stockSyncSetVisit(uint32_t visit, uint32_t level, uint32_t room);
    uint32_t stockSyncVisit();

    void stockSyncOnFrontendFrame(uint8_t *rdram);
    bool stockSyncCampaignReady();
    void stockSyncOnWorldStep(uint8_t *rdram, PS2Runtime &runtime);
    void stockSyncOnMainRender(uint8_t *rdram, PS2Runtime &runtime);

    bool stockSyncWorldFrozen(uint8_t *rdram);
    bool stockSyncHostPaused();
    bool stockSyncCatFrozen(uint8_t *rdram);
    bool stockSyncCatInactive(const uint8_t *rdram);
    // Guest pause as an overlay (Xbox pal-session.c pause_world_enter): the world keeps running and
    // the stock white fade + blocking LVLLOAD_PauseMenuScreen are skipped. Only the host pause stops a guest.
    bool stockSyncGuestPauseOverlay(uint8_t *rdram);
    // True once per overlay pause: the stock pause audio was never stopped, so skip its resume.
    bool stockSyncTakeOverlayPauseExit();
    bool stockSyncIsGuestAtHostNode(uint8_t *rdram);
    bool stockSyncGetHouseHostCat(float outMat[16]);

    // Gameplay / world sync hooks called from cith_ps2_overrides.cpp
    void stockSyncBeforeRoomPlaced(uint8_t *rdram);
    void stockSyncOnRoomPlaced(uint8_t *rdram);
    void stockSyncOnPickupCreated(uint8_t *rdram, uint32_t actorVa, bool authored, bool boxChild);
    // Xbox pal-pickup-trace.c observe(): taken before PICKUP_Collect while the actor is still live.
    // alreadyCredited: the team has it, so the per-type award is skipped and stock only retires the copy.
    struct PickupCollectBefore
    {
        PalMagicKey key{};
        bool shared = false;
        bool alreadyCredited = false;
        unsigned magic = 0u;
        unsigned livesTarget = 0u;
    };
    PickupCollectBefore stockSyncPickupBeforeCollect(uint8_t *rdram, uint32_t actorVa);
    void stockSyncOnPickupCollected(uint8_t *rdram, const PickupCollectBefore &before);
    void stockSyncOnCheckpointCollected(uint8_t *rdram, uint32_t actorVa);
    void stockSyncOnContainerOpened(uint8_t *rdram, uint32_t boxVa, uint32_t dropContents);
    void stockSyncBeforeContainerUpdate(uint8_t *rdram);
    bool stockSyncReplayingGooSpawn();
    // Call-site classes for pal_enemy_lifecycle_stock_moved (PS2 stand-ins for Xbox return addresses).
    constexpr uint32_t kLifecycleOtherSite = 0u, kLifecycleRetireSite = 1u, kLifecycleRespawnSite = 2u;
    bool stockSyncSkipBubblePickupScan(uint8_t *rdram);
    void stockSyncOnKeyCollected(uint8_t *rdram);
    void stockSyncOnKeyToDoor(uint8_t *rdram);
    uint8_t stockSyncBeforeThingHit(uint8_t *rdram, uint32_t thingVa);
    void stockSyncOnThingHit(uint8_t *rdram, uint32_t thingVa, uint8_t heldBefore);
    void stockSyncBeforeThingCreate(uint8_t *rdram, uint32_t thingVa);
    void stockSyncOnSwitchCreated(uint8_t *rdram, uint32_t actorVa, bool authored);
    void stockSyncOnSwitchTriggerList(uint8_t *rdram, uint32_t childrenVa, uint32_t count,
                                      bool isImmediate, bool isCamera, bool isRestore);
    void stockSyncOnSwitchTurnOff(uint8_t *rdram, uint32_t switchVa);
    void stockSyncOnSwitchChanged(uint8_t *rdram, uint32_t switchVa, uint16_t value);
    void stockSyncOnPlatformCreated(uint8_t *rdram, uint32_t actorVa, bool authored, bool directAuthored,
                                    uint32_t rowVa, uint32_t firstRowVa);
    void stockSyncOnPlatformFramePre(uint8_t *rdram);
    void stockSyncOnPlatformFramePost(uint8_t *rdram);
    void stockSyncOnPlatformRotatePre(uint8_t *rdram, uint32_t actorVa, PalPlatformRotateState *st);
    void stockSyncOnPlatformRotatePost(uint8_t *rdram, const PalPlatformRotateState *st);
    void stockSyncOnPlatformCrumblePre(uint8_t *rdram, uint32_t actorVa, PalPlatformCrumbleState *st);
    void stockSyncOnPlatformCrumblePost(uint8_t *rdram, const PalPlatformCrumbleState *st);
    void stockSyncOnPlatformRiderPre(uint8_t *rdram, uint32_t actorVa, PalPlatformRiderState *st);
    void stockSyncOnPlatformRiderPost(uint8_t *rdram, const PalPlatformRiderState *st);
    bool stockSyncShouldSkipPlatformRiderSteer(uint8_t *rdram, uint32_t actorVa);
    bool stockSyncOnPlatformSplinePre(uint8_t *rdram, uint32_t actorVa, uint32_t ctrlVa, float dt, bool emitter,
                                      PalPlatformSplineState *st, float *appliedOut);
    void stockSyncOnPlatformSplinePost(uint8_t *rdram, const PalPlatformSplineState *st);
    void stockSyncOnHazardCreated(uint8_t *rdram, unsigned kind, uint32_t actorVa, bool authored,
                                  uint32_t recordVa, uint32_t firstVa, unsigned placementId);
    bool stockSyncOnHazardStepPre(uint8_t *rdram, unsigned kind, uint32_t actorVa, uint32_t timelineVa,
                                  float dt, uint32_t skipEvents, PalHazardStepState *st, float *appliedOut);
    void stockSyncOnHazardStepPost(uint8_t *rdram, const PalHazardStepState *st);
    void stockSyncOnEntitySwapLists(uint8_t *rdram, uint32_t callerPc, uint32_t actorVa,
                                    uint32_t fromListVa, uint32_t toListVa, uint32_t result,
                                    bool fromPickupCollect, uint32_t lifecycleSite);
    void stockSyncOnEnemyCaptured(uint8_t *rdram, uint32_t actorVa, bool looseGoo);
    bool stockSyncIsEntityRemoteHeld(uint8_t *rdram, uint32_t actorVa);
    void stockSyncOnGooDispenserDeposit(uint8_t *rdram, uint32_t objVa, uint32_t proxyVa, uint32_t mode, bool wasIdle);
    void stockSyncOnGooDispenserOutput(uint8_t *rdram, uint32_t machineStateVa, uint32_t slotVa);
    void stockSyncOnPickupSlotCollected(uint8_t *rdram, uint32_t slotVa);
    bool stockSyncCanLaunchCarried(uint8_t *rdram);
    void stockSyncOnWeaponFired(uint8_t *rdram);
    bool stockSyncInterceptCatHurt(uint8_t *rdram);
    bool stockSyncInterceptCatKill(uint8_t *rdram);
    // Rescue bubble (1:1 with coop/pal-team-stock.c on Xbox):
    // Revive on a fresh press of fire, stomp or shield (Square / Circle / Triangle), never jump or move.
    // Xbox revive input: a new Square/Circle/Triangle press in the live Cat update (DYNAM_Update).
    void stockSyncPollRevivePad(uint8_t *rdram);
    // Replaces DYNAM_PollDeathHeight while Co-op owns deaths: -1 = run stock, 0 = alive,
    // 1 = the fall was taken as Down (stock's inline switch to the falling-death state is skipped).
    int stockSyncPollFallDeath(uint8_t *rdram);
    // True while the local Cat is Down: DYNAM_Update and HULLCOL_DoPlayerCollision are replaced
    // by the rail-following rescue float (call stockSyncFloatDownedCat instead of DYNAM_Update).
    bool stockSyncDownedCatFloats(uint8_t *rdram);
    void stockSyncFloatDownedCat(uint8_t *rdram, PS2Runtime &runtime);
    // True while the local Cat floats in the rescue bubble.
    bool stockSyncFloatSweepActive();
    // printf-style debug line, written only when CITH_FLOAT_TRACE is set (1 = stderr, else a file path).
    void stockSyncFloatTrace(const char *fmt, ...);
    bool stockSyncFloatTraceEnabled();
    // F5: debug log on/off. Returns the new state.
    bool stockSyncFloatTraceToggle();
    // Object QA (CITH_PAL_OBJECT_QA=1): see cith_ps2_object_qa.h. Its F12 freeze holds this game's update while
    // network and rendering run on, like the Xbox object QA freeze.
    bool stockSyncQaEnabled();
    // Stock level/section loaded and no exit or load running (Xbox level_ready).
    bool stockSyncLevelReady(const uint8_t *rdram);
    bool stockSyncTeamGameplay(const uint8_t *rdram);
    bool stockSyncCatHeldDown(const uint8_t *rdram);
    bool stockSyncDownCatInGameplay(const uint8_t *rdram);
    // Xbox release_float_pose, e.g. when a teleporter takes over the downed Cat.
    void stockSyncReleaseFloatPose(uint8_t *rdram);
    void stockSyncOnLevelExitStart(uint8_t *rdram);
    void stockSyncOnQuinnStoryCheck(uint8_t *rdram, uint16_t storyBefore, uint32_t exitBefore);
    void stockSyncOnPauseQuitCheck(uint8_t *rdram, uint32_t exitBefore);
    void stockSyncBeforeLevelExitControl(uint8_t *rdram);
    void stockSyncOnLevelExitControl(uint8_t *rdram);
    void stockSyncOnPart2Pre(uint8_t *rdram, PS2Runtime &runtime);
    void stockSyncOnPart2Post(uint8_t *rdram, PS2Runtime &runtime);
    bool stockSyncInProjectileReplay();
    void stockSyncOnBonusDoorAccepted(uint8_t *rdram, uint32_t exitBefore);
    bool stockSyncInterceptBonusFail(uint8_t *rdram);
    bool stockSyncInterceptBonusCrystal(uint8_t *rdram);
    bool stockSyncInterceptBonusCrystalGhost(uint8_t *rdram);
    bool stockSyncOnBonusRetryButton(uint8_t *rdram, uint32_t btnMask, int *pressedOut);
    bool stockSyncInterceptBonusPauseQuit(uint8_t *rdram);
    bool stockSyncOnScriptsUpdatePre(uint8_t *rdram, bool *catchingUpOut);
    void stockSyncOnScriptsUpdatePost(uint8_t *rdram, bool catchingUp);
    bool stockSyncIsBonusEntryScriptActive(uint8_t *rdram);
    void stockSyncOnTriggerActionSwitchPost(uint8_t *rdram, bool bonusEntry);
    void stockSyncOnScriptCameraUpdatePre(uint8_t *rdram);
    bool stockSyncTryDrawRemoteDialogue(uint8_t *rdram, void (*drawStock)(void));
    bool stockSyncOnDialogueButton(uint8_t *rdram, uint32_t port, uint32_t btnMask, uint32_t mode, int *outPressed);
    void stockSyncOnBossInit(uint8_t *rdram);
    void stockSyncOnBossCommsEnqueue(uint8_t *rdram, PalBossCommsKind kind, uint32_t text, uint32_t mode,
                                     uint32_t portrait, uint32_t audio, bool accepted);
    bool stockSyncOnBossDialogueUpdatePre(uint8_t *rdram);
    void stockSyncOnBossDialogueUpdatePost(uint8_t *rdram, bool closing);
    void stockSyncOnBossStepPre(uint8_t *rdram, PalBossStepFrame *st);
    void stockSyncOnBossStepPost(uint8_t *rdram, const PalBossStepFrame *st);
    void stockSyncOnBossSpinAdvancePre(uint8_t *rdram, float speed);
    void stockSyncOnBossSpinMatrixPre(uint8_t *rdram);
    void stockSyncOnBossSweepUpdatePre(uint8_t *rdram, float delta, bool starting);
    bool stockSyncOnBossPhasePre(uint8_t *rdram, PalBossPhaseCaller caller, uint32_t phase, PalBossPhaseFrame *st);
    void stockSyncOnBossPhasePost(uint8_t *rdram, const PalBossPhaseFrame *st, bool accepted);
    bool stockSyncInterceptBossPalmWindup(uint8_t *rdram);
    void stockSyncOnBossBarragePre(uint8_t *rdram, PalBossBarrageFrame *st);
    void stockSyncOnBossBarragePost(uint8_t *rdram, const PalBossBarrageFrame *st);
    void stockSyncOnBossProjectilePre(uint8_t *rdram, PalBossProjectileFrame *st);
    void stockSyncOnBossProjectilePost(uint8_t *rdram, const PalBossProjectileFrame *st);
    void stockSyncOnBossSupplyTickPre(uint8_t *rdram, PalBossSupplyTickFrame *st);
    void stockSyncOnBossSupplyTickPost(uint8_t *rdram, const PalBossSupplyTickFrame *st);
    void stockSyncAfterPlayerWeaponUpdate(uint8_t *rdram);
    void stockSyncAfterPlayerWeaponRender(uint8_t *rdram, PS2Runtime &runtime);
    void stockSyncAfterRenderBubbles(uint8_t *rdram, PS2Runtime &runtime, uint32_t drawCtx, StockCallGuestPtrFloat3Fn callPtrFloat3Fn);
    void stockSyncPublishCampaignNow(uint8_t *rdram);
    void stockSyncPullCampaignBeforeLevelLoad(uint8_t *rdram, PS2Runtime &runtime);
    void stockSyncLateJoinArm(uint32_t level, uint32_t room);
    void stockSyncLateJoinDirectArm(uint32_t level, uint32_t room);
    void stockSyncOnLoadCatalogPost(uint8_t *rdram, PS2Runtime &runtime);
    void stockSyncOnLoadRoomPre(uint8_t *rdram);
    void stockSyncBeforeHubUpdate(uint8_t *rdram);
    void stockSyncOnHubUpdate(uint8_t *rdram, PS2Runtime &runtime);
    // Guest House route through the stock House handlers (Xbox __wrap_sub_0011EE30 / house_route_button).
    enum class StockHouseSite
    {
        Waiting,
        Walking,
        Confirm
    };
    bool stockSyncHouseStick(uint8_t *rdram, bool waiting);
    int stockSyncHouseButton(uint8_t *rdram, StockHouseSite site, uint32_t mask);
    bool stockSyncSkipGuestAutoSave();

} // namespace cith
