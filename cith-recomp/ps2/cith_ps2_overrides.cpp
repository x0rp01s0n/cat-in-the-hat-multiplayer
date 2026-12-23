#include "cith_ps2_addrs.h"
#include "cith_ps2_coop.h"
#include "cith_ps2_fmv.h"
#include "cith_ps2_gl_gs.h"
#include "cith_ps2_object_qa.h"
#include "cith_ps2_pal_bridge.h"
#include "cith_ps2_stock_sync.h"
#include "cith_settings.h"
#include "cith_version.h"
#include "../shared/cith_menu_core.h"
#include "game_overrides.h"
#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"

extern "C" {
#include "pal-bonus-chase.h"
#include "pal-player.h"
#include "pal-boss.h"
#include "pal-bonus-sync.h"
#include "pal-boss-supply.h"
#include "pal-enemy-projectile.h"
#include "pal-enemy-stock.h"
#include "pal-join-address.h"
#include "pal-lobby.h"
#include "pal-menu-paint.h"
#include "pal-net.h"
#include "pal-online-ui.h"
#include "pal-nickname.h"
#include "pal-net.h"
#include "pal-object-qa.h"
#include "pal-pause.h"
#include "pal-spectator.h"
}

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <mutex>
#include <thread>
#include <unordered_map>

extern void ps2_set_vif1_irq_callback(std::function<void(uint16_t mark, uint32_t code)> cb);
void ps2_set_vblank_period_us(uint32_t microseconds) noexcept;
#ifdef CITH_PS2_HAS_VU1_AOT
extern void cith_register_vu1_aot();
#endif

#ifdef CITH_PS2_HAS_OVERLAYS
extern void cith_register_overlay_frontend(PS2Runtime &runtime);
extern void cith_register_overlay_hub(PS2Runtime &runtime);
#endif
#ifdef CITH_PS2_HAS_LEVEL_OVERLAYS
extern void cith_register_overlay_test(PS2Runtime &runtime);
extern void cith_register_overlay_level(PS2Runtime &runtime);
#endif

namespace
{
    using namespace cith_ps2_addrs;

    constexpr uint32_t kFrontendRelBaseVa = 0x01E00000u;
    constexpr uint32_t kHubRelBaseVa      = 0x01E40000u;
    constexpr uint32_t kTestRelBaseVa     = 0x01E80000u;
    constexpr uint32_t kLevelRelBaseVa    = 0x01E90000u;
    constexpr uint32_t kRelRegionMaxBytes = 0x00040000u; // 256 KiB max for FRONTEND/HUB
    constexpr uint32_t kSmallRelMaxBytes  = 0x00010000u; // 64 KiB max for TEST/LEVEL
    constexpr uint32_t kVif1IsrStackTop   = 0x01E7FEF0u; // Dedicated 16 KiB ISR stack in unused gap

    // Untouched scratch memory above LEVEL.REL (0x01EA0000..0x01EAFFFF, 64 KiB):
    //   0x01EA2000..0x01EA2FFF : Persistent FRONTEND native Menu / MenuItem / ComboData / string pool (4 KiB)
    //   0x01EA3000..0x01EA3FFF : Persistent PAUSEMENU native Menu / MenuItem / ComboData / string pool (4 KiB)
    //   0x01EA4000..0x01EA40FF : Registered host callback VAs for native MENU_ITEM_CALLBACK
    //   0x01EA9000..0x01EAFDFF : Rotating temporary string buffer (44 x 640 B = 28160 B)
    constexpr uint32_t kTmpStrBase         = 0x01EA9000u;
    constexpr uint32_t kTmpStrSlotSize     = 640u;
    constexpr uint32_t kTmpStrSlotCount    = 44u;
    constexpr uint32_t kFeMenuPoolBase     = 0x01EA2000u;
    constexpr uint32_t kFeMenuPoolSize     = 0x1000u;
    constexpr uint32_t kPmMenuPoolBase     = 0x01EA3000u;
    constexpr uint32_t kPmMenuPoolSize     = 0x1000u;

    constexpr uint32_t kFnVa_ConfirmExit      = 0x01EA4000u;
    constexpr uint32_t kFnVa_SoundDefaults    = 0x01EA4010u;
    constexpr uint32_t kFnVa_SelectLang0      = 0x01EA4020u; // + i*0x10 for i=0..4
    constexpr uint32_t kFnVa_MpHostNew        = 0x01EA4070u;
    constexpr uint32_t kFnVa_MpDirectIp       = 0x01EA4080u;
    constexpr uint32_t kFnVa_MpJoinLan0       = 0x01EA4090u; // + i*0x10 for i=0..2
    constexpr uint32_t kFnVa_PauseEditProfile   = 0x01EA40C0u;
    constexpr uint32_t kFnVa_FeOpenBrowser      = 0x01EA40D0u;
    constexpr uint32_t kFnVa_PauseLobbySettings = 0x01EA40E0u;

    constexpr uint32_t kLangDefine_Modern    = 0x7F000001u;
    constexpr uint32_t kLangDefine_Oldschool = 0x7F000002u;

    constexpr uint32_t kMenuStructSize   = 0x34u;
    constexpr uint32_t kMenuItemSize     = 0x10u;
    constexpr uint32_t kMenuItemCallback = 4u;
    constexpr uint32_t kRowHidden        = 3u;
    constexpr unsigned kLanResultsMax    = 3u;

    constexpr float kLobbyNameX = 420.0f;
    constexpr float kLobbyNameY = 366.0f;

    struct GuestMenuPool
    {
        uint32_t base = 0u;
        uint32_t size = 0u;
        uint32_t cursor = 0u;
    };

    uint32_t g_guestGp = 0u;
    uint32_t g_tmpStrCursor = 0u;
    GuestMenuPool g_fePool{kFeMenuPoolBase, kFeMenuPoolSize, 0u};
    GuestMenuPool g_pmPool{kPmMenuPoolBase, kPmMenuPoolSize, 0u};

    // Active EE context for extern "C" pal_menu_paint_* bridge
    uint8_t *g_paintRdram = nullptr;
    PS2Runtime *g_paintRt = nullptr;

    // Native FRONTEND custom menu pointers
    uint32_t g_feMainMenuVa = 0u;
    uint32_t g_feExitConfirmMenuVa = 0u;
    uint32_t g_feLobbyMenuVa = 0u;
    uint32_t g_feHostMenuVa = 0u;
    uint32_t g_feResultsMenuVa = 0u;
    uint32_t g_feStockLoadMenuVa = 0u;
    uint32_t g_feLanguageMenuVa = 0u;
    uint32_t g_feSoundMenuVa = 0u;
    uint32_t g_feScreenAlignMenuVa = 0u;
    uint32_t g_feControlsComboVa = 0u;
    uint32_t g_feLangCaptionVas[cith::kLanguageCount]{};
    uint32_t g_feLobbyTitleVa = 0u;
    uint32_t g_feHostTitleVa = 0u;
    uint32_t g_feResultsTitleVa = 0u;
    uint32_t g_feServerCaptionVas[kLanResultsMax]{};
    bool g_frontendRenderedThisFrame = false;

    void clearFrontendMenuVas()
    {
        g_feMainMenuVa = 0u;
        g_feExitConfirmMenuVa = 0u;
        g_feLobbyMenuVa = 0u;
        g_feHostMenuVa = 0u;
        g_feResultsMenuVa = 0u;
        g_feStockLoadMenuVa = 0u;
        g_feLanguageMenuVa = 0u;
        g_feSoundMenuVa = 0u;
        g_feScreenAlignMenuVa = 0u;
        g_feControlsComboVa = 0u;
        g_feLobbyTitleVa = 0u;
        g_feHostTitleVa = 0u;
        g_feResultsTitleVa = 0u;
        g_frontendRenderedThisFrame = false;
    }

    // Native PAUSEMENU custom menu pointers
    uint32_t g_pmRootMenuVa = 0u;
    uint32_t g_pmEditProfileRowVa = 0u;
    uint32_t g_pmLobbySettingsRowVa = 0u;
    uint32_t g_pmSaveRowVa = 0u;
    uint32_t g_pmHubRowVa = 0u;
    uint32_t g_pmLanguageMenuVa = 0u;
    uint32_t g_pmSoundMenuVa = 0u;
    uint32_t g_pmScreenAlignMenuVa = 0u;
    uint32_t g_pmControlsComboVa = 0u;
    uint32_t g_pmLangCaptionVas[cith::kLanguageCount]{};

    // Multiplayer menu & modal editor state (1:1 port of coop/pal-menu.c & coop/pal-pause-nickname.c)
    enum class HostChoice : uint8_t
    {
        Idle = 0,
        WaitNew = 1,
        WaitLoad = 2,
    };
    HostChoice g_hostChoice = HostChoice::Idle;
    uint16_t g_pendingLoadSlot = 0u;
    uint32_t g_prevInputMenuVa = 0u;
    uint32_t g_profileMenuVa = 0u;
    bool g_joinEditorActive = false;
    bool g_addressEditorActive = false;
    bool g_pauseOwnsProfileEditor = false;
    bool g_pauseOwnsLobbySettings = false;
    bool g_loadProfileDrawPending = false;
    bool g_suppressStockMenuStrings = false;
    uint32_t g_lastMpClickGen = 0u;
    uint32_t g_lastMpRightClickGen = 0u;

    // Unified cross-target menu/hitbox/mouse state (shared C11 core in shared/cith_menu_core.c)
    CithMenuCoreState g_menuCore{};
    int g_prevMasterSliderVal = 8;

    // Native Display Menu state (1:1 port of cith-recomp/display_menu.c:1193-1655)
    enum DisplayFocus : int
    {
        DISP_FOCUS_WINDOW   = 0,
        DISP_FOCUS_ASPECT   = 1,
        DISP_FOCUS_SCALE    = 2,
        DISP_FOCUS_APPLY    = 3,
        DISP_FOCUS_DEFAULTS = 4,
        DISP_FOCUS_BACK     = 5,
    };
    constexpr int kDisplayDropdownVisible = 4;

    struct NativeDisplayMenuState
    {
        bool open = false;
        bool wantReturn = false;
        bool draftFullscreen = false;
        bool draftWidescreen = true;
        int draftScale = 1;
        int focus = DISP_FOCUS_ASPECT;
        bool dropdownOpen = false;
        int dropdownScroll = 0;
        int dropdownSel = 1;
        bool confirmOpen = false;
        bool confirmYes = true;
        uint32_t lastLeftClickGen = 0u;
        uint32_t lastRightClickGen = 0u;
        uint32_t prevNavMask = 0u;
    };
    NativeDisplayMenuState g_disp{};

    inline CithGuestMem makePs2GuestMem(uint8_t *rdram)
    {
        return CithGuestMem{rdram, PS2_RAM_MASK, 0x00100000u, PS2_RAM_SIZE};
    }

    inline CithFontMetricsCfg makePs2FontCfg()
    {
        return CithFontMetricsCfg{kVa_FONT_FontStyle, 0x0A08u, 10u, 8u};
    }

    PS2Runtime::RecompiledFunction g_orig_IO_LoadFilePermIfTrue = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LVLLOAD_Loading = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FMV_PlayFullScreen = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FMV_PlayFullScreenQuit = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FMV_PlayExclusive = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FMV_Play = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FMV_Render = nullptr;
    PS2Runtime::RecompiledFunction g_orig_fmv_playpss_close = nullptr;
    PS2Runtime::RecompiledFunction g_orig_sceMpegIsEnd = nullptr;
    // Native movie playback (cith_ps2_fmv.cpp): set while FMV_PlayExclusive runs, and while the
    // movie it started plays through the native player instead of the emulated IPU/CD path.
    bool g_fmvInExclusive = false;
    bool g_fmvNative = false;
    uint64_t g_fmvUploadedSerial = 0u;
    PS2Runtime::RecompiledFunction g_orig_EFFECTS_StartFadeToWhite = nullptr;
    PS2Runtime::RecompiledFunction g_orig_AUDIO_FadeDown = nullptr;
    PS2Runtime::RecompiledFunction g_orig_AUDIO_ResumeAfterPauseMenu = nullptr;
    PS2Runtime::RecompiledFunction g_orig_UPDATE_MenuUpdate = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LANGSEL_SelectLanguage = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LANGSEL_Exit = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAD_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_MTRX_C_MakeFrustum = nullptr;
    PS2Runtime::RecompiledFunction g_orig_HUD_SetupAnimRenderState = nullptr;
    PS2Runtime::RecompiledFunction g_orig_HUD_RenderSprite = nullptr;
    PS2Runtime::RecompiledFunction g_orig_HUD_RenderString = nullptr;
    PS2Runtime::RecompiledFunction g_orig_HUDPICKUP_RenderEmitter = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_RenderBossHealth = nullptr;
    PS2Runtime::RecompiledFunction g_orig_COMMS_Render = nullptr;
    PS2Runtime::RecompiledFunction g_orig_VU1OBJECT_UploadProjectionMatrix = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYER_Render = nullptr;
    PS2Runtime::RecompiledFunction g_orig_ANIM_Render = nullptr;
    PS2Runtime::RecompiledFunction g_orig_ANIM_RenderListItem = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRACTAL_LIGHTENING_Render = nullptr;
    PS2Runtime::RecompiledFunction g_orig_AUDIO_Initialise = nullptr;
    PS2Runtime::RecompiledFunction g_orig_AUDIO_SetUserVolume = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LSTRINGS_GetStringWithDefine = nullptr;
    PS2Runtime::RecompiledFunction g_orig_STRING_ClearBuffer = nullptr;
    PS2Runtime::RecompiledFunction g_orig_STRING_AddStringEx = nullptr;
    PS2Runtime::RecompiledFunction g_orig_STRING_GetStringWidth = nullptr;
    PS2Runtime::RecompiledFunction g_orig_STRING_SetupFont = nullptr;
    PS2Runtime::RecompiledFunction g_orig_STRING_RenderStrings = nullptr;
    PS2Runtime::RecompiledFunction g_orig_STRING_RenderString = nullptr;
    PS2Runtime::RecompiledFunction g_orig_HUB_RenderDisplayData = nullptr;
    PS2Runtime::RecompiledFunction g_orig_RENDER_MainRender = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAUSEMENU_BuildMenu = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAUSEMENU_HandleMenu = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAUSEMENU_Render = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAUSEMENU_SoundInit = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAUSEMENU_SoundExit = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAUSEMENU_ScreenAlignInit = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAUSEMENU_ScreenAlignHandler = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAUSEMENU_ScreenAlignRender = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAUSEMENU_ScreenAlignExit = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_BuildMenu = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_HandleMenu = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_RenderMenu = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_Render = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_StartUpdate = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_SoundInit = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_SoundExit = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_ScreenAlignInit = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_ScreenAlignHandler = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_ScreenAlignRender = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_ScreenAlignExit = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_UpdateLoadState = nullptr;
    PS2Runtime::RecompiledFunction g_orig_FRONTEND_LoadGameClick = nullptr;
    PS2Runtime::RecompiledFunction g_orig_UPDATE_WorldUpdateBeforePlayer = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYER_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_CREATION_PlaceObjects = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PICKUP_Collect = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PICKUP_Collect_Restart = nullptr;
    PS2Runtime::RecompiledFunction g_orig_CONTAINER_Open = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PICKUP_Collect_KeyEx = nullptr;
    PS2Runtime::RecompiledFunction g_orig_KEY_ToDoor = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SWITCH_Create = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SWITCH_TriggerListContents = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SWITCH_TurnOff = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LVLLOAD_LoadLevel = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LEVEL_InitialiseLevelSection = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLATFORM_Create = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLATFORM_UpdatePlatforms = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLATFORM_UpdateRotate = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLATFORM_UpdateCrumble = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLATFORM_UpdateNormal = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLATFORM_UpdateIntelligent = nullptr;
    PS2Runtime::RecompiledFunction g_orig_OBJECTPATH_UpdatePathFollower = nullptr;
    PS2Runtime::RecompiledFunction g_orig_OBJINT_Create = nullptr;
    PS2Runtime::RecompiledFunction g_orig_OBJEMIT_Create = nullptr;
    PS2Runtime::RecompiledFunction g_orig_OBJGEN_Create = nullptr;
    PS2Runtime::RecompiledFunction g_orig_OBJSCRIPT_HandleScript = nullptr;
    PS2Runtime::RecompiledFunction g_orig_ENTITYLINK_SwapBetweenLists = nullptr;
    PS2Runtime::RecompiledFunction g_orig_UPDATE_Part2 = nullptr;
    PS2Runtime::RecompiledFunction g_orig_ANIM_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOUNCER_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_ROAMER_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_ENEMY_RequestAction = nullptr;
    PS2Runtime::RecompiledFunction g_orig_THROWER_FireWeapon = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SHOOTER_FireWeapon = nullptr;
    PS2Runtime::RecompiledFunction g_orig_ENEMY_KillEnemy = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LVLEXITDOOR_Update = nullptr;
    struct HookKillEnemyFrame
    {
        uint32_t savedRa;
        bool mass;
    };
    std::vector<HookKillEnemyFrame> g_killEnemyMassFrames;
    PS2Runtime::RecompiledFunction g_orig_SNAIL_CreateWeaponParticleEffect = nullptr;
    PS2Runtime::RecompiledFunction g_orig_WEAPONS_Create = nullptr;
    PS2Runtime::RecompiledFunction g_orig_AUDIO_PlaySFXPoint = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LVLWATER_UpdateRiseInfo = nullptr;
    PS2Runtime::RecompiledFunction g_orig_OBJGEN_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_OBJEMIT_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_ENEMY_CollectEnemy = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYERWEAPON_IsEntityCaptured = nullptr;
    PS2Runtime::RecompiledFunction g_orig_OBJINT_HandleWeaponCollision = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYERWEAPON_TriggerPickupFromGooBoomDispenser = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYERWEAPON_FireWeapon = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYERWEAPON_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYERWEAPON_Render = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYERWEAPON_RenderBubbles = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SHADOW_Render = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SAVEGAME_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYER_HurtPlayer = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYER_HurtPlayer_NO_INVULNERABLE = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYER_KillPlayer = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYER_KillPlayer_IMMEDIATE = nullptr;
    PS2Runtime::RecompiledFunction g_orig_DYNAM_PollDeathHeight = nullptr;
    PS2Runtime::RecompiledFunction g_orig_DYNAM_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_HULLCOL_DoPlayerCollision = nullptr;
    PS2Runtime::RecompiledFunction g_orig_GOOBALLOON_TriggerTimer = nullptr;
    PS2Runtime::RecompiledFunction g_orig_MOVEDEVICE_CheckCollision = nullptr;
    PS2Runtime::RecompiledFunction g_orig_ROCKET_CheckCollision = nullptr;
    PS2Runtime::RecompiledFunction g_orig_HOOKLINE_CheckCollision = nullptr;
    PS2Runtime::RecompiledFunction g_orig_HULLCOL_DoSimplePlayerSwitchCollision = nullptr;
    PS2Runtime::RecompiledFunction g_orig_TELEPORTER_PollForUseRequest = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SCRIPTS_PlayScriptNamed = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LEVEL_Init = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYERPATH_InitialiseAtStartOfPath = nullptr;
    PS2Runtime::RecompiledFunction g_orig_COLSWITCH_TriggerByPlayer = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LEVEL_SetPathTag = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SCRIPTS_LevelLeave = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LVLEXITDOOR_LoadBonusLevel = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYER_HurtInBonusLevel = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PICKUP_Collect_BonusCrystal = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PICKUP_Collect_BonusCrystalGhost = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAD_CheckButtonState = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SCRIPTS_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_COLSWITCH_TriggerCallback = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SCRIPTS_UpdateCamera = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SAVEGAME_GiveKeyToCat = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SAVEGAME_PutKeyInDoor = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LVLEXITDOOR_TransferKeyToDoor = nullptr;
    PS2Runtime::RecompiledFunction g_orig_THING_Hit = nullptr;
    PS2Runtime::RecompiledFunction g_orig_THING_Create = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PICKUP_Collect_Magic = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PICKUP_Create = nullptr;
    PS2Runtime::RecompiledFunction g_orig_CONTAINER_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PICKUP_Collect_Life = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PICKUP_Collect_ClapperBoard = nullptr;
    PS2Runtime::RecompiledFunction g_orig_QUINN_TriggerCutscene = nullptr;
    PS2Runtime::RecompiledFunction g_orig_QUINN_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PAUSEMENU_QuitHandler = nullptr;
    PS2Runtime::RecompiledFunction g_orig_LVLEXIT_LevelExitControl = nullptr;
    PS2Runtime::RecompiledFunction g_orig_PLAYERWEAPON_HandleEnemyPickupCollisions = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SAVEGAME_Init = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SAVEGAME_InitLoadedTree = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SAVEGAME_InitialScreen = nullptr;
    PS2Runtime::RecompiledFunction g_orig_SAVEGAME_CalculatePercentageComplete = nullptr;
    PS2Runtime::RecompiledFunction g_orig_CAMERA_GenerateMatrix = nullptr;
    bool g_skipAutoSavePrompt = false;
    bool g_savedAutoSaveSuppressFlag = false;
    uint32_t g_savedAutoSaveSuppressVal = 0u;
    std::vector<uint32_t> g_cameraGenFrames;
    PS2Runtime::RecompiledFunction g_orig_HUB_Init = nullptr;
    PS2Runtime::RecompiledFunction g_orig_HUB_UpdateStates = nullptr;
    PS2Runtime::RecompiledFunction g_orig_HUB_GalleryHandler = nullptr;
    PS2Runtime::RecompiledFunction g_orig_HUB_GalleryRender = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_Init = nullptr;
    PS2Runtime::RecompiledFunction g_orig_COMMS_QueueData = nullptr;
    PS2Runtime::RecompiledFunction g_orig_COMMS_Update = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_UpdateEx = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_IncrementTargetAngle = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_SetToFaceTargetAngle = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_WEAPON_UpdateLasers = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_RequestState = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_TV_UpdateStatePhase1Throw = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_TOYBOX_UpdateStatePhase1Throw = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_COOKER_UpdateStatePhase2Fire = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_WEAPON_UpdatePlayerWeapon = nullptr;
    PS2Runtime::RecompiledFunction g_orig_BOSS_UpdateHealthContainer = nullptr;
    PS2Runtime::RecompiledFunction g_orig_sceSifCallRpc = nullptr;
    thread_local bool g_inStockBossPhaseOrig = false;
    thread_local bool g_inStockSwapListsOrig = false;

    bool g_inHudAnimSetup = false;
    bool g_timerClockInit = false;
    std::chrono::steady_clock::time_point g_timerClockOrigin{};
    uint64_t g_timerClockLastTicks = 1000ull;

    struct HookHudFrame
    {
        uint32_t savedRa = 0u;
        bool wantWide = false;
        uint32_t patchedObjVa = 0u;
        float savedOrigX = 0.0f;
        float savedOrigY = 0.0f;
        bool patchedY = false;
    };
    struct HookTwoDPlacementFrame
    {
        uint32_t savedRa = 0u;
        CithPs2TwoDPlacement prevPlacement = CithPs2TwoDPlacement::Auto;
        uint32_t patchedObjVa = 0u;
        float savedOrigY = 0.0f;
        bool patchedY = false;
        uint32_t patchedPosVa = 0u;
        float savedPosX = 0.0f;
        bool flushOnExit = false; // GS packets queued under a temporary placement must be kicked first
    };
    struct HookHudStringFrame
    {
        uint32_t savedRa = 0u;
        CithPs2TwoDPlacement prevLabelPlacement = CithPs2TwoDPlacement::Auto;
        uint32_t patchedObjVa = 0u;
        float savedOrigY = 0.0f;
        bool patchedY = false;
    };
    struct HookHubDisplayFrame
    {
        uint32_t savedRa = 0u;
        bool guestMasked = false;
        uint32_t saved10 = 0u;
        uint32_t saved14 = 0u;
        uint32_t saved18 = 0u;
        uint32_t saved1C = 0u;
    };
    struct HookFmvFrame
    {
        uint32_t savedRa = 0u;
        bool isQuit = false;
    };
    struct HookFeRenderMenuFrame
    {
        uint32_t savedRa = 0u;
        bool suppress = false;
        bool prevSuppress = false;
    };
    struct HookStringRenderFrame
    {
        uint32_t savedRa = 0u;
        bool hasOverlayPanel = false;
        bool dispOpen = false;
        bool feProfileModal = false;
        bool pmProfileModal = false;
        bool pmLobbySettingsModal = false;
        bool feAddressModal = false;
        bool feBrowserModal = false;
        bool loadProfileCard = false;
        bool feLobbySummary = false;
        bool feResultsBanner = false;
        bool feHostModal = false;
        bool feGuestLobbyModal = false;
        bool roomCodeBar = false;
        bool allowWatermarks = false;
    };

    std::vector<HookFmvFrame> g_fmvFrames;
    std::vector<uint32_t> g_langselFrames;
    std::vector<HookHudFrame> g_hudSetupFrames;
    std::vector<HookTwoDPlacementFrame> g_hudSpriteFrames;
    std::vector<HookHudStringFrame> g_hudStringFrames;
    std::vector<HookTwoDPlacementFrame> g_pickupBurstFrames;
    std::vector<HookTwoDPlacementFrame> g_bossHealthFrames;
    std::vector<HookTwoDPlacementFrame> g_commsFrames;
    std::vector<HookTwoDPlacementFrame> g_stringRenderOneFrames;
    std::vector<HookHubDisplayFrame> g_hubDisplayFrames;
    std::vector<uint32_t> g_audioInitFrames;
    std::vector<uint32_t> g_audioVolFrames;
    std::vector<uint32_t> g_lstringsFrames;
    std::vector<uint32_t> g_lstringBlockFrames;
    PS2Runtime::RecompiledFunction g_orig_LSTRINGS_GetStringFromBlock = nullptr;
    std::vector<HookStringRenderFrame> g_stringRenderFrames;
    std::vector<uint32_t> g_fractalFrames;
    std::vector<uint32_t> g_feBuildFrames;
    std::vector<uint32_t> g_pmBuildFrames;
    std::vector<HookFeRenderMenuFrame> g_feRenderMenuFrames;
    std::vector<HookFeRenderMenuFrame> g_feRenderFrames;
    std::vector<uint32_t> g_soundInitFrames;
    std::vector<uint32_t> g_soundExitFrames;
    std::vector<uint32_t> g_dispInitFrames;
    std::vector<uint32_t> g_dispExitFrames;
    std::vector<uint32_t> g_padFrames;
    std::vector<uint32_t> g_creationFrames;
    std::vector<uint32_t> g_keyCollectFrames;
    std::vector<uint32_t> g_keyToDoorFrames;
    std::vector<uint32_t> g_hubUpdateFrames;
    struct HookRenderBubblesFrame
    {
        uint32_t savedRa = 0u;
        uint32_t drawCtx = 0u;
    };
    std::vector<uint32_t> g_weaponUpdateFrames;
    std::vector<uint32_t> g_weaponRenderFrames;
    std::vector<HookRenderBubblesFrame> g_weaponBubblesFrames;
    std::vector<uint32_t> g_shadowRenderFrames;
    std::vector<uint32_t> g_feLoadClickFrames;
    std::vector<uint32_t> g_initLoadedTreeFrames;
    std::vector<uint32_t> g_mainRenderFrames;
    uint64_t g_mainRenderSeq = 0u;
    std::atomic<uint64_t> g_saveUpdateFrameSeq{0u};

    // Save/load screens (SAVEGAME_Update) have no MENU, so the shared menu mouse never sees them. Their slot
    // rows and button prompts are recorded while they are drawn and hit-tested after the update.
    enum class SaveUiHit : uint8_t { None, Slot, Confirm, Back };
    struct SaveUiRect
    {
        float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    };
    struct SaveUiMouse
    {
        SaveUiHit recording = SaveUiHit::None;
        int slotCount = 0;
        std::array<SaveUiRect, 4> slots{};
        int confirmCount = 0;
        std::array<SaveUiRect, 4> confirm{};
        int backCount = 0;
        std::array<SaveUiRect, 4> back{};
        bool gensSynced = false;
        uint32_t lastMoveGen = 0u, lastLeftGen = 0u, lastRightGen = 0u;
    } g_saveUi;
    std::vector<uint32_t> g_saveUpdateFrames;
    std::vector<uint32_t> g_galleryRenderFrames;
    struct GalleryUiMouse
    {
        bool gensSynced = false;
        uint32_t lastMoveGen = 0u, lastLeftGen = 0u, lastRightGen = 0u;
        uint32_t lastState = 0xFFFFFFFFu;
        uint64_t lastCallMs = 0u;
    } g_galleryUi;
    uint32_t g_lastHandledEscapeGen = 0u;

    struct HookActorArgFrame
    {
        uint32_t savedRa = 0u;
        uint32_t actorVa = 0u;
    };
    struct HookPlatCreateFrame
    {
        uint32_t savedRa = 0u;
        bool authored = false;
        bool directAuthored = false;
        uint32_t rowVa = 0u;
        uint32_t firstRowVa = 0u;
    };
    struct HookPlatUpdateFrame
    {
        uint32_t savedRa = 0u;
        bool isFrame = false;
    };
    struct HookPlatRotateFrame
    {
        uint32_t savedRa = 0u;
        PalPlatformRotateState state{};
    };
    struct HookPlatCrumbleFrame
    {
        uint32_t savedRa = 0u;
        PalPlatformCrumbleState state{};
    };
    struct HookPlatRiderFrame
    {
        uint32_t savedRa = 0u;
        PalPlatformRiderState state{};
    };
    struct HookPlatSplineFrame
    {
        uint32_t savedRa = 0u;
        float origDt = 0.0f;
        PalPlatformSplineState state{};
    };
    struct HookHazardCreateFrame
    {
        uint32_t savedRa = 0u;
        unsigned kind = 0u;
        bool authored = false;
        uint32_t recordVa = 0u;
        uint32_t firstVa = 0u;
        unsigned placementId = 0u;
    };
    struct HookHazardStepFrame
    {
        uint32_t savedRa = 0u;
        float origDt = 0.0f;
        PalHazardStepState state{};
    };
    struct HookSwapListsFrame
    {
        uint32_t savedRa = 0u;
        uint32_t actorVa = 0u;
        uint32_t fromListVa = 0u;
        uint32_t toListVa = 0u;
        bool fromPickupCollect = false;
        uint32_t lifecycleSite = 0u;
    };
    struct HookGooDepositFrame
    {
        uint32_t savedRa = 0u;
        uint32_t objVa = 0u;
        uint32_t proxyVa = 0u;
        uint32_t mode = 0u;
        bool wasIdle = false;
    };
    struct HookQuinnFrame
    {
        uint32_t savedRa = 0u;
        uint16_t storyBefore = 0u;
        uint32_t exitBefore = 0u;
    };
    struct HookExitStateFrame
    {
        uint32_t savedRa = 0u;
        uint32_t exitBefore = 0u;
    };
    std::vector<HookExitStateFrame> g_levelLeaveFrames;
    struct HookPickupCollisionFrame
    {
        uint32_t savedRa = 0u;
        std::array<bool, 12> wasActive{};
    };
    struct HookAnimUpdateFrame
    {
        uint32_t savedRa = 0u;
        float origDt = 0.0f;
    };
    struct HookRoamerFrame
    {
        uint32_t savedRa = 0u;
        PalEnemyRoamerState state{};
    };
    struct HookEnemyActionFrame
    {
        uint32_t savedRa = 0u;
        PalEnemyActionState state{};
    };
    struct HookWeaponCreateFrame
    {
        uint32_t savedRa = 0u;
        PalEnemyLaunchState state{};
    };
    struct HookPadButtonFrame
    {
        uint32_t savedRa = 0u;
        uint32_t btnMask = 0u;
        bool isRetry = false;
        bool isPauseQuit = false;
        uint32_t port = 0u;
        uint32_t mode = 0u;
        bool isDialogue = false;
        bool isSaveInitCancel = false;
        int houseSite = -1; // cith::StockHouseSite of a guest's House handler query
    };
    struct HookScriptsUpdateFrame
    {
        uint32_t savedRa = 0u;
        bool catchingUp = false;
    };
    struct HookColSwitchFrame
    {
        uint32_t savedRa = 0u;
        bool bonusEntry = false;
    };
    struct HookBossCommsEnqueueFrame
    {
        uint32_t savedRa = 0u;
        PalBossCommsKind kind = PAL_BOSS_COMMS_NONE;
        uint32_t text = 0u;
        uint32_t mode = 0u;
        uint32_t portrait = 0u;
        uint32_t audio = 0u;
    };
    struct HookBossDialogueUpdateFrame
    {
        uint32_t savedRa = 0u;
        bool closing = false;
    };
    struct HookBossStepFrame
    {
        uint32_t savedRa = 0u;
        PalBossStepFrame state{};
    };
    struct HookBossPhaseFrame
    {
        uint32_t savedRa = 0u;
        PalBossPhaseFrame state{};
    };
    struct HookBossBarrageFrame
    {
        uint32_t savedRa = 0u;
        PalBossBarrageFrame state{};
    };
    struct HookBossProjectileFrame
    {
        uint32_t savedRa = 0u;
        PalBossProjectileFrame state{};
    };
    struct HookBossSupplyTickFrame
    {
        uint32_t savedRa = 0u;
        PalBossSupplyTickFrame state{};
    };
    struct HookPickupCollectFrame
    {
        uint32_t savedRa = 0u;
        uint32_t actorVa = 0u;
        cith::PickupCollectBefore before{};
    };
    std::vector<HookPickupCollectFrame> g_pickupCollectFrames;
    std::vector<uint32_t> g_pickupCreateFrames;
    std::vector<HookActorArgFrame> g_checkpointFrames;
    struct HookContainerOpenFrame
    {
        uint32_t savedRa = 0u;
        uint32_t boxVa = 0u;
        uint32_t dropContents = 0u;
    };
    std::vector<HookContainerOpenFrame> g_containerFrames;
    struct HookSwitchCreateFrame
    {
        uint32_t savedRa = 0u;
        bool authored = false;
    };
    struct HookSwitchTriggerFrame
    {
        uint32_t savedRa = 0u;
        uint32_t childrenVa = 0u;
        uint32_t count = 0u;
        bool isImmediate = false;
        bool isCamera = false;
        bool isRestore = false;
    };
    struct HookLoadCatalogFrame
    {
        uint32_t savedRa = 0u;
        bool fromLoading = false;
    };
    std::vector<HookSwitchCreateFrame> g_switchCreateFrames;
    std::vector<HookSwitchTriggerFrame> g_switchTriggerFrames;
    std::vector<HookActorArgFrame> g_switchOffFrames;
    std::vector<HookLoadCatalogFrame> g_loadCatalogFrames;
    std::vector<HookActorArgFrame> g_enemyCollectFrames;
    std::vector<HookActorArgFrame> g_gooOutputFrames;
    std::vector<HookExitStateFrame> g_bonusLoadFrames;
    std::vector<uint32_t> g_part2Frames;
    std::vector<uint32_t> g_levelInitFrames;
    struct HookQaSpawnFrame
    {
        uint32_t savedRa;
        bool roomSpawn;
        PalObjectQARoomSpawn spawn;
    };
    std::vector<HookQaSpawnFrame> g_qaSpawnFrames;
    std::vector<HookAnimUpdateFrame> g_animUpdateFrames;
    std::vector<HookRoamerFrame> g_roamerContactFrames;
    std::vector<HookEnemyActionFrame> g_enemyActionFrames;
    std::vector<uint32_t> g_throwerFireFrames;
    std::vector<uint32_t> g_shooterFireFrames;
    std::vector<HookWeaponCreateFrame> g_weaponCreateFrames;
    std::vector<HookPadButtonFrame> g_padButtonFrames;
    std::vector<HookScriptsUpdateFrame> g_scriptsUpdateFrames;
    std::vector<HookColSwitchFrame> g_colSwitchFrames;
    struct HookTeleportUseFrame
    {
        uint32_t savedRa = 0u;
        bool waived = false;
        uint32_t ground = 0u;
    };
    std::vector<HookTeleportUseFrame> g_teleportUseFrames;
    constexpr uint32_t kCatOnGroundFlag = 0x10000000u; // DYNAM_bfFlags, == Xbox CAT_ON_GROUND
    constexpr uint32_t kSwitchBurstBubbleTag = 0x100u;  // COLSWITCH_TriggerCallback -> DYNAMBUBBLE_BurstBubble
    std::vector<HookPlatCreateFrame> g_platCreateFrames;
    std::vector<HookPlatUpdateFrame> g_platUpdateFrames;
    std::vector<HookPlatRotateFrame> g_platRotateFrames;
    std::vector<HookPlatCrumbleFrame> g_crumbleFrames;
    std::vector<HookPlatRiderFrame> g_platRiderFrames;
    std::vector<HookPlatSplineFrame> g_platSplineFrames;
    std::vector<HookHazardCreateFrame> g_hazardCreateFrames;
    std::vector<HookHazardStepFrame> g_hazardStepFrames;
    std::vector<HookSwapListsFrame> g_swapListsFrames;
    std::vector<HookGooDepositFrame> g_gooDepositFrames;
    std::vector<uint32_t> g_giveKeyFrames;
    std::vector<uint32_t> g_bossInitFrames;
    std::vector<HookBossCommsEnqueueFrame> g_bossCommsEnqueueFrames;
    std::vector<HookBossDialogueUpdateFrame> g_bossDialogueUpdateFrames;
    std::vector<HookBossStepFrame> g_bossStepFrames;
    std::vector<HookBossPhaseFrame> g_bossPhaseFrames;
    std::vector<HookBossBarrageFrame> g_bossBarrageFrames;
    std::vector<HookBossProjectileFrame> g_bossProjectileFrames;
    std::vector<HookBossSupplyTickFrame> g_bossSupplyTickFrames;
    std::vector<uint32_t> g_putKeyFrames;
    std::vector<uint32_t> g_transferKeyFrames;
    struct HookThingHitFrame
    {
        uint32_t savedRa = 0u;
        uint32_t thingVa = 0u;
        uint8_t heldBefore = 0u;
    };
    std::vector<HookThingHitFrame> g_thingHitFrames;
    std::vector<HookQuinnFrame> g_quinnCutsceneFrames;
    std::vector<HookQuinnFrame> g_quinnUpdateFrames;
    std::vector<HookExitStateFrame> g_pauseQuitFrames;
    uint32_t g_pauseQuitMouseBtn = 0u;
    uint32_t g_pauseQuitLastMenuVa = 0u;
    uint32_t g_pauseQuitLastLeftGen = 0u;
    uint32_t g_pauseQuitLastRightGen = 0u;
    std::vector<uint32_t> g_lvlExitCtrlFrames;
    std::vector<uint32_t> g_weaponFireFrames;
    std::vector<HookPickupCollisionFrame> g_pickupColFrames;
    bool g_suppressVolumeSave = false;

    constexpr uint32_t kHudItemStride = 0x4Cu;
    constexpr uint32_t kStringQueueCap = 150u;
    constexpr uint32_t kStringRecordStride = 0x30u;
    constexpr uint32_t kStringRecordsOff = 0x1000u;
    constexpr uint32_t kStringCountOff = 0x2C24u;
    std::array<CithPs2TwoDPlacement, kStringQueueCap> g_stringSlotPlacement{};
    CithPs2TwoDPlacement g_activeHudLabelPlacement = CithPs2TwoDPlacement::Auto;
    CithPs2TwoDPlacement g_forcedStringPlacement = CithPs2TwoDPlacement::Auto;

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
    inline float rdF32(const uint8_t *rdram, uint32_t va)
    {
        float v = 0.0f;
        std::memcpy(&v, rdram + (va & PS2_RAM_MASK), 4);
        return v;
    }
    inline int16_t rdS16(const uint8_t *rdram, uint32_t va)
    {
        int16_t v = 0;
        std::memcpy(&v, rdram + (va & PS2_RAM_MASK), 2);
        return v;
    }
    inline void wr32(uint8_t *rdram, uint32_t va, uint32_t v)
    {
        std::memcpy(rdram + (va & PS2_RAM_MASK), &v, 4);
    }
    inline void wr64(uint8_t *rdram, uint32_t va, uint64_t v)
    {
        std::memcpy(rdram + (va & PS2_RAM_MASK), &v, 8);
    }
    inline void wr16(uint8_t *rdram, uint32_t va, uint16_t v)
    {
        std::memcpy(rdram + (va & PS2_RAM_MASK), &v, 2);
    }
    inline void wr8(uint8_t *rdram, uint32_t va, uint8_t v)
    {
        rdram[va & PS2_RAM_MASK] = v;
    }

    uint32_t allocPool(GuestMenuPool &pool, uint8_t *rdram, uint32_t bytes, uint32_t align = 16u)
    {
        pool.cursor = (pool.cursor + (align - 1u)) & ~(align - 1u);
        if (pool.cursor + bytes > pool.size)
            return pool.base;
        const uint32_t va = pool.base + pool.cursor;
        pool.cursor += bytes;
        std::memset(rdram + (va & PS2_RAM_MASK), 0, bytes);
        return va;
    }

    uint32_t allocPoolString(GuestMenuPool &pool, uint8_t *rdram, const char *s, uint32_t minBytes = 48u)
    {
        const size_t len = s ? std::strlen(s) : 0u;
        const uint32_t sz = std::max<uint32_t>(minBytes, static_cast<uint32_t>(len + 1u));
        const uint32_t va = allocPool(pool, rdram, sz, 4u);
        char *dst = reinterpret_cast<char *>(rdram + (va & PS2_RAM_MASK));
        if (s && len > 0)
            std::memcpy(dst, s, std::min<size_t>(len, sz - 1u));
        dst[std::min<size_t>(len, sz - 1u)] = '\0';
        return va;
    }

    void writeGuestLabel(uint8_t *rdram, uint32_t va, size_t maxBytes, const char *text)
    {
        if (va < 0x00100000u || va >= PS2_RAM_SIZE || maxBytes == 0u)
            return;
        char *dst = reinterpret_cast<char *>(rdram + (va & PS2_RAM_MASK));
        size_t i = 0u;
        for (; text && text[i] != '\0' && i + 1u < maxBytes; ++i)
        {
            const unsigned char ch = static_cast<unsigned char>(text[i]);
            dst[i] = (ch >= ' ' && ch <= '~') ? static_cast<char>(ch) : ' ';
        }
        dst[i] = '\0';
    }

    uint32_t writeTmpCString(uint8_t *rdram, const char *str, size_t len)
    {
        const uint32_t slot = (g_tmpStrCursor++) % kTmpStrSlotCount;
        const uint32_t va = kTmpStrBase + slot * kTmpStrSlotSize;
        char *dst = reinterpret_cast<char *>(rdram + (va & PS2_RAM_MASK));
        const size_t copyLen = std::min<size_t>(len, kTmpStrSlotSize - 1u);
        if (str && copyLen > 0)
            std::memcpy(dst, str, copyLen);
        dst[copyLen] = '\0';
        return va;
    }

    uint32_t writeTmpCString(uint8_t *rdram, const char *str)
    {
        return writeTmpCString(rdram, str, str ? std::strlen(str) : 0u);
    }

    constexpr uint32_t kGuestCallFrameStride = 0x1000u;
    constexpr unsigned kGuestCallMaxDepth = 20u;
    thread_local unsigned g_guestCallDepth = 0u;

    // Allocates an isolated 4 KiB EE guest stack frame inside the unused 0x01E68000..0x01E7FEF0 gap
    // so re-entrant VIF1 MARK callbacks (e.g. SPDMA_StartDMA -> BLIT_UploadTextureViaVIF1Mark) never
    // clobber the outer guest call's saved $ra / $s0-$s7 registers.
    struct GuestStackScope
    {
        unsigned depth = 0u;
        bool active = false;

        GuestStackScope()
        {
            if (g_guestCallDepth < kGuestCallMaxDepth)
            {
                depth = g_guestCallDepth++;
                active = true;
            }
            else
            {
                depth = kGuestCallMaxDepth - 1u;
            }
        }
        ~GuestStackScope()
        {
            if (active && g_guestCallDepth > 0u)
                --g_guestCallDepth;
        }
        GuestStackScope(const GuestStackScope &) = delete;
        GuestStackScope &operator=(const GuestStackScope &) = delete;

        uint32_t sp() const
        {
            return kVif1IsrStackTop - depth * kGuestCallFrameStride;
        }
    };

    void runGuestLoop(PS2Runtime &rt, uint8_t *rdram, R5900Context &ctx)
    {
        uint32_t iters = 0u;
        while (ctx.pc != 0u && iters < 65536u)
        {
            auto fn = rt.lookupFunction(ctx.pc);
            if (!fn)
                break;
            fn(rdram, &ctx, &rt);
            ++iters;
        }
    }

    uint32_t callGuest4(PS2Runtime &rt, uint32_t fnAddr, uint32_t a0, uint32_t a1 = 0u, uint32_t a2 = 0u, uint32_t a3 = 0u)
    {
        if (fnAddr == 0u)
            return 0u;
        PS2Runtime::ScopedHostGuestCall hostCallGuard(rt);
        GuestStackScope stack;
        uint8_t *rdram = rt.memory().getRDRAM();
        R5900Context ctx{};
        ctx.r[4]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a0)));
        ctx.r[5]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a1)));
        ctx.r[6]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a2)));
        ctx.r[7]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a3)));
        ctx.r[28] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(g_guestGp)));
        ctx.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(stack.sp())));
        ctx.r[31] = _mm_set_epi64x(0, 0);
        ctx.pc = fnAddr;
        runGuestLoop(rt, rdram, ctx);
        return getRegU32(&ctx, 2);
    }

    uint32_t callGuest7(PS2Runtime &rt, uint32_t fnAddr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
                        uint32_t a4, uint32_t a5, uint32_t a6)
    {
        if (fnAddr == 0u)
            return 0u;
        PS2Runtime::ScopedHostGuestCall hostCallGuard(rt);
        GuestStackScope stack;
        uint8_t *rdram = rt.memory().getRDRAM();
        R5900Context ctx{};
        ctx.r[4]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a0)));
        ctx.r[5]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a1)));
        ctx.r[6]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a2)));
        ctx.r[7]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a3)));
        ctx.r[8]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a4)));
        ctx.r[9]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a5)));
        ctx.r[10] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a6)));
        ctx.r[28] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(g_guestGp)));
        ctx.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(stack.sp())));
        ctx.r[31] = _mm_set_epi64x(0, 0);
        ctx.pc = fnAddr;
        runGuestLoop(rt, rdram, ctx);
        return getRegU32(&ctx, 2);
    }

    void callGuestFloat1(PS2Runtime &rt, uint32_t fnAddr, float f12)
    {
        if (fnAddr == 0u)
            return;
        PS2Runtime::ScopedHostGuestCall hostCallGuard(rt);
        GuestStackScope stack;
        uint8_t *rdram = rt.memory().getRDRAM();
        R5900Context ctx{};
        ctx.f[12] = f12;
        ctx.r[28] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(g_guestGp)));
        ctx.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(stack.sp())));
        ctx.r[31] = _mm_set_epi64x(0, 0);
        ctx.pc = fnAddr;
        runGuestLoop(rt, rdram, ctx);
    }

    void callGuestPtrFloat3(PS2Runtime &rt, uint32_t fnAddr, uint32_t a0, float f12, float f13, float f14)
    {
        if (fnAddr == 0u)
            return;
        PS2Runtime::ScopedHostGuestCall hostCallGuard(rt);
        GuestStackScope stack;
        uint8_t *rdram = rt.memory().getRDRAM();
        R5900Context ctx{};
        ctx.r[4]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a0)));
        ctx.f[12] = f12;
        ctx.f[13] = f13;
        ctx.f[14] = f14;
        ctx.r[28] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(g_guestGp)));
        ctx.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(stack.sp())));
        ctx.r[31] = _mm_set_epi64x(0, 0);
        ctx.pc = fnAddr;
        runGuestLoop(rt, rdram, ctx);
    }

    float callGuestArgsFloatRet(PS2Runtime &rt, uint32_t fnAddr, uint32_t a0, uint32_t a1, uint32_t a2, float f12)
    {
        if (fnAddr == 0u)
            return 0.0f;
        PS2Runtime::ScopedHostGuestCall hostCallGuard(rt);
        GuestStackScope stack;
        uint8_t *rdram = rt.memory().getRDRAM();
        R5900Context ctx{};
        ctx.r[4]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a0)));
        ctx.r[5]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a1)));
        ctx.r[6]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a2)));
        ctx.f[12] = f12;
        ctx.r[28] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(g_guestGp)));
        ctx.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(stack.sp())));
        ctx.r[31] = _mm_set_epi64x(0, 0);
        ctx.pc = fnAddr;
        runGuestLoop(rt, rdram, ctx);
        return ctx.f[0];
    }

    bool callerIs(PS2Runtime *rt, uint32_t savedRa, uint32_t callerFnVa)
    {
        if (!rt || savedRa == 0u || callerFnVa == 0u)
            return false;
        const auto raFn = rt->lookupFunction(savedRa);
        return raFn && raFn == rt->lookupFunction(callerFnVa);
    }

    uint32_t callOrigGuestLoop(PS2Runtime &rt, PS2Runtime::RecompiledFunction origFn, uint32_t entryPc,
                               uint32_t a0, uint32_t a1 = 0u, uint32_t a2 = 0u)
    {
        if (!origFn || entryPc == 0u)
            return 0u;
        PS2Runtime::ScopedHostGuestCall hostCallGuard(rt);
        GuestStackScope stack;
        uint8_t *rdram = rt.memory().getRDRAM();
        R5900Context ctx{};
        ctx.r[4]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a0)));
        ctx.r[5]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a1)));
        ctx.r[6]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(a2)));
        ctx.r[28] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(g_guestGp)));
        ctx.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(stack.sp())));
        ctx.r[31] = _mm_set_epi64x(0, 0);
        ctx.pc = entryPc;
        origFn(rdram, &ctx, &rt);
        runGuestLoop(rt, rdram, ctx);
        return getRegU32(&ctx, 2);
    }

    struct ScopedBoolGuard
    {
        bool &flag;
        bool prev;
        explicit ScopedBoolGuard(bool &f, bool val = true) : flag(f), prev(f) { flag = val; }
        ~ScopedBoolGuard() { flag = prev; }
        ScopedBoolGuard(const ScopedBoolGuard &) = delete;
        ScopedBoolGuard &operator=(const ScopedBoolGuard &) = delete;
    };

    uint32_t callBossPhaseOrig(PS2Runtime &rt, uint32_t phase)
    {
        ScopedBoolGuard guard(g_inStockBossPhaseOrig);
        return callOrigGuestLoop(rt, g_orig_BOSS_RequestState, kVa_BOSS_RequestState, phase);
    }

    uint32_t callSwapListsOrig(PS2Runtime &rt, uint32_t actor, uint32_t fromList, uint32_t toList)
    {
        ScopedBoolGuard guard(g_inStockSwapListsOrig);
        return callOrigGuestLoop(rt, g_orig_ENTITYLINK_SwapBetweenLists, kVa_ENTITYLINK_SwapBetweenLists,
                                 actor, fromList, toList);
    }

    // ps2_syscalls::sceSifCallRpc dispatches non-zero endFunction via EeScheduler::invokeCurrent(),
    // which throws EeDispatcherTransfer{}. Inside nested host-to-guest calls (e.g. callBossPhaseOrig
    // -> BOSS_RequestState -> AUDIO_* -> SOUND_FlushIOPCommand -> SOUND_SIFTransfer), that unwinds
    // out of SOUND_FlushIOPCommand before it clears the EE command queue and out of the host hook.
    // Run the end-callback synchronously via callGuest4 instead when g_guestCallDepth > 0.
    void hook_sceSifCallRpc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!g_orig_sceSifCallRpc)
            return;
        if (g_guestCallDepth == 0u || !runtime)
        {
            g_orig_sceSifCallRpc(rdram, ctx, runtime);
            return;
        }

        const uint32_t sp = getRegU32(ctx, 29);
        const uint32_t sendSizeReg = getRegU32(ctx, 8);
        const uint32_t recvBufReg  = getRegU32(ctx, 9);
        const uint32_t recvSizeReg = getRegU32(ctx, 10);
        const uint32_t endFnReg    = getRegU32(ctx, 11);
        const uint32_t endParamReg = rd32(rdram, sp + 0x00u);

        const uint32_t sendSizeStk = rd32(rdram, sp + 0x10u);
        const uint32_t recvBufStk  = rd32(rdram, sp + 0x14u);
        const uint32_t recvSizeStk = rd32(rdram, sp + 0x18u);
        const uint32_t endFnStk    = rd32(rdram, sp + 0x1Cu);
        const uint32_t endParamStk = rd32(rdram, sp + 0x20u);

        const auto looksLikeGuestPtr = [](uint32_t v)
        {
            if (v == 0u)
                return true;
            const uint32_t norm = v & 0x1FFFFFFFu;
            return norm >= 0x10000u && norm < PS2_RAM_SIZE;
        };
        const auto looksLikeSize = [](uint32_t v)
        {
            return v <= 0x02000000u;
        };
        const auto plausiblePack = [&](uint32_t sendSize, uint32_t recvBuf, uint32_t recvSize, uint32_t endFn)
        {
            return looksLikeSize(sendSize) &&
                   looksLikeGuestPtr(recvBuf) &&
                   looksLikeSize(recvSize) &&
                   (endFn == 0u || looksLikeGuestPtr(endFn));
        };

        const bool regPlausible = plausiblePack(sendSizeReg, recvBufReg, recvSizeReg, endFnReg);
        const bool stkPlausible = plausiblePack(sendSizeStk, recvBufStk, recvSizeStk, endFnStk);
        bool useReg = true;
        if (!regPlausible && stkPlausible)
        {
            const bool regHasCb = endFnReg != 0u && looksLikeGuestPtr(endFnReg);
            const bool stkHasCb = endFnStk != 0u && looksLikeGuestPtr(endFnStk);
            if (!(regHasCb && !stkHasCb))
                useReg = false;
        }

        const uint32_t savedEndFn = useReg ? endFnReg : endFnStk;
        const uint32_t savedEndParam = useReg ? endParamReg : endParamStk;
        if (savedEndFn == 0u)
        {
            g_orig_sceSifCallRpc(rdram, ctx, runtime);
            return;
        }

        const __m128i savedT3 = ctx->r[11];
        if (useReg)
            ctx->r[11] = _mm_setzero_si128();
        else
            wr32(rdram, sp + 0x1Cu, 0u);

        g_orig_sceSifCallRpc(rdram, ctx, runtime);

        if (useReg)
            ctx->r[11] = savedT3;
        else
            wr32(rdram, sp + 0x1Cu, savedEndFn);

        if (static_cast<int32_t>(getRegU32(ctx, 2)) == 0)
        {
            uint32_t cbFn = savedEndFn;
            if (!runtime->hasFunction(cbFn) && cbFn >= 0x10000u && runtime->hasFunction(cbFn - 0x10000u))
                cbFn -= 0x10000u;
            if (runtime->hasFunction(cbFn))
                callGuest4(*runtime, cbFn, savedEndParam);
        }
    }

    // ---- Native BMPFONT Text Queuer (converts 0..255 Xbox RGBA -> PS2 0..128 GS MODULATE RGBA) ----
    inline uint8_t scaleRgba255ToGs128(uint8_t v)
    {
        return static_cast<uint8_t>((static_cast<uint32_t>(v) + 1u) >> 1);
    }

    unsigned measureBmpFontTextWidth(const uint8_t *rdram, const char *text, unsigned limit = 0xFFFFu)
    {
        if (!rdram || !text || kVa_FONT_FontStyle == 0u)
            return 0u;
        unsigned width = 0u;
        for (unsigned i = 0u; i < limit && text[i] != '\0'; ++i)
        {
            const uint32_t ch = static_cast<unsigned char>(text[i]);
            width += rdram[(kVa_FONT_FontStyle + 0x0A08u + ch * 10u + 8u) & PS2_RAM_MASK];
        }
        return width;
    }

    void queueCustomBmpFontText(uint8_t *rdram, PS2Runtime *rt, const char *text,
                                int16_t x, int16_t y, float scale,
                                uint8_t r255, uint8_t g255, uint8_t b255, uint8_t a255 = 255u)
    {
        if (!rdram || !rt || !g_orig_STRING_AddStringEx || !text || !text[0] || kVa_STRING_Format == 0u)
            return;
        const size_t len = std::min<size_t>(std::strlen(text), kTmpStrSlotSize - 1u);
        if (len == 0u)
            return;

        uint8_t savedFmt[0x30];
        uint8_t *fmtPtr = rdram + (kVa_STRING_Format & PS2_RAM_MASK);
        std::memcpy(savedFmt, fmtPtr, sizeof(savedFmt));

        std::memset(fmtPtr, 0, sizeof(savedFmt));
        const uint16_t flags = 0x0028u; // FONT_FLAG_SCALED (0x08) | FONT_FLAG_SHADOW (0x20)
        const uint16_t depth = 1u;
        std::memcpy(fmtPtr + 0x00u, &x, 2);
        std::memcpy(fmtPtr + 0x02u, &y, 2);
        std::memcpy(fmtPtr + 0x04u, &flags, 2);
        std::memcpy(fmtPtr + 0x06u, &depth, 2);
        std::memcpy(fmtPtr + 0x08u, &scale, 4);
        fmtPtr[0x0Cu] = scaleRgba255ToGs128(r255);
        fmtPtr[0x0Du] = scaleRgba255ToGs128(g255);
        fmtPtr[0x0Eu] = scaleRgba255ToGs128(b255);
        fmtPtr[0x0Fu] = scaleRgba255ToGs128(a255);
        fmtPtr[0x24u] = 1u; // Font 1 (BMPFONT)

        const uint32_t strVa = writeTmpCString(rdram, text, len);
        R5900Context ctx{};
        ctx.r[4]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(strVa)));
        ctx.r[5]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(len)));
        ctx.r[6]  = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(len)));
        GuestStackScope stack;
        ctx.r[28] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(g_guestGp)));
        ctx.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(stack.sp())));
        ctx.r[31] = _mm_set_epi64x(0, 0);
        ctx.pc = kVa_STRING_AddStringEx;
        g_orig_STRING_AddStringEx(rdram, &ctx, rt);

        std::memcpy(fmtPtr, savedFmt, sizeof(savedFmt));
    }

    void queueNoticeCaptionThunk(uint8_t *rdram, const char *text, int16_t x, int16_t y,
                                 float scale, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        if (g_paintRt)
            queueCustomBmpFontText(rdram, g_paintRt, text, x, y, scale, r, g, b, a);
    }

    void clearQueuedStringsPreserveFormat(uint8_t *rdram, PS2Runtime &rt);
    void flushQueuedStringsDirect(uint8_t *rdram, PS2Runtime &rt, CithPs2TwoDPlacement placement);

    // Object QA panel, 1:1 with coop/pal-spectator-hint.c queue_qa_panel (left-anchored 640x480 layout).
    void drawObjectQaPanel(uint8_t *rdram, PS2Runtime &rt)
    {
        const char *category = pal_object_qa_category();
        if (!category)
            return;
        constexpr float kX = 15.0f, kY = 318.0f, kW = 288.0f, kH = 107.0f, kInset = 10.0f;
        PalMenuVertex panel[18];
        pal_menu_paint_rect(panel, kX, kY, kW, kH, 0xFF545C60u);
        pal_menu_paint_rect(panel + 6, kX + 1.0f, kY + 1.0f, kW - 2.0f, kH - 2.0f, 0xFF202629u);
        pal_menu_paint_rect(panel + 12, kX, kY, kW, 2.0f, 0xFFDAB667u);
        if (kVa_SPDMA_StartDMA != 0u)
            callGuest4(rt, kVa_SPDMA_StartDMA, 0u);
        const CithPs2TwoDPlacement prev = cithGlGsGetTwoDPlacement();
        cithGlGsSetTwoDPlacement(CithPs2TwoDPlacement::Left);
        cithGlGsDrawMenuQuads2D(panel, 18u);
        cithGlGsSetTwoDPlacement(prev);

        const auto line = [&](const char *text, float y, float scale, bool subdued) {
            const unsigned width = measureBmpFontTextWidth(rdram, text);
            const float maxWidth = kW - 2.0f * kInset;
            if (width > 0u && static_cast<float>(width) * scale > maxWidth)
                scale = maxWidth / static_cast<float>(width);
            const uint8_t c = subdued ? 192u : 255u;
            queueCustomBmpFontText(rdram, &rt, text, static_cast<int16_t>(kX + kInset), static_cast<int16_t>(kY + y),
                                   scale, c, c, c, 255u);
        };
        char heading[72];
        std::snprintf(heading, sizeof(heading), "Object QA: %s (%s)%s", category,
                      pal_object_qa_instances() ? "Instances" : "Types", pal_object_qa_frozen() ? "  Frozen" : "");
        const char *target = pal_object_qa_caption();
        clearQueuedStringsPreserveFormat(rdram, rt);
        line(heading, 8.0f, 0.70f, false);
        line(target && target[0] ? target : "No target selected", 35.0f, 0.63f, false);
        line("F6 Types/Instances   F7 Type   F9 Teleport", 63.0f, 0.49f, true);
        line("F10 Prev   F11 Next   F12 Freeze", 83.0f, 0.49f, true);
        flushQueuedStringsDirect(rdram, rt, CithPs2TwoDPlacement::Left);
    }

    void queueBmpFontCentered(uint8_t *rdram, PS2Runtime *rt, const char *text,
                              float cx, float cy, float maxW, float scale,
                              uint8_t r, uint8_t g, uint8_t b)
    {
        if (!text || !text[0])
            return;
        const unsigned px = measureBmpFontTextWidth(rdram, text);
        if (px > 0u && static_cast<float>(px) * scale > maxW)
            scale = maxW / static_cast<float>(px);
        const int16_t x = static_cast<int16_t>(cx - static_cast<float>(px) * scale * 0.5f);
        const int16_t y = static_cast<int16_t>(cy - 6.0f - scale * 12.0f);
        queueCustomBmpFontText(rdram, rt, text, x, y, scale, r, g, b, 255u);
    }

    void queueBmpFontLeft(uint8_t *rdram, PS2Runtime *rt, const char *text,
                          float lx, float cy, float maxW, float scale,
                          uint8_t r, uint8_t g, uint8_t b)
    {
        if (!text || !text[0])
            return;
        const unsigned px = measureBmpFontTextWidth(rdram, text);
        if (px > 0u && static_cast<float>(px) * scale > maxW)
            scale = maxW / static_cast<float>(px);
        const int16_t y = static_cast<int16_t>(cy - 6.0f - scale * 12.0f);
        queueCustomBmpFontText(rdram, rt, text, static_cast<int16_t>(lx), y, scale, r, g, b, 255u);
    }

    bool nativeTexQueueEnabled()
    {
        static const bool s_enabled = []() {
            const char *v = std::getenv("CITH_PS2_NATIVE_TEXQ");
            if (!v || v[0] == '\0')
                return true;
            return std::strcmp(v, "0") != 0;
        }();
        return s_enabled;
    }

    struct NativeTexSnapEntry
    {
        uint64_t hash = 0u;
        std::shared_ptr<const std::vector<uint8_t>> bytes;
    };
    std::unordered_map<uint64_t, NativeTexSnapEntry> g_nativeTexSnaps;

    std::shared_ptr<const std::vector<uint8_t>> getOrSnapshotTexBytes(
        const uint8_t *rdram, uint32_t physAddr, uint32_t byteSize, uint64_t &outHash)
    {
        outHash = cithGlGsHashBytes64(rdram + physAddr, byteSize);
        const uint64_t key = (static_cast<uint64_t>(physAddr) << 32u) | static_cast<uint64_t>(byteSize);
        auto it = g_nativeTexSnaps.find(key);
        if (it != g_nativeTexSnaps.end() && it->second.hash == outHash)
            return it->second.bytes;
        if (g_nativeTexSnaps.size() >= 2048u)
            g_nativeTexSnaps.clear();
        auto vec = std::make_shared<std::vector<uint8_t>>(rdram + physAddr, rdram + physAddr + byteSize);
        g_nativeTexSnaps[key] = NativeTexSnapEntry{outHash, vec};
        return vec;
    }

    bool tryNativeUploadTextureViaVif1Mark(PS2Runtime &rt, uint8_t *rdram, uint32_t texPtr, uint32_t slot, bool bigFlag)
    {
        if (!nativeTexQueueEnabled() || !rdram || rt.memory().path3MaskedForGame())
            return false;
        if (texPtr < 0x00100000u || texPtr + 0x20u > PS2_RAM_SIZE)
            return false;

        const uint32_t pixelAddr = rd32(rdram, texPtr + 0x00u);
        const uint32_t clutAddr  = rd32(rdram, texPtr + 0x04u);
        const uint32_t rrw       = rd16(rdram, texPtr + 0x08u);
        const uint32_t rrh       = rd16(rdram, texPtr + 0x0Au);
        const uint32_t qwc       = rd16(rdram, texPtr + 0x10u);
        const uint8_t  texPsm    = rdram[(texPtr + 0x12u) & PS2_RAM_MASK];
        const uint8_t  hasMips   = rdram[(texPtr + 0x13u) & PS2_RAM_MASK];

        if (rrw == 0u || rrh == 0u || qwc == 0u)
            return false;
        if ((pixelAddr & 0x70000000u) == 0x70000000u)
            return false;
        const uint32_t pixelPhys = pixelAddr & PS2_RAM_MASK;
        const uint32_t qwcBytes0 = qwc << 4u;
        if (pixelPhys + qwcBytes0 > PS2_RAM_SIZE)
            return false;

        uint32_t vramAddr = 0u;
        uint32_t clutVramAddr = 0u;
        constexpr uint32_t kBigTexVramAddr = kPalVideo ? 0x00096000u : 0x0008C000u;
        if (bigFlag)
        {
            vramAddr = kBigTexVramAddr;
            clutVramAddr = 0x000EF800u;
        }
        else if ((slot & 1u) != 0u)
        {
            vramAddr = 0x000F0000u;
            clutVramAddr = 0x000F7F00u;
        }
        else
        {
            vramAddr = 0x000F8000u;
            clutVramAddr = 0x000FFF00u;
        }

        CithPs2VirtualTexBatch batch{};
        if (texPsm == 0x14u || texPsm == 0x13u)
        {
            const uint32_t clutBytes = (texPsm == 0x14u) ? 64u : 1024u;
            if ((clutAddr & 0x70000000u) == 0x70000000u)
                return false;
            const uint32_t clutPhys = clutAddr & PS2_RAM_MASK;
            if (clutPhys + clutBytes > PS2_RAM_SIZE)
                return false;
            batch.hasClut = true;
            batch.clutDbp = clutVramAddr >> 6u;
            batch.clutRrw = (texPsm == 0x14u) ? 8u : 16u;
            batch.clutRrh = (texPsm == 0x14u) ? 2u : 16u;
            std::memcpy(batch.clutPixels, rdram + clutPhys, clutBytes);
        }

        const uint32_t expected0 = rrw * rrh * 4u;
        if (expected0 == 0u || expected0 > qwcBytes0)
            return false;

        auto makeDbw = [](uint32_t w) -> uint32_t {
            return (w == 0u) ? 1u : (((w - 1u) >> 6u) + 1u);
        };

        if (hasMips == 0u)
        {
            batch.mipCount = 1u;
            batch.mips[0].dbp = vramAddr >> 6u;
            batch.mips[0].dbw = makeDbw(rrw);
            batch.mips[0].rrw = rrw;
            batch.mips[0].rrh = rrh;
            batch.mips[0].bytes = getOrSnapshotTexBytes(rdram, pixelPhys, expected0, batch.mips[0].rawHash);
        }
        else
        {
            const uint32_t rrw1 = rrw >> 1u;
            const uint32_t rrh1 = rrh >> 1u;
            const uint32_t qwc1 = qwc >> 2u;
            const uint32_t rrw2 = rrw >> 2u;
            const uint32_t rrh2 = rrh >> 2u;
            const uint32_t qwc2 = qwc >> 4u;
            if (rrw1 == 0u || rrh1 == 0u || qwc1 == 0u || rrw2 == 0u || rrh2 == 0u || qwc2 == 0u)
                return false;

            const uint32_t expected1 = rrw1 * rrh1 * 4u;
            const uint32_t expected2 = rrw2 * rrh2 * 4u;
            if (expected1 > (qwc1 << 4u) || expected2 > (qwc2 << 4u))
                return false;

            const uint32_t vram1 = vramAddr + (qwc << 2u);
            const uint32_t vram2 = vram1 + (qwc1 << 2u);
            const uint32_t phys1 = pixelPhys + (qwc << 4u);
            const uint32_t phys2 = phys1 + (qwc1 << 4u);
            if (phys1 + expected1 > PS2_RAM_SIZE || phys2 + expected2 > PS2_RAM_SIZE)
                return false;

            batch.mipCount = 3u;
            batch.mips[0].dbp = vramAddr >> 6u;
            batch.mips[0].dbw = makeDbw(rrw);
            batch.mips[0].rrw = rrw;
            batch.mips[0].rrh = rrh;
            batch.mips[0].bytes = getOrSnapshotTexBytes(rdram, pixelPhys, expected0, batch.mips[0].rawHash);

            batch.mips[1].dbp = vram1 >> 6u;
            batch.mips[1].dbw = makeDbw(rrw1);
            batch.mips[1].rrw = rrw1;
            batch.mips[1].rrh = rrh1;
            batch.mips[1].bytes = getOrSnapshotTexBytes(rdram, phys1, expected1, batch.mips[1].rawHash);

            batch.mips[2].dbp = vram2 >> 6u;
            batch.mips[2].dbw = makeDbw(rrw2);
            batch.mips[2].rrw = rrw2;
            batch.mips[2].rrh = rrh2;
            batch.mips[2].bytes = getOrSnapshotTexBytes(rdram, phys2, expected2, batch.mips[2].rawHash);
        }

        cithGlGsVirtualTexUpload(std::move(batch));
        return true;
    }

    void handleCithVif1MarkIrq(PS2Runtime &rt, uint16_t mark, uint32_t /*code*/)
    {
        static bool s_inHandler = false;
        if (s_inHandler)
            return;
        s_inHandler = true;

        uint8_t *rdram = rt.memory().getRDRAM();
        const uint32_t slot = mark & 1u;
        const uint32_t texIdx = mark & 0x3FFu;
        const uint32_t texPtr = callGuest4(rt, kVa_BLITQ_GetTextureFromIndex, texIdx);

        if (texPtr != 0u)
        {
            const uint32_t slotCacheAddr = kVa_nTextureInfo + slot * 4u;
            if ((mark & 0x800u) != 0u)
            {
                GuestStackScope stack;
                wr32(rdram, slotCacheAddr, texPtr);
                const uint32_t vramPtrOut = stack.sp() - 0x40u;
                const uint32_t clutPtrOut = stack.sp() - 0x3Cu;
                callGuest4(rt, kVa_BLIT_GetTextureAddress, slot, vramPtrOut, clutPtrOut);
                const uint32_t vramAddr = rd32(rdram, vramPtrOut);
                callGuest4(rt, kVa_FMV_UploadTexture, vramAddr);
            }
            else
            {
                const uint16_t texFlags = rd16(rdram, texPtr + 0x10u);
                const bool isBig = (texFlags >= 0x4000u);
                callGuest4(rt, kVa_BLIT_SetBigTexture, isBig ? 1u : 0u);

                const uint32_t cachedPtr = rd32(rdram, slotCacheAddr);
                const uint32_t bigFlag = rd32(rdram, kVa_big_texture);

                if (cachedPtr != texPtr || bigFlag != 0u)
                {
                    if (!tryNativeUploadTextureViaVif1Mark(rt, rdram, texPtr, slot, bigFlag != 0u))
                        callGuest4(rt, kVa_BLIT_UploadTextureViaVIF1Mark, texPtr, slot);
                    wr32(rdram, slotCacheAddr, texPtr);
                    if (rd32(rdram, kVa_big_texture) != 0u)
                    {
                        callGuest4(rt, kVa_BLIT_SetBigTexture, 0u);
                        wr32(rdram, kVa_finished_upload_of_big_texture, 1u);
                    }
                }

                // Bind this GS texture slot's tbp0 to its exact section material mask (prevents
                // double-buffered section 1 prefetch from tinting section 0's white Cat face!).
                const uint32_t bigTexVramAddr = kPalVideo ? 0x00096000u : 0x0008C000u;
                const uint32_t tbp0 = isBig ? (bigTexVramAddr >> 6)
                                            : ((slot != 0u ? 0x000F0000u : 0x000F8000u) >> 6);
                cith::coopOnVif1Mark(rt, tbp0);
            }
        }

        rt.memory().writeIORegister(0x10003C10u, 0x8u);
        s_inHandler = false;
    }

    std::string toUpperAscii(std::string s)
    {
        for (char &c : s)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return s;
    }

    std::string readGuestCString(const uint8_t *rdram, uint32_t guestAddr, size_t maxLen = 256)
    {
        if (guestAddr < 0x00100000u || guestAddr >= PS2_RAM_SIZE)
            return {};
        const uint32_t phys = guestAddr & PS2_RAM_MASK;
        std::string out;
        out.reserve(64);
        for (size_t i = 0; i < maxLen && (phys + i) < PS2_RAM_SIZE; ++i)
        {
            const char c = static_cast<char>(rdram[phys + i]);
            if (c == '\0')
                break;
            out.push_back(c);
        }
        return out;
    }

    void writeSavedVolumesToGuest(uint8_t *rdram, PS2Runtime *runtime, bool fadeUp)
    {
        if (kVa_AUDIO_UserSetVolume == 0u || kVa_AUDIO_Volume == 0u)
            return;
        const auto &st = cith::settings();
        const uint32_t vols[3] = {
            cith::sliderToGuestVolume(st.sfxVolume),
            cith::sliderToGuestVolume(st.speechVolume),
            cith::sliderToGuestVolume(st.musicVolume),
        };
        std::memcpy(rdram + (kVa_AUDIO_UserSetVolume & PS2_RAM_MASK), vols, sizeof(vols));
        std::memcpy(rdram + (kVa_AUDIO_Volume & PS2_RAM_MASK), vols, sizeof(vols));

        auto syncSoundItemsPtr = [&](uint32_t ptrAddr) {
            if (ptrAddr == 0u)
                return;
            const uint32_t itemsVa = rd32(rdram, ptrAddr);
            if (itemsVa >= 0x00100000u && itemsVa < PS2_RAM_SIZE - 0x60u)
            {
                wr32(rdram, itemsVa + 0x1Cu, static_cast<uint32_t>(std::clamp(st.sfxVolume, 0, 10)));
                wr32(rdram, itemsVa + 0x2Cu, static_cast<uint32_t>(std::clamp(st.speechVolume, 0, 10)));
                wr32(rdram, itemsVa + 0x3Cu, static_cast<uint32_t>(std::clamp(st.musicVolume, 0, 10)));
                const uint32_t masterDummy = (st.masterVolume <= 0) ? 0u : (st.masterVolume >= 100 ? 10u : 5u);
                wr32(rdram, itemsVa + 0x4Cu, masterDummy);
                g_prevMasterSliderVal = static_cast<int>(masterDummy);
            }
        };
        syncSoundItemsPtr(kVa_PAUSEMENU_SoundItems);
        syncSoundItemsPtr(kVa_FRONTEND_SoundItems);

        if (fadeUp && runtime && kVa_AUDIO_FadeUpToUserValues != 0u)
            callGuestFloat1(*runtime, kVa_AUDIO_FadeUpToUserValues, 0.05f);
    }

    void refreshLanguageCaptions(uint8_t *rdram)
    {
        const int activeGi = cith::bridge().activeLanguageGameIndex.load(std::memory_order_relaxed);
        const int chosenGi = cith::settings().hasSavedLanguage()
                                 ? cith::gameLanguageIndexFromCode(cith::settings().language.c_str())
                                 : activeGi;
        const auto &loc = cith::uiStrings();
        auto refreshArr = [&](uint32_t (&arr)[cith::kLanguageCount]) {
            for (int i = 0; i < cith::kLanguageCount; ++i)
            {
                if (arr[i] == 0u)
                    continue;
                std::string label = cith::kLanguages[i].nativeName;
                if (cith::kLanguages[i].gameIndex == activeGi)
                    label += loc.activeTag;
                else if (cith::kLanguages[i].gameIndex == chosenGi)
                    label += loc.restartTag;
                char *dst = reinterpret_cast<char *>(rdram + (arr[i] & PS2_RAM_MASK));
                std::strncpy(dst, label.c_str(), 47);
                dst[47] = '\0';
            }
        };
        refreshArr(g_feLangCaptionVas);
        refreshArr(g_pmLangCaptionVas);
    }

    // ---- Modal Profile & Direct-IP Helpers (1:1 port of coop/pal-menu.c & coop/pal-pause-nickname.c) ----
    void syncModalInputFlag()
    {
        const bool modal = ((g_profileMenuVa != 0u || g_pauseOwnsProfileEditor) && pal_nickname_editing()) ||
                           g_addressEditorActive || pal_online_host_modal_active() ||
                           pal_online_guest_lobby_active() ||
                           pal_online_browser_active() || pal_online_pw_prompt_active() ||
                           (g_pauseOwnsLobbySettings && pal_online_lobby_settings_active());
        cith::bridge().modalInputActive.store(modal, std::memory_order_release);
    }

    void openProfileEditor(uint32_t menuVa, bool joining)
    {
        pal_nickname_begin();
        if (!pal_nickname_editing())
            return;
        g_profileMenuVa = menuVa;
        g_joinEditorActive = joining;
        syncModalInputFlag();
    }

    void closeProfileEditor()
    {
        if (g_profileMenuVa != 0u)
        {
            pal_nickname_cancel();
            g_profileMenuVa = 0u;
            g_joinEditorActive = false;
        }
        syncModalInputFlag();
    }

    void cancelPauseProfileEditor()
    {
        if (g_pauseOwnsProfileEditor)
        {
            pal_nickname_cancel();
            g_pauseOwnsProfileEditor = false;
        }
        syncModalInputFlag();
    }

    void closeAddressEditor()
    {
        if (g_addressEditorActive)
        {
            pal_join_address_close();
            g_addressEditorActive = false;
        }
        syncModalInputFlag();
    }

    // Screen keys for the modal editors (menu addresses key the stock screens).
    constexpr uint32_t kMpProfileEditorScreen = 0x50524F46u, kMpAddressEditorScreen = 0x41444452u;
    constexpr uint32_t kMpHostModalScreen = 0x484F5354u;
    constexpr uint32_t kMpBrowserScreen = 0x42524F57u;
    constexpr uint32_t kMpLobbySettingsScreen = 0x4C534554u;
    constexpr uint32_t kMpGuestLobbyScreen = 0x474C4F42u;
    bool g_hostModalIsLoad = false;

    cith::NativeMouseInput mouseSnapshot()
    {
        std::lock_guard<std::mutex> lock(cith::bridge().uiMutex);
        return cith::bridge().mouse;
    }

    // Xbox recomp_menu_take_click: a click counts only on the screen it was made on, at the place it was made.
    // A screen that was not polled a moment ago (or another screen) starts with every older click spent.
    void armMpClicksFor(uint32_t screenVa)
    {
        static uint32_t s_screen = 0u;
        static std::chrono::steady_clock::time_point s_last{};
        const auto now = std::chrono::steady_clock::now();
        if (screenVa != s_screen || now - s_last > std::chrono::milliseconds(250))
        {
            s_screen = screenVa;
            const cith::NativeMouseInput snap = mouseSnapshot();
            g_lastMpClickGen = snap.leftClickGen;
            g_lastMpRightClickGen = snap.rightClickGen;
        }
        s_last = now;
    }

    // A fresh click inside the rectangle; it is spent only when it hits (Xbox passes others on to the menu).
    bool takeMpClickIn(uint32_t screenVa, float x0, float y0, float x1, float y1)
    {
        armMpClicksFor(screenVa);
        const cith::NativeMouseInput m = mouseSnapshot();
        if (m.leftClickGen == g_lastMpClickGen || !m.leftClickInViewport || m.leftClickUiX < x0 ||
            m.leftClickUiX >= x1 || m.leftClickUiY < y0 || m.leftClickUiY >= y1)
            return false;
        g_lastMpClickGen = m.leftClickGen;
        return true;
    }

    bool takeMpLeftClick(uint32_t screenKey, float &outUiX, float &outUiY)
    {
        armMpClicksFor(screenKey);
        const cith::NativeMouseInput m = mouseSnapshot();
        if (m.leftClickGen == g_lastMpClickGen)
            return false;
        g_lastMpClickGen = m.leftClickGen;
        if (!m.leftClickInViewport || m.leftClickUiX < 0.0f || m.leftClickUiY < 0.0f)
            return false;
        outUiX = m.leftClickUiX;
        outUiY = m.leftClickUiY;
        return true;
    }

    bool takeMpRightClick(uint32_t screenKey, float &outUiX, float &outUiY)
    {
        armMpClicksFor(screenKey);
        const cith::NativeMouseInput m = mouseSnapshot();
        if (m.rightClickGen == g_lastMpRightClickGen)
            return false;
        g_lastMpRightClickGen = m.rightClickGen;
        if (!m.rightClickInViewport || m.rightClickUiX < 0.0f || m.rightClickUiY < 0.0f)
            return false;
        outUiX = m.rightClickUiX;
        outUiY = m.rightClickUiY;
        return true;
    }

    bool hostFailed()
    {
        const char *st = pal_lobby_status();
        return st && std::strcmp(st, "Could not host") == 0;
    }

    void onCoopHostReady(uint8_t *rdram, PS2Runtime *runtime)
    {
        if (!rdram || !runtime)
            return;
        if (g_hostChoice == HostChoice::WaitLoad)
        {
            g_hostChoice = HostChoice::Idle;
            if (g_feStockLoadMenuVa != 0u && kVa_FRONTEND_LoadGameClick != 0u)
            {
                wr16(rdram, g_feStockLoadMenuVa + 0x06u, g_pendingLoadSlot);
                wr32(rdram, kVa_MENU_pActiveMenu, g_feStockLoadMenuVa);
                callGuest4(*runtime, kVa_FRONTEND_LoadGameClick, 0u);
            }
            return;
        }
        if (g_hostChoice != HostChoice::WaitNew)
            return;
        g_hostChoice = HostChoice::Idle;
        cith::coopPublishFrontendStart(1u);
        if (kVa_FRONTEND_NewGameClick != 0u)
            callGuest4(*runtime, kVa_FRONTEND_NewGameClick, 0u);
    }

    void updateMultiplayerPanelState(uint8_t *rdram, uint32_t menuVa)
    {
        if (!rdram || g_feLobbyMenuVa == 0u)
            return;
        if (menuVa == g_feHostMenuVa)
        {
            const bool failed = hostFailed();
            if (g_hostChoice == HostChoice::WaitNew && failed)
                g_hostChoice = HostChoice::Idle;
            writeGuestLabel(rdram, g_feHostTitleVa, 48u,
                            g_hostChoice == HostChoice::WaitNew ? "Starting host..."
                                                                : (failed ? "Could not host" : "Host Game"));
            return;
        }

        const bool searching = (menuVa == g_feResultsMenuVa);
        if (searching && g_prevInputMenuVa != menuVa && pal_lobby_available())
            pal_lobby_action(PAL_LOBBY_REFRESH, 0);

        const char *status = pal_lobby_status();
        const uint32_t titleVa = searching ? g_feResultsTitleVa : g_feLobbyTitleVa;
        writeGuestLabel(rdram, titleVa, 48u,
                        (status && *status) ? status : (searching ? "LAN Games" : "Multiplayer"));
        if (!searching)
            return;

        const uint32_t itemsVa = rd32(rdram, g_feResultsMenuVa + 0x00u);
        int16_t selected = rdS16(rdram, g_feResultsMenuVa + 0x06u);
        for (unsigned i = 0u; i < kLanResultsMax; ++i)
        {
            const char *srv = pal_lobby_server(i);
            writeGuestLabel(rdram, g_feServerCaptionVas[i], 32u, srv);
            const uint32_t rowVa = itemsVa + static_cast<uint32_t>(i + 1u) * kMenuItemSize;
            const uint32_t hidden = (srv && *srv) ? 0u : kRowHidden;
            wr32(rdram, rowVa + 0x04u, hidden);
            if (selected == static_cast<int16_t>(i + 1u) && hidden != 0u)
                selected = 0;
        }
        wr16(rdram, g_feResultsMenuVa + 0x06u, static_cast<uint16_t>(selected));
    }

    bool handleFrontendProfileInput(uint32_t menuVa, bool picker, bool manual)
    {
        if (g_profileMenuVa != 0u &&
            (g_profileMenuVa != menuVa || !pal_nickname_editing() || g_joinEditorActive != picker))
        {
            closeProfileEditor();
        }
        if (picker || manual)
        {
            const bool tab = pal_nickname_tab();
            if (g_profileMenuVa == 0u && (picker || tab))
                openProfileEditor(menuVa, picker);
            if (g_profileMenuVa != 0u && pal_nickname_editing())
            {
                syncModalInputFlag();
                float clickX = 0.0f, clickY = 0.0f;
                if (takeMpLeftClick(kMpProfileEditorScreen, clickX, clickY))
                {
                    pal_nickname_action_click(clickX - static_cast<float>(PAL_PROFILE_X),
                                              clickY - static_cast<float>(PAL_PROFILE_Y));
                }
            }
            if (pal_nickname_tick())
            {
                if (g_profileMenuVa != 0u && !pal_nickname_editing())
                    closeProfileEditor();
                return true;
            }
        }
        syncModalInputFlag();
        return picker;
    }

    // ---- Native Menu Callback Handlers (invoked directly by guest JALR) ----
    void cb_ConfirmExit(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime * /*runtime*/)
    {
        cith::bridge().wantExitGame.store(true, std::memory_order_release);
        ctx->pc = getRegU32(ctx, 31);
    }

    void cb_SoundDefaults(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        auto &st = cith::settings();
        st.masterVolume = 80;
        st.sfxVolume = 8;
        st.speechVolume = 8;
        st.musicVolume = 10;
        cith::applyMasterVolumeNow(st.masterVolume);
        cith::saveSettings();
        g_suppressVolumeSave = true;
        writeSavedVolumesToGuest(rdram, runtime, true);
        g_suppressVolumeSave = false;
        if (runtime && kVa_PAUSEMENU_PlayAcceptSFX != 0u)
            callGuest4(*runtime, kVa_PAUSEMENU_PlayAcceptSFX, 0u);
        ctx->pc = getRegU32(ctx, 31);
    }

    uint32_t writeGuestProductCode(uint8_t *rdram)
    {
        constexpr uint32_t kProductCodeScratchVa = 0x01EA4100u;
        char buf[16]{};
        bool copiedFromGuest = false;
        if (kVa_LANGUAGE_Current != 0u && rdram[(kVa_LANGUAGE_Current + 6u) & PS2_RAM_MASK] != 0u)
        {
            for (size_t i = 0u; i < 12u; ++i)
            {
                const uint8_t ch = rdram[(kVa_LANGUAGE_Current + 6u + i) & PS2_RAM_MASK];
                buf[i] = static_cast<char>(ch);
                if (ch == 0u)
                    break;
            }
            buf[12] = '\0';
            copiedFromGuest = (buf[0] != '\0');
        }
        if (!copiedFromGuest)
        {
            const char *serial = cith_ps2_addrs::kSerial ? cith_ps2_addrs::kSerial : "";
            char prefix[8]{}, digits[12]{};
            size_t pi = 0u, di = 0u;
            bool afterSep = false;
            for (size_t i = 0u; serial[i] != '\0'; ++i)
            {
                const char c = serial[i];
                if (c == '_' || c == '-')
                    afterSep = true;
                else if (c == '.')
                    continue;
                else if (!afterSep && pi + 1u < sizeof(prefix))
                    prefix[pi++] = c;
                else if (afterSep && di + 1u < sizeof(digits))
                    digits[di++] = c;
            }
            const char regionChar = (std::strncmp(prefix, "SLUS", 4) == 0 || std::strncmp(prefix, "SCUS", 4) == 0)
                                        ? 'A'
                                        : ((std::strncmp(prefix, "SLPM", 4) == 0 || std::strncmp(prefix, "SLPS", 4) == 0 ||
                                            std::strncmp(prefix, "SCPS", 4) == 0)
                                               ? 'I'
                                               : 'E');
            if (pi > 0u && di > 0u)
                std::snprintf(buf, sizeof(buf), "B%c%s-%s", regionChar, prefix, digits);
        }
        std::memcpy(rdram + (kProductCodeScratchVa & PS2_RAM_MASK), buf, sizeof(buf));
        return kProductCodeScratchVa;
    }

    void cb_SelectLanguage(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int langSlot)
    {
        if (langSlot >= 0 && langSlot < cith::kLanguageCount)
        {
            // Xbox display_menu.c: the pick is saved and tagged "(restart)"; it takes effect on the next start.
            // Swapping text blocks live leaves loaded menus and level text half-translated ("!Undefined!").
            const auto &lang = cith::kLanguages[langSlot];
            cith::settings().language = lang.code;
            cith::saveSettings();
            if (runtime && kVa_PAUSEMENU_PlayAcceptSFX != 0u)
                callGuest4(*runtime, kVa_PAUSEMENU_PlayAcceptSFX, 0u);
            refreshLanguageCaptions(rdram);
        }
        ctx->pc = getRegU32(ctx, 31);
    }

    void cb_MpHostNew(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime * /*runtime*/)
    {
        if (g_hostChoice == HostChoice::Idle && pal_lobby_available() && !pal_lobby_has_session() &&
            !pal_online_host_modal_active())
        {
            g_hostModalIsLoad = false;
            pal_online_host_modal_open();
            syncModalInputFlag();
        }
        ctx->pc = getRegU32(ctx, 31);
    }

    void cb_MpDirectIp(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime * /*runtime*/)
    {
        if (pal_lobby_available() && !g_addressEditorActive && g_profileMenuVa == 0u)
        {
            g_addressEditorActive = true;
            pal_join_address_open();
            syncModalInputFlag();
        }
        ctx->pc = getRegU32(ctx, 31);
    }

    void cb_MpJoinLan(uint8_t *rdram, R5900Context *ctx, PS2Runtime * /*runtime*/, unsigned slot)
    {
        if (slot < kLanResultsMax && pal_lobby_available() && g_feResultsMenuVa != 0u)
        {
            const uint32_t itemsVa = rd32(rdram, g_feResultsMenuVa + 0x00u);
            const uint32_t rowVa = itemsVa + static_cast<uint32_t>(slot + 1u) * kMenuItemSize;
            if (rd32(rdram, rowVa + 0x04u) == 0u)
                pal_lobby_action(PAL_LOBBY_JOIN, slot);
        }
        ctx->pc = getRegU32(ctx, 31);
    }

    void cb_PauseEditProfile(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime * /*runtime*/)
    {
        if (cith::coopIsSessionActive() && pal_nickname_available())
        {
            pal_nickname_begin();
            g_pauseOwnsProfileEditor = pal_nickname_editing();
            syncModalInputFlag();
        }
        ctx->pc = getRegU32(ctx, 31);
    }

    void cb_FeOpenBrowser(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime * /*runtime*/)
    {
        if (pal_lobby_available() && !g_addressEditorActive && g_profileMenuVa == 0u && !pal_online_browser_active())
        {
            pal_online_browser_open();
            syncModalInputFlag();
        }
        ctx->pc = getRegU32(ctx, 31);
    }

    void cb_PauseLobbySettings(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime * /*runtime*/)
    {
        if (pal_net_role() == 1 && !g_pauseOwnsProfileEditor)
        {
            pal_online_lobby_settings_open();
            g_pauseOwnsLobbySettings = pal_online_lobby_settings_active();
            syncModalInputFlag();
        }
        ctx->pc = getRegU32(ctx, 31);
    }

    // ---- Shared Native Menu Tree Rewriter (separate static pools for Frontend & Pause!) ----
    uint32_t buildCustomControlsCombo(GuestMenuPool &pool, uint8_t *rdram)
    {
        const uint32_t arrVa = allocPool(pool, rdram, 8u, 4u);
        wr32(rdram, arrVa + 0u, kLangDefine_Modern);
        wr32(rdram, arrVa + 4u, kLangDefine_Oldschool);
        const uint32_t comboVa = allocPool(pool, rdram, 16u, 4u);
        wr32(rdram, comboVa + 0u, arrVa);
        wr8(rdram, comboVa + 4u, 2u);
        wr8(rdram, comboVa + 5u, cith::settings().modernControls ? 0u : 1u);
        return comboVa;
    }

    uint32_t buildNativeLanguageSubmenu(GuestMenuPool &pool, uint8_t *rdram,
                                        uint32_t (&captionVas)[cith::kLanguageCount],
                                        uint32_t parentOptionsMenuVa,
                                        uint32_t fnInit, uint32_t fnHandler, uint32_t fnRender)
    {
        const auto &loc = cith::uiStrings();
        const uint32_t menuVa = allocPool(pool, rdram, kMenuStructSize, 16u);
        const uint32_t itemsVa = allocPool(pool, rdram, (1u + cith::kLanguageCount) * kMenuItemSize, 16u);

        wr32(rdram, itemsVa + 0x00u, 0u);
        wr32(rdram, itemsVa + 0x04u, 1u);
        wr32(rdram, itemsVa + 0x08u, allocPoolString(pool, rdram, loc.returnLabel, 24u));
        wr32(rdram, itemsVa + 0x0Cu, parentOptionsMenuVa);

        for (int i = 0; i < cith::kLanguageCount; ++i)
        {
            const uint32_t rowVa = itemsVa + static_cast<uint32_t>(i + 1) * kMenuItemSize;
            captionVas[i] = allocPoolString(pool, rdram, cith::kLanguages[i].nativeName, 48u);
            wr32(rdram, rowVa + 0x00u, kMenuItemCallback);
            wr32(rdram, rowVa + 0x04u, 0u);
            wr32(rdram, rowVa + 0x08u, captionVas[i]);
            wr32(rdram, rowVa + 0x0Cu, kFnVa_SelectLang0 + static_cast<uint32_t>(i) * 0x10u);
        }
        refreshLanguageCaptions(rdram);

        wr32(rdram, menuVa + 0x00u, itemsVa);
        wr8(rdram,  menuVa + 0x04u, static_cast<uint8_t>(1 + cith::kLanguageCount));
        wr16(rdram, menuVa + 0x06u, 0u);
        wr32(rdram, menuVa + 0x08u, allocPoolString(pool, rdram, loc.language, 32u));
        wr32(rdram, menuVa + 0x1Cu, fnInit);
        wr32(rdram, menuVa + 0x20u, 0u);
        wr32(rdram, menuVa + 0x24u, fnHandler);
        wr32(rdram, menuVa + 0x28u, fnRender);
        wr32(rdram, menuVa + 0x30u, parentOptionsMenuVa);
        return menuVa;
    }

    void expandNativeSoundMenu(GuestMenuPool &pool, uint8_t *rdram, uint32_t soundMenuVa, uint32_t soundItemsPtrGlobalVa)
    {
        if (soundMenuVa < 0x00100000u || soundMenuVa >= PS2_RAM_SIZE)
            return;
        const uint32_t origItemsVa = rd32(rdram, soundMenuVa + 0x00u);
        if (origItemsVa < 0x00100000u || origItemsVa >= PS2_RAM_SIZE)
            return;

        const auto &loc = cith::uiStrings();
        const uint32_t newItemsVa = allocPool(pool, rdram, 6u * kMenuItemSize, 16u);
        std::memcpy(rdram + (newItemsVa & PS2_RAM_MASK), rdram + (origItemsVa & PS2_RAM_MASK), 4u * kMenuItemSize);

        const uint32_t masterRow = newItemsVa + 4u * kMenuItemSize;
        wr32(rdram, masterRow + 0x00u, 2u); // MENU_ITEM_SLIDER
        wr32(rdram, masterRow + 0x04u, 0u);
        wr32(rdram, masterRow + 0x08u, allocPoolString(pool, rdram, loc.masterLabel, 24u));
        const int mv = cith::settings().masterVolume;
        const uint32_t masterDummy = (mv <= 0) ? 0u : (mv >= 100 ? 10u : 5u);
        wr32(rdram, masterRow + 0x0Cu, masterDummy);
        g_prevMasterSliderVal = static_cast<int>(masterDummy);

        const uint32_t defRow = newItemsVa + 5u * kMenuItemSize;
        wr32(rdram, defRow + 0x00u, kMenuItemCallback);
        wr32(rdram, defRow + 0x04u, 0u);
        wr32(rdram, defRow + 0x08u, allocPoolString(pool, rdram, loc.defaults, 24u));
        wr32(rdram, defRow + 0x0Cu, kFnVa_SoundDefaults);

        wr32(rdram, soundMenuVa + 0x00u, newItemsVa);
        wr8(rdram,  soundMenuVa + 0x04u, 6u);
        if (soundItemsPtrGlobalVa != 0u)
            wr32(rdram, soundItemsPtrGlobalVa, newItemsVa);
    }

    void rewriteNativeOptionsMenu(GuestMenuPool &pool, uint8_t *rdram, uint32_t optMenuVa,
                                  uint32_t optItemsPtrGlobalVa, uint32_t screenAlignMenuVa,
                                  uint32_t langMenuVa, uint32_t controlsComboVa)
    {
        if (optMenuVa < 0x00100000u || optMenuVa >= PS2_RAM_SIZE)
            return;
        const uint32_t origItemsVa = rd32(rdram, optMenuVa + 0x00u);
        if (origItemsVa < 0x00100000u || origItemsVa >= PS2_RAM_SIZE)
            return;

        const auto &loc = cith::uiStrings();
        const uint32_t rowCount = langMenuVa != 0u ? 5u : 4u;
        const uint32_t newItemsVa = allocPool(pool, rdram, rowCount * kMenuItemSize, 16u);
        std::memcpy(rdram + (newItemsVa & PS2_RAM_MASK), rdram + (origItemsVa & PS2_RAM_MASK), 2u * kMenuItemSize);

        const uint32_t dispRow = newItemsVa + 2u * kMenuItemSize;
        wr32(rdram, dispRow + 0x00u, 0u);
        wr32(rdram, dispRow + 0x04u, 0u);
        wr32(rdram, dispRow + 0x08u, allocPoolString(pool, rdram, loc.display, 32u));
        wr32(rdram, dispRow + 0x0Cu, screenAlignMenuVa);

        if (langMenuVa != 0u)
        {
            const uint32_t langRow = newItemsVa + 3u * kMenuItemSize;
            wr32(rdram, langRow + 0x00u, 0u);
            wr32(rdram, langRow + 0x04u, 0u);
            wr32(rdram, langRow + 0x08u, allocPoolString(pool, rdram, loc.language, 32u));
            wr32(rdram, langRow + 0x0Cu, langMenuVa);
        }

        const uint32_t ctrlRow = newItemsVa + (rowCount - 1u) * kMenuItemSize;
        wr32(rdram, ctrlRow + 0x00u, 3u); // MENU_ITEM_COMBO
        wr32(rdram, ctrlRow + 0x04u, 0u);
        wr32(rdram, ctrlRow + 0x08u, allocPoolString(pool, rdram, loc.controls, 32u));
        wr32(rdram, ctrlRow + 0x0Cu, controlsComboVa);

        wr32(rdram, optMenuVa + 0x00u, newItemsVa);
        wr8(rdram,  optMenuVa + 0x04u, static_cast<uint8_t>(rowCount));
        if (optItemsPtrGlobalVa != 0u)
            wr32(rdram, optItemsPtrGlobalVa, newItemsVa);
    }

    uint32_t buildFrontendSubmenu(uint8_t *rdram, uint8_t count, uint32_t itemsVa,
                                  uint32_t titleVa, uint32_t parentVa)
    {
        const uint32_t menuVa = allocPool(g_fePool, rdram, kMenuStructSize, 16u);
        wr32(rdram, menuVa + 0x00u, itemsVa);
        wr8(rdram,  menuVa + 0x04u, count);
        wr16(rdram, menuVa + 0x06u, 0u);
        wr32(rdram, menuVa + 0x08u, titleVa);
        wr32(rdram, menuVa + 0x1Cu, kVa_FRONTEND_InitMenu);
        wr32(rdram, menuVa + 0x20u, 0u);
        wr32(rdram, menuVa + 0x24u, kVa_FRONTEND_MenuHandler);
        wr32(rdram, menuVa + 0x28u, kVa_FRONTEND_RenderMenu);
        wr32(rdram, menuVa + 0x30u, parentVa);
        return menuVa;
    }

    void patchFrontendMenuTree(uint8_t *rdram)
    {
        if (kVa_FRONTEND_Menus == 0u)
            return;
        const uint32_t menusBase = rd32(rdram, kVa_FRONTEND_Menus);
        if (menusBase < 0x00100000u || menusBase >= PS2_RAM_SIZE)
            return;

        closeProfileEditor();
        closeAddressEditor();
        pal_online_guest_lobby_close();
        g_hostChoice = HostChoice::Idle;
        g_prevInputMenuVa = 0u;
        g_loadProfileDrawPending = false;

        g_fePool.cursor = 0u;
        std::memset(g_feLangCaptionVas, 0, sizeof(g_feLangCaptionVas));
        g_feControlsComboVa = buildCustomControlsCombo(g_fePool, rdram);

        const auto &loc = cith::uiStrings();
        const uint32_t mainMenuVa        = menusBase + 0x00u;
        const uint32_t startMenuVa       = menusBase + 1u * kMenuStructSize; // +0x34
        const uint32_t optMenuVa         = menusBase + 2u * kMenuStructSize; // +0x68
        const uint32_t soundMenuVa       = menusBase + 4u * kMenuStructSize; // +0xD0
        const uint32_t screenAlignMenuVa = menusBase + 5u * kMenuStructSize; // +0x104
        g_feMainMenuVa = mainMenuVa;
        g_feSoundMenuVa = soundMenuVa;
        g_feScreenAlignMenuVa = screenAlignMenuVa;

        // Locate stock New Game caption, Load Game row, and Return caption binary-neutrally from startMenu
        const uint32_t startItemsVa = rd32(rdram, startMenuVa + 0x00u);
        const uint8_t startCount = rdram[(startMenuVa + 0x04u) & PS2_RAM_MASK];
        uint32_t newGameTextVa = 0u;
        uint32_t loadRowSrcVa = 0u;
        uint32_t returnTextVa = 0u;
        g_feStockLoadMenuVa = 0u;
        if (startItemsVa >= 0x00100000u && startItemsVa < PS2_RAM_SIZE)
        {
            for (uint8_t i = 0u; i < startCount; ++i)
            {
                const uint32_t rVa = startItemsVa + static_cast<uint32_t>(i) * kMenuItemSize;
                const uint32_t act = rd32(rdram, rVa + 0x00u);
                const uint32_t hid = rd32(rdram, rVa + 0x04u);
                const uint32_t txt = rd32(rdram, rVa + 0x08u);
                const uint32_t tgt = rd32(rdram, rVa + 0x0Cu);
                if (tgt == kVa_FRONTEND_NewGameClick && newGameTextVa == 0u)
                    newGameTextVa = txt;
                else if (act == 0u && hid == 1u && tgt == mainMenuVa && returnTextVa == 0u)
                    returnTextVa = txt;
                else if (act == 0u && hid == 0u && tgt >= menusBase && tgt < menusBase + 0x300u &&
                         rd32(rdram, tgt + 0x28u) == kVa_FRONTEND_RenderLoadMenu)
                {
                    loadRowSrcVa = rVa;
                    g_feStockLoadMenuVa = tgt;
                }
            }
        }
        if (newGameTextVa == 0u)
            newGameTextVa = allocPoolString(g_fePool, rdram, "New Game", 32u);
        if (returnTextVa == 0u)
            returnTextVa = allocPoolString(g_fePool, rdram, loc.returnLabel, 24u);

        // 1. Native Exit Game? confirmation submenu (2 rows: No / Yes)
        const uint32_t exitItemsVa = allocPool(g_fePool, rdram, 2u * kMenuItemSize, 16u);
        wr32(rdram, exitItemsVa + 0x00u, 0u);
        wr32(rdram, exitItemsVa + 0x04u, 1u);
        wr32(rdram, exitItemsVa + 0x08u, allocPoolString(g_fePool, rdram, loc.no, 16u));
        wr32(rdram, exitItemsVa + 0x0Cu, mainMenuVa);
        wr32(rdram, exitItemsVa + 0x10u, kMenuItemCallback);
        wr32(rdram, exitItemsVa + 0x14u, 0u);
        wr32(rdram, exitItemsVa + 0x18u, allocPoolString(g_fePool, rdram, loc.yes, 16u));
        wr32(rdram, exitItemsVa + 0x1Cu, kFnVa_ConfirmExit);
        g_feExitConfirmMenuVa = buildFrontendSubmenu(
            rdram, 2u, exitItemsVa, allocPoolString(g_fePool, rdram, loc.exitGameConfirm, 40u), mainMenuVa);

        // 2. Native Multiplayer tree (1:1 port of coop/pal-menu.c: Lobby -> Host / LAN Games / Join via IP)
        g_feLobbyTitleVa   = allocPoolString(g_fePool, rdram, "Multiplayer", 48u);
        g_feHostTitleVa    = allocPoolString(g_fePool, rdram, "Host Game", 48u);
        g_feResultsTitleVa = allocPoolString(g_fePool, rdram, "LAN Games", 48u);

        const uint32_t lobbyItemsVa   = allocPool(g_fePool, rdram, 4u * kMenuItemSize, 16u);
        const uint32_t hostItemsVa    = allocPool(g_fePool, rdram, 3u * kMenuItemSize, 16u);
        const uint32_t resultsItemsVa = allocPool(g_fePool, rdram, (1u + kLanResultsMax) * kMenuItemSize, 16u);

        g_feLobbyMenuVa   = buildFrontendSubmenu(rdram, 4u, lobbyItemsVa, g_feLobbyTitleVa, mainMenuVa);
        g_feHostMenuVa    = buildFrontendSubmenu(rdram, 3u, hostItemsVa, g_feHostTitleVa, g_feLobbyMenuVa);
        g_feResultsMenuVa = buildFrontendSubmenu(rdram, static_cast<uint8_t>(1u + kLanResultsMax),
                                                 resultsItemsVa, g_feResultsTitleVa, g_feLobbyMenuVa);

        // Lobby rows: 0=Return, 1=Host, 2=Find LAN Games, 3=Join via IP
        wr32(rdram, lobbyItemsVa + 0x00u, 0u);
        wr32(rdram, lobbyItemsVa + 0x04u, 1u);
        wr32(rdram, lobbyItemsVa + 0x08u, returnTextVa);
        wr32(rdram, lobbyItemsVa + 0x0Cu, mainMenuVa);

        wr32(rdram, lobbyItemsVa + 0x10u, 0u);
        wr32(rdram, lobbyItemsVa + 0x14u, 0u);
        wr32(rdram, lobbyItemsVa + 0x18u, allocPoolString(g_fePool, rdram, "Host", 24u));
        wr32(rdram, lobbyItemsVa + 0x1Cu, g_feHostMenuVa);

        wr32(rdram, lobbyItemsVa + 0x20u, kMenuItemCallback);
        wr32(rdram, lobbyItemsVa + 0x24u, 0u);
        wr32(rdram, lobbyItemsVa + 0x28u, allocPoolString(g_fePool, rdram, "Find Games", 32u));
        wr32(rdram, lobbyItemsVa + 0x2Cu, kFnVa_FeOpenBrowser);

        wr32(rdram, lobbyItemsVa + 0x30u, kMenuItemCallback);
        wr32(rdram, lobbyItemsVa + 0x34u, 0u);
        wr32(rdram, lobbyItemsVa + 0x38u, allocPoolString(g_fePool, rdram, "Join Code/IP", 24u));
        wr32(rdram, lobbyItemsVa + 0x3Cu, kFnVa_MpDirectIp);

        // Host Game rows: 0=New Game, 1=Load Game (opens stock loadMenu), 2=Return
        wr32(rdram, hostItemsVa + 0x00u, kMenuItemCallback);
        wr32(rdram, hostItemsVa + 0x04u, 0u);
        wr32(rdram, hostItemsVa + 0x08u, newGameTextVa);
        wr32(rdram, hostItemsVa + 0x0Cu, kFnVa_MpHostNew);

        if (loadRowSrcVa != 0u)
        {
            std::memcpy(rdram + ((hostItemsVa + 0x10u) & PS2_RAM_MASK),
                        rdram + (loadRowSrcVa & PS2_RAM_MASK), kMenuItemSize);
        }
        else
        {
            wr32(rdram, hostItemsVa + 0x10u, 0u);
            wr32(rdram, hostItemsVa + 0x14u, kRowHidden);
            wr32(rdram, hostItemsVa + 0x18u, allocPoolString(g_fePool, rdram, "Load Game", 24u));
            wr32(rdram, hostItemsVa + 0x1Cu, 0u);
        }

        wr32(rdram, hostItemsVa + 0x20u, 0u);
        wr32(rdram, hostItemsVa + 0x24u, 1u);
        wr32(rdram, hostItemsVa + 0x28u, returnTextVa);
        wr32(rdram, hostItemsVa + 0x2Cu, g_feLobbyMenuVa);

        // LAN Games results rows: 0=Return, 1..3=dynamic discovered LAN servers
        wr32(rdram, resultsItemsVa + 0x00u, 0u);
        wr32(rdram, resultsItemsVa + 0x04u, 1u);
        wr32(rdram, resultsItemsVa + 0x08u, returnTextVa);
        wr32(rdram, resultsItemsVa + 0x0Cu, g_feLobbyMenuVa);
        for (unsigned i = 0u; i < kLanResultsMax; ++i)
        {
            g_feServerCaptionVas[i] = allocPoolString(g_fePool, rdram, "", 32u);
            const uint32_t rVa = resultsItemsVa + static_cast<uint32_t>(i + 1u) * kMenuItemSize;
            wr32(rdram, rVa + 0x00u, kMenuItemCallback);
            wr32(rdram, rVa + 0x04u, kRowHidden);
            wr32(rdram, rVa + 0x08u, g_feServerCaptionVas[i]);
            wr32(rdram, rVa + 0x0Cu, kFnVa_MpJoinLan0 + i * 0x10u);
        }

        // 3. Expand Main Menu to 4 rows: Start Game / Options / Exit Game / Multiplayer
        const uint32_t origMainItems = rd32(rdram, mainMenuVa + 0x00u);
        if (origMainItems >= 0x00100000u && origMainItems < PS2_RAM_SIZE)
        {
            const uint32_t newMainItems = allocPool(g_fePool, rdram, 4u * kMenuItemSize, 16u);
            std::memcpy(rdram + (newMainItems & PS2_RAM_MASK),
                        rdram + (origMainItems & PS2_RAM_MASK), 2u * kMenuItemSize);
            wr32(rdram, newMainItems + 0x20u, 0u);
            wr32(rdram, newMainItems + 0x24u, 0u);
            wr32(rdram, newMainItems + 0x28u, allocPoolString(g_fePool, rdram, loc.exitGame, 32u));
            wr32(rdram, newMainItems + 0x2Cu, g_feExitConfirmMenuVa);

            wr32(rdram, newMainItems + 0x30u, 0u);
            wr32(rdram, newMainItems + 0x34u, 0u);
            wr32(rdram, newMainItems + 0x38u, allocPoolString(g_fePool, rdram, "Multiplayer", 32u));
            wr32(rdram, newMainItems + 0x3Cu, g_feLobbyMenuVa);

            wr32(rdram, mainMenuVa + 0x00u, newMainItems);
            wr8(rdram,  mainMenuVa + 0x04u, 4u);
            if (kVa_FRONTEND_ShowingItems != 0u)
                wr32(rdram, kVa_FRONTEND_ShowingItems, newMainItems);
        }

        // 4. Native Language submenu (PAL multi-language discs only; NTSC ships English-only audio)
        //    + Options (Return / Sound / Display [/ Language] / Controls) + Sound (6 rows)
        g_feLanguageMenuVa = kPalVideo
                                 ? buildNativeLanguageSubmenu(g_fePool, rdram, g_feLangCaptionVas, optMenuVa,
                                                              kVa_FRONTEND_InitMenu,
                                                              kVa_FRONTEND_MenuHandler,
                                                              kVa_FRONTEND_RenderMenu)
                                 : 0u;
        rewriteNativeOptionsMenu(g_fePool, rdram, optMenuVa, kVa_FRONTEND_OptItems,
                                 screenAlignMenuVa, g_feLanguageMenuVa, g_feControlsComboVa);
        expandNativeSoundMenu(g_fePool, rdram, soundMenuVa, kVa_FRONTEND_SoundItems);
    }

    void applyGuestPauseRowHiding(uint8_t *rdram)
    {
        if (pal_net_role() != 2)
            return;
        if (g_pmSaveRowVa != 0u)
        {
            wr32(rdram, g_pmSaveRowVa + 0x04u, kRowHidden);
            wr32(rdram, g_pmSaveRowVa + 0x0Cu, 0u);
        }
        if (g_pmHubRowVa != 0u)
        {
            wr32(rdram, g_pmHubRowVa + 0x04u, kRowHidden);
            wr32(rdram, g_pmHubRowVa + 0x0Cu, 0u);
        }
    }

    void patchPauseMenuTree(uint8_t *rdram)
    {
        if (kVa_PAUSEMENU_Menus == 0u)
            return;
        const uint32_t menusBase = rd32(rdram, kVa_PAUSEMENU_Menus);
        if (menusBase < 0x00100000u || menusBase >= PS2_RAM_SIZE)
            return;

        cancelPauseProfileEditor();
        g_pmPool.cursor = 0u;
        std::memset(g_pmLangCaptionVas, 0, sizeof(g_pmLangCaptionVas));
        g_pmControlsComboVa = buildCustomControlsCombo(g_pmPool, rdram);

        g_pmRootMenuVa = menusBase;
        g_pmEditProfileRowVa = 0u;
        g_pmLobbySettingsRowVa = 0u;
        g_pmSaveRowVa = 0u;
        g_pmHubRowVa = 0u;
        g_pauseOwnsLobbySettings = false;

        // Expand or reuse hidden row 1 in Pause Root for "Edit Profile" (shown during active Co-op!)
        const uint32_t origRootItems = rd32(rdram, g_pmRootMenuVa + 0x00u);
        const uint8_t origRootCount = rdram[(g_pmRootMenuVa + 0x04u) & PS2_RAM_MASK];
        if (origRootItems >= 0x00100000u && origRootItems < PS2_RAM_SIZE && origRootCount >= 2u && origRootCount <= 10u)
        {
            const uint32_t editLabelVa = allocPoolString(g_pmPool, rdram, "Edit Profile", 24u);
            const uint32_t row1Hidden = rd32(rdram, origRootItems + 1u * kMenuItemSize + 0x04u);
            const uint32_t visFlag = (cith::coopIsSessionActive() && pal_nickname_available()) ? 0u : kRowHidden;
            if (row1Hidden == kRowHidden)
            {
                const uint32_t rowVa = origRootItems + 1u * kMenuItemSize;
                wr32(rdram, rowVa + 0x00u, kMenuItemCallback);
                wr32(rdram, rowVa + 0x04u, visFlag);
                wr32(rdram, rowVa + 0x08u, editLabelVa);
                wr32(rdram, rowVa + 0x0Cu, kFnVa_PauseEditProfile);
                g_pmEditProfileRowVa = rowVa;
            }
            else
            {
                const uint32_t newCount = static_cast<uint32_t>(origRootCount) + 1u;
                const uint32_t newRootItems = allocPool(g_pmPool, rdram, newCount * kMenuItemSize, 16u);
                std::memcpy(rdram + (newRootItems & PS2_RAM_MASK),
                            rdram + (origRootItems & PS2_RAM_MASK), kMenuItemSize);
                const uint32_t editRowVa = newRootItems + kMenuItemSize;
                wr32(rdram, editRowVa + 0x00u, kMenuItemCallback);
                wr32(rdram, editRowVa + 0x04u, visFlag);
                wr32(rdram, editRowVa + 0x08u, editLabelVa);
                wr32(rdram, editRowVa + 0x0Cu, kFnVa_PauseEditProfile);
                std::memcpy(rdram + ((newRootItems + 2u * kMenuItemSize) & PS2_RAM_MASK),
                            rdram + ((origRootItems + kMenuItemSize) & PS2_RAM_MASK),
                            static_cast<uint32_t>(origRootCount - 1u) * kMenuItemSize);
                wr32(rdram, g_pmRootMenuVa + 0x00u, newRootItems);
                wr8(rdram,  g_pmRootMenuVa + 0x04u, static_cast<uint8_t>(newCount));
                if (kVa_PAUSEMENU_MainItems != 0u)
                    wr32(rdram, kVa_PAUSEMENU_MainItems, newRootItems);
                g_pmEditProfileRowVa = editRowVa;
            }
        }

        // Xbox pause root (display_menu.c CITH_PauseMenuInit): the stock quit row reads "Exit to Menu" and a new
        // last row "Exit Game" asks "Exit Game?" before closing the program.
        {
            const auto &loc = cith::uiStrings();
            const uint32_t rootItems = rd32(rdram, g_pmRootMenuVa + 0x00u);
            const uint8_t rootCount = rdram[(g_pmRootMenuVa + 0x04u) & PS2_RAM_MASK];
            if (rootItems >= 0x00100000u && rootItems < PS2_RAM_SIZE && rootCount >= 2u && rootCount <= 10u)
            {
                const uint32_t quitRowVa = rootItems + static_cast<uint32_t>(rootCount - 1u) * kMenuItemSize;
                const uint32_t stockExitMenuTarget = rd32(rdram, quitRowVa + 0x0Cu);
                const uint32_t exitToMenuLabelVa = allocPoolString(g_pmPool, rdram, loc.exitToMenu, 32u);
                const uint32_t exitGameLabelVa   = allocPoolString(g_pmPool, rdram, loc.exitGame, 32u);
                const uint32_t exitSubLabelVa    = allocPoolString(g_pmPool, rdram, "Exit", 16u);
                const uint32_t retLabelVa        = allocPoolString(g_pmPool, rdram, "Return", 16u);
                const uint32_t lobbySetLabelVa   = allocPoolString(g_pmPool, rdram, "Lobby Settings", 24u);
                if (stockExitMenuTarget >= 0x00100000u && stockExitMenuTarget < PS2_RAM_SIZE)
                    wr32(rdram, stockExitMenuTarget + 0x08u, exitToMenuLabelVa);

                const uint32_t exitItemsVa = allocPool(g_pmPool, rdram, 2u * kMenuItemSize, 16u);
                wr32(rdram, exitItemsVa + 0x00u, 0u);
                wr32(rdram, exitItemsVa + 0x04u, 1u);
                wr32(rdram, exitItemsVa + 0x08u, allocPoolString(g_pmPool, rdram, loc.no, 16u));
                wr32(rdram, exitItemsVa + 0x0Cu, 0u);
                wr32(rdram, exitItemsVa + 0x10u, kMenuItemCallback);
                wr32(rdram, exitItemsVa + 0x14u, 0u);
                wr32(rdram, exitItemsVa + 0x18u, allocPoolString(g_pmPool, rdram, loc.yes, 16u));
                wr32(rdram, exitItemsVa + 0x1Cu, kFnVa_ConfirmExit);
                const uint32_t confirmVa = allocPool(g_pmPool, rdram, kMenuStructSize, 16u);
                wr32(rdram, confirmVa + 0x00u, exitItemsVa);
                wr8(rdram,  confirmVa + 0x04u, 2u);
                wr16(rdram, confirmVa + 0x06u, 0u);
                wr32(rdram, confirmVa + 0x08u, allocPoolString(g_pmPool, rdram, loc.exitGameConfirm, 40u));
                wr32(rdram, confirmVa + 0x1Cu, rd32(rdram, g_pmRootMenuVa + 0x1Cu));
                wr32(rdram, confirmVa + 0x20u, 0u);
                wr32(rdram, confirmVa + 0x24u, rd32(rdram, g_pmRootMenuVa + 0x24u) ? rd32(rdram, g_pmRootMenuVa + 0x24u)
                                                                                    : kVa_PAUSEMENU_Handler);
                wr32(rdram, confirmVa + 0x28u, rd32(rdram, g_pmRootMenuVa + 0x28u));

                // 3-row "Exit" submenu: Return / Exit to Menu / Exit Game
                const uint32_t exitMenuItemsVa = allocPool(g_pmPool, rdram, 3u * kMenuItemSize, 16u);
                const uint32_t exitMenuVa = allocPool(g_pmPool, rdram, kMenuStructSize, 16u);
                wr32(rdram, exitMenuItemsVa + 0x00u, 0u);
                wr32(rdram, exitMenuItemsVa + 0x04u, 1u);
                wr32(rdram, exitMenuItemsVa + 0x08u, retLabelVa);
                wr32(rdram, exitMenuItemsVa + 0x0Cu, g_pmRootMenuVa);
                wr32(rdram, exitMenuItemsVa + 0x10u, 0u);
                wr32(rdram, exitMenuItemsVa + 0x14u, 0u);
                wr32(rdram, exitMenuItemsVa + 0x18u, exitToMenuLabelVa);
                wr32(rdram, exitMenuItemsVa + 0x1Cu, stockExitMenuTarget);
                wr32(rdram, exitMenuItemsVa + 0x20u, 0u);
                wr32(rdram, exitMenuItemsVa + 0x24u, 0u);
                wr32(rdram, exitMenuItemsVa + 0x28u, exitGameLabelVa);
                wr32(rdram, exitMenuItemsVa + 0x2Cu, confirmVa);

                wr32(rdram, exitMenuVa + 0x00u, exitMenuItemsVa);
                wr8(rdram,  exitMenuVa + 0x04u, 3u);
                wr16(rdram, exitMenuVa + 0x06u, 0u);
                wr32(rdram, exitMenuVa + 0x08u, exitSubLabelVa);
                wr32(rdram, exitMenuVa + 0x1Cu, rd32(rdram, g_pmRootMenuVa + 0x1Cu));
                wr32(rdram, exitMenuVa + 0x20u, 0u);
                wr32(rdram, exitMenuVa + 0x24u, rd32(rdram, g_pmRootMenuVa + 0x24u) ? rd32(rdram, g_pmRootMenuVa + 0x24u)
                                                                                       : kVa_PAUSEMENU_Handler);
                wr32(rdram, exitMenuVa + 0x28u, rd32(rdram, g_pmRootMenuVa + 0x28u));
                wr32(rdram, exitMenuVa + 0x30u, g_pmRootMenuVa);
                wr32(rdram, confirmVa + 0x30u, exitMenuVa);
                wr32(rdram, exitItemsVa + 0x0Cu, exitMenuVa);
                if (stockExitMenuTarget >= 0x00100000u && stockExitMenuTarget < PS2_RAM_SIZE)
                    wr32(rdram, stockExitMenuTarget + 0x30u, exitMenuVa);

                const uint32_t newCount = static_cast<uint32_t>(rootCount) + 1u;
                const uint32_t newItems = allocPool(g_pmPool, rdram, newCount * kMenuItemSize, 16u);
                std::memcpy(rdram + (newItems & PS2_RAM_MASK), rdram + (rootItems & PS2_RAM_MASK),
                            static_cast<uint32_t>(rootCount) * kMenuItemSize);

                // Repurpose old Exit-to-Menu slot for Host "Lobby Settings"
                const uint32_t lobbyRowVa = newItems + static_cast<uint32_t>(rootCount - 1u) * kMenuItemSize;
                wr32(rdram, lobbyRowVa + 0x00u, kMenuItemCallback);
                wr32(rdram, lobbyRowVa + 0x04u, pal_net_role() == 1 ? 0u : kRowHidden);
                wr32(rdram, lobbyRowVa + 0x08u, lobbySetLabelVa);
                wr32(rdram, lobbyRowVa + 0x0Cu, kFnVa_PauseLobbySettings);
                g_pmLobbySettingsRowVa = lobbyRowVa;

                const uint32_t exitRowVa = newItems + static_cast<uint32_t>(rootCount) * kMenuItemSize;
                wr32(rdram, exitRowVa + 0x00u, 0u);
                wr32(rdram, exitRowVa + 0x04u, 0u);
                wr32(rdram, exitRowVa + 0x08u, exitSubLabelVa);
                wr32(rdram, exitRowVa + 0x0Cu, exitMenuVa);
                if (g_pmEditProfileRowVa >= rootItems && g_pmEditProfileRowVa < quitRowVa + kMenuItemSize)
                    g_pmEditProfileRowVa = newItems + (g_pmEditProfileRowVa - rootItems);
                wr32(rdram, g_pmRootMenuVa + 0x00u, newItems);
                wr8(rdram,  g_pmRootMenuVa + 0x04u, static_cast<uint8_t>(newCount));
                if (kVa_PAUSEMENU_MainItems != 0u)
                    wr32(rdram, kVa_PAUSEMENU_MainItems, newItems);

                for (uint32_t i = 0; i < newCount; ++i)
                {
                    const uint32_t rowVa = newItems + i * kMenuItemSize;
                    const uint32_t target = rd32(rdram, rowVa + 0x0Cu);
                    if (target == menusBase + 0x34u)
                        g_pmSaveRowVa = rowVa;
                    else if (target == menusBase + 0x68u)
                        g_pmHubRowVa = rowVa;
                }
                applyGuestPauseRowHiding(rdram);
            }
        }

        uint32_t optMenuVa = 0u, soundMenuVa = 0u, screenAlignMenuVa = 0u;
        for (uint32_t i = 0; i < 8u; ++i)
        {
            const uint32_t mVa = menusBase + i * kMenuStructSize;
            const uint32_t fnInit = rd32(rdram, mVa + 0x1Cu);
            if (fnInit == kVa_PAUSEMENU_OptionsInit)
            {
                optMenuVa = mVa;
            }
            else if (fnInit == kVa_PAUSEMENU_SoundInit)
            {
                soundMenuVa = mVa;
            }
            else if (fnInit == kVa_PAUSEMENU_ScreenAlignInit)
            {
                screenAlignMenuVa = mVa;
            }
        }
        g_pmSoundMenuVa = soundMenuVa;
        g_pmScreenAlignMenuVa = screenAlignMenuVa;

        if (optMenuVa != 0u && screenAlignMenuVa != 0u)
        {
            // Language is a main-menu option only (Xbox parity): Return, Sound Options, Display, Controls.
            g_pmLanguageMenuVa = 0u;
            rewriteNativeOptionsMenu(g_pmPool, rdram, optMenuVa, kVa_PAUSEMENU_OptItems,
                                     screenAlignMenuVa, 0u, g_pmControlsComboVa);
        }
        if (soundMenuVa != 0u)
            expandNativeSoundMenu(g_pmPool, rdram, soundMenuVa, kVa_PAUSEMENU_SoundItems);
    }

    // ---- Native Display Settings Panel (1:1 port of cith-recomp/display_menu.c:1193-1655) ----
    constexpr float DP_X = 104.0f, DP_Y = 72.0f, DP_W = 432.0f, DP_H = 316.0f;
    constexpr float DP_LBL_X = 124.0f;
    constexpr float DP_CTRL_X = 286.0f, DP_CTRL_W = 230.0f;
    constexpr float DP_WIN_Y = 132.0f, DP_WIN_H = 32.0f;
    constexpr float DP_ASP_Y = 182.0f, DP_ASP_H = 34.0f;
    constexpr float DP_RES_Y = 234.0f, DP_RES_H = 32.0f;
    constexpr float DP_DD_Y = 268.0f, DP_DD_ITEM_H = 26.0f, DP_DD_H = 108.0f, DP_DD_SB_W = 20.0f;
    constexpr float DP_BTN_Y = 330.0f, DP_BTN_H = 34.0f, DP_BTN_W = 122.0f;
    constexpr float DP_APPLY_X = 124.0f;
    constexpr float DP_DEF_X   = 259.0f;
    constexpr float DP_BACK_X  = 394.0f;
    constexpr float CP_X = 148.0f, CP_Y = 144.0f, CP_W = 344.0f, CP_H = 166.0f;
    constexpr float CP_BTN_Y = 256.0f, CP_BTN_H = 34.0f, CP_BTN_W = 124.0f;
    constexpr float CP_YES_X = 184.0f, CP_NO_X = 332.0f;

    inline bool ptInRect(float px, float py, float x, float y, float w, float h)
    {
        return px >= x && px < x + w && py >= y && py < y + h;
    }

    void uiPushRect(PalMenuVertex *verts, unsigned &count, unsigned cap,
                    float x, float y, float w, float h, uint32_t col)
    {
        if (count + 6u > cap)
            return;
        pal_menu_paint_rect(verts + count, x, y, w, h, col);
        count += 6u;
    }

    void uiPushFrame(PalMenuVertex *verts, unsigned &count, unsigned cap,
                     float x, float y, float w, float h, float border, uint32_t fill, uint32_t rim)
    {
        uiPushRect(verts, count, cap, x, y, w, h, rim);
        uiPushRect(verts, count, cap, x + border, y + border, w - border * 2.0f, h - border * 2.0f, fill);
    }

    void uiPushTri(PalMenuVertex *verts, unsigned &count, unsigned cap,
                   float x0, float y0, float x1, float y1, float x2, float y2, uint32_t col)
    {
        if (count + 3u > cap)
            return;
        verts[count++] = PalMenuVertex{x0, y0, 0.0f, 1.0f, col};
        verts[count++] = PalMenuVertex{x1, y1, 0.0f, 1.0f, col};
        verts[count++] = PalMenuVertex{x2, y2, 0.0f, 1.0f, col};
    }

    void formatDisplayResolution(bool wide16x9, int idx, char *out, size_t cap)
    {
        const int clamped = std::clamp(idx, 0, cith::kRenderPresetCount - 1);
        const auto &p = cith::kRenderPresets[clamped];
        std::snprintf(out, cap, "%dx%d (%s)", wide16x9 ? p.w16 : p.w4, wide16x9 ? p.h16 : p.h4, p.tag);
    }

    const char *localizedUnsavedChanges(const char *code)
    {
        if (!code) return "Unsaved changes";
        if (std::strcmp(code, "de") == 0) return "Nicht gespeichert";
        if (std::strcmp(code, "fr") == 0) return "Non enregistr\xE9";
        if (std::strcmp(code, "es") == 0) return "Sin guardar";
        if (std::strcmp(code, "it") == 0) return "Non salvato";
        return "Unsaved changes";
    }

    bool displayHasChanges()
    {
        const auto &st = cith::settings();
        return g_disp.draftFullscreen != st.fullscreen ||
               g_disp.draftWidescreen != st.widescreen16x9 ||
               g_disp.draftScale != st.renderPresetIndex;
    }

    void displayEnsureScrollVisible()
    {
        if (g_disp.dropdownSel < g_disp.dropdownScroll)
            g_disp.dropdownScroll = g_disp.dropdownSel;
        if (g_disp.dropdownSel >= g_disp.dropdownScroll + kDisplayDropdownVisible)
            g_disp.dropdownScroll = g_disp.dropdownSel - kDisplayDropdownVisible + 1;
        g_disp.dropdownScroll = std::clamp(g_disp.dropdownScroll, 0,
                                           cith::kRenderPresetCount - kDisplayDropdownVisible);
    }

    void displaySyncDraft()
    {
        const auto &st = cith::settings();
        g_disp.draftFullscreen = st.fullscreen;
        g_disp.draftWidescreen = st.widescreen16x9;
        g_disp.draftScale = std::clamp(st.renderPresetIndex, 0, cith::kRenderPresetCount - 1);
        g_disp.focus = DISP_FOCUS_ASPECT;
        g_disp.dropdownOpen = false;
        g_disp.dropdownSel = g_disp.draftScale;
        g_disp.dropdownScroll = std::clamp(g_disp.draftScale, 0,
                                           cith::kRenderPresetCount - kDisplayDropdownVisible);
        g_disp.confirmOpen = false;
        g_disp.confirmYes = true;
        g_disp.wantReturn = false;
        g_disp.open = true;
        {
            std::lock_guard<std::mutex> lock(cith::bridge().uiMutex);
            g_disp.lastLeftClickGen = cith::bridge().mouse.leftClickGen;
            g_disp.lastRightClickGen = cith::bridge().mouse.rightClickGen;
            cith::bridge().mouse.wheelDelta = 0.0f;
        }
        g_disp.prevNavMask = cith::bridge().displayNavDown.load(std::memory_order_relaxed);
    }

    void displayStageDefaults()
    {
        g_disp.draftFullscreen = false;
        g_disp.draftWidescreen = true;
        g_disp.draftScale = 1; // HD (1280x720)
        g_disp.dropdownSel = g_disp.draftScale;
        displayEnsureScrollVisible();
        g_disp.dropdownOpen = false;
        g_disp.confirmOpen = false;
    }

    void displayApplyConfirmed()
    {
        {
            std::lock_guard<std::mutex> lock(cith::bridge().uiMutex);
            cith::bridge().pendingFullscreen = g_disp.draftFullscreen;
            cith::bridge().pendingWidescreen = g_disp.draftWidescreen;
            cith::bridge().pendingPresetIndex = g_disp.draftScale;
        }
        cith::bridge().pendingDisplayApply.store(true, std::memory_order_release);
        g_disp.confirmOpen = false;
    }

    void displayOnCancel()
    {
        if (g_disp.confirmOpen)
        {
            g_disp.confirmOpen = false;
            return;
        }
        if (g_disp.dropdownOpen)
        {
            g_disp.dropdownOpen = false;
            return;
        }
        g_disp.open = false;
        g_disp.wantReturn = true;
    }

    void displayOnConfirm()
    {
        if (g_disp.confirmOpen)
        {
            if (g_disp.confirmYes)
                displayApplyConfirmed();
            else
                g_disp.confirmOpen = false;
            return;
        }
        if (g_disp.dropdownOpen)
        {
            g_disp.draftScale = g_disp.dropdownSel;
            g_disp.dropdownOpen = false;
            return;
        }
        switch (g_disp.focus)
        {
        case DISP_FOCUS_WINDOW:
            g_disp.draftFullscreen = !g_disp.draftFullscreen;
            break;
        case DISP_FOCUS_ASPECT:
            g_disp.draftWidescreen = !g_disp.draftWidescreen;
            break;
        case DISP_FOCUS_SCALE:
            g_disp.dropdownOpen = true;
            g_disp.dropdownSel = g_disp.draftScale;
            displayEnsureScrollVisible();
            break;
        case DISP_FOCUS_APPLY:
            if (displayHasChanges())
            {
                g_disp.confirmOpen = true;
                g_disp.confirmYes = true;
            }
            break;
        case DISP_FOCUS_DEFAULTS:
            displayStageDefaults();
            break;
        case DISP_FOCUS_BACK:
            g_disp.open = false;
            g_disp.wantReturn = true;
            break;
        }
    }

    void displayOnDir(bool up, bool down, bool left, bool right)
    {
        if (g_disp.confirmOpen)
        {
            if (left || right)
                g_disp.confirmYes = !g_disp.confirmYes;
            return;
        }
        if (g_disp.dropdownOpen)
        {
            if (up && g_disp.dropdownSel > 0)
            {
                --g_disp.dropdownSel;
                displayEnsureScrollVisible();
            }
            else if (down && g_disp.dropdownSel < cith::kRenderPresetCount - 1)
            {
                ++g_disp.dropdownSel;
                displayEnsureScrollVisible();
            }
            return;
        }
        if (up)
        {
            if (g_disp.focus >= DISP_FOCUS_APPLY)
                g_disp.focus = DISP_FOCUS_SCALE;
            else if (g_disp.focus > 0)
                --g_disp.focus;
            else
                g_disp.focus = DISP_FOCUS_BACK;
        }
        else if (down)
        {
            if (g_disp.focus < DISP_FOCUS_APPLY)
                ++g_disp.focus;
            else
                g_disp.focus = DISP_FOCUS_WINDOW;
        }
        else if (left)
        {
            if (g_disp.focus == DISP_FOCUS_WINDOW)
                g_disp.draftFullscreen = false;
            else if (g_disp.focus == DISP_FOCUS_ASPECT)
                g_disp.draftWidescreen = true;
            else if (g_disp.focus == DISP_FOCUS_SCALE && g_disp.draftScale > 0)
                --g_disp.draftScale;
            else if (g_disp.focus == DISP_FOCUS_DEFAULTS)
                g_disp.focus = DISP_FOCUS_APPLY;
            else if (g_disp.focus == DISP_FOCUS_BACK)
                g_disp.focus = DISP_FOCUS_DEFAULTS;
        }
        else if (right)
        {
            if (g_disp.focus == DISP_FOCUS_WINDOW)
                g_disp.draftFullscreen = true;
            else if (g_disp.focus == DISP_FOCUS_ASPECT)
                g_disp.draftWidescreen = false;
            else if (g_disp.focus == DISP_FOCUS_SCALE && g_disp.draftScale < cith::kRenderPresetCount - 1)
                ++g_disp.draftScale;
            else if (g_disp.focus == DISP_FOCUS_APPLY)
                g_disp.focus = DISP_FOCUS_DEFAULTS;
            else if (g_disp.focus == DISP_FOCUS_DEFAULTS)
                g_disp.focus = DISP_FOCUS_BACK;
        }
    }

    void tickDisplayPanelNative()
    {
        if (!g_disp.open)
            displaySyncDraft();

        // Keyboard / gamepad edge navigation
        const uint32_t navNow = cith::bridge().displayNavDown.load(std::memory_order_relaxed);
        const uint32_t navEdge = navNow & ~g_disp.prevNavMask;
        g_disp.prevNavMask = navNow;
        if ((navEdge & (1u << 5)) != 0u)
        {
            displayOnCancel();
            return;
        }
        if ((navEdge & 0x0Fu) != 0u)
        {
            displayOnDir((navEdge & 1u) != 0u, (navEdge & 2u) != 0u,
                         (navEdge & 4u) != 0u, (navEdge & 8u) != 0u);
        }
        if ((navEdge & (1u << 4)) != 0u)
        {
            displayOnConfirm();
            if (g_disp.wantReturn)
                return;
        }

        // Mouse wheel + click handling in virtual 640x480 UI space
        cith::NativeMouseInput m{};
        int wheelSteps = 0;
        {
            std::lock_guard<std::mutex> lock(cith::bridge().uiMutex);
            m = cith::bridge().mouse;
            if (std::fabs(cith::bridge().mouse.wheelDelta) >= 0.5f)
            {
                wheelSteps = (cith::bridge().mouse.wheelDelta > 0.0f) ? 1 : -1;
                cith::bridge().mouse.wheelDelta = 0.0f;
            }
        }

        if (wheelSteps != 0 && g_disp.dropdownOpen && !g_disp.confirmOpen)
        {
            g_disp.dropdownScroll = std::clamp(g_disp.dropdownScroll - wheelSteps, 0,
                                               cith::kRenderPresetCount - kDisplayDropdownVisible);
        }

        if (m.rightClickGen != g_disp.lastRightClickGen)
        {
            g_disp.lastRightClickGen = m.rightClickGen;
            displayOnCancel();
            return;
        }

        if (m.leftClickGen == g_disp.lastLeftClickGen)
            return;
        g_disp.lastLeftClickGen = m.leftClickGen;
        if (!m.inViewport)
            return;

        const float x = m.uiX;
        const float y = m.uiY;

        if (y >= 400.0f && y < 448.0f && x >= 478.0f && x < 619.0f)
        {
            displayOnCancel();
            return;
        }

        if (g_disp.confirmOpen)
        {
            if (ptInRect(x, y, CP_YES_X, CP_BTN_Y, CP_BTN_W, CP_BTN_H))
            {
                g_disp.confirmYes = true;
                displayApplyConfirmed();
            }
            else if (ptInRect(x, y, CP_NO_X, CP_BTN_Y, CP_BTN_W, CP_BTN_H))
            {
                g_disp.confirmOpen = false;
            }
            return;
        }

        if (g_disp.dropdownOpen)
        {
            const float sbX = DP_CTRL_X + DP_CTRL_W - DP_DD_SB_W;
            if (ptInRect(x, y, sbX, DP_DD_Y, DP_DD_SB_W, 20.0f))
            {
                if (g_disp.dropdownScroll > 0) --g_disp.dropdownScroll;
                return;
            }
            if (ptInRect(x, y, sbX, DP_DD_Y + DP_DD_H - 20.0f, DP_DD_SB_W, 20.0f))
            {
                if (g_disp.dropdownScroll < cith::kRenderPresetCount - kDisplayDropdownVisible)
                    ++g_disp.dropdownScroll;
                return;
            }
            if (ptInRect(x, y, DP_CTRL_X, DP_DD_Y, DP_CTRL_W - DP_DD_SB_W, DP_DD_H))
            {
                const int row = static_cast<int>((y - (DP_DD_Y + 2.0f)) / DP_DD_ITEM_H);
                if (row >= 0 && row < kDisplayDropdownVisible)
                {
                    const int sc = g_disp.dropdownScroll + row;
                    if (sc >= 0 && sc < cith::kRenderPresetCount)
                    {
                        g_disp.draftScale = sc;
                        g_disp.dropdownSel = sc;
                    }
                }
                g_disp.dropdownOpen = false;
                return;
            }
            g_disp.dropdownOpen = false;
            if (ptInRect(x, y, DP_CTRL_X, DP_RES_Y, DP_CTRL_W, DP_RES_H))
                return;
        }

        const float halfW = DP_CTRL_W * 0.5f;
        if (ptInRect(x, y, DP_CTRL_X, DP_WIN_Y, halfW, DP_WIN_H))
        {
            g_disp.focus = DISP_FOCUS_WINDOW;
            g_disp.draftFullscreen = false;
        }
        else if (ptInRect(x, y, DP_CTRL_X + halfW, DP_WIN_Y, halfW, DP_WIN_H))
        {
            g_disp.focus = DISP_FOCUS_WINDOW;
            g_disp.draftFullscreen = true;
        }
        else if (ptInRect(x, y, DP_CTRL_X, DP_ASP_Y, halfW, DP_ASP_H))
        {
            g_disp.focus = DISP_FOCUS_ASPECT;
            g_disp.draftWidescreen = true;
        }
        else if (ptInRect(x, y, DP_CTRL_X + halfW, DP_ASP_Y, halfW, DP_ASP_H))
        {
            g_disp.focus = DISP_FOCUS_ASPECT;
            g_disp.draftWidescreen = false;
        }
        else if (ptInRect(x, y, DP_CTRL_X, DP_RES_Y, DP_CTRL_W, DP_RES_H))
        {
            g_disp.focus = DISP_FOCUS_SCALE;
            g_disp.dropdownOpen = true;
            g_disp.dropdownSel = g_disp.draftScale;
            displayEnsureScrollVisible();
        }
        else if (ptInRect(x, y, DP_APPLY_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H))
        {
            g_disp.focus = DISP_FOCUS_APPLY;
            if (displayHasChanges())
            {
                g_disp.confirmOpen = true;
                g_disp.confirmYes = true;
            }
        }
        else if (ptInRect(x, y, DP_DEF_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H))
        {
            g_disp.focus = DISP_FOCUS_DEFAULTS;
            displayStageDefaults();
        }
        else if (ptInRect(x, y, DP_BACK_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H))
        {
            g_disp.focus = DISP_FOCUS_BACK;
            g_disp.open = false;
            g_disp.wantReturn = true;
        }
    }

    void drawDisplayPanelNative(uint8_t *rdram, PS2Runtime *rt)
    {
        if (!g_disp.open)
            displaySyncDraft();

        const auto &loc = cith::uiStrings();
        PalMenuVertex verts[6 * 64];
        unsigned count = 0u;
        constexpr unsigned cap = sizeof(verts) / sizeof(verts[0]);

        constexpr uint32_t colPanelBg  = 0xFF1E1B22u;
        constexpr uint32_t colPanelRim = 0xFFDAB667u;
        constexpr uint32_t colAccent   = 0xFFFFD83Bu;
        constexpr uint32_t colBoxBg    = 0xFF28252Du;
        constexpr uint32_t colBoxRim   = 0xFF8C847Du;
        constexpr uint32_t colFocusRim = 0xFFFFE570u;
        constexpr uint32_t colPillOn   = 0xFFD49E2Au;
        constexpr uint32_t colPillRim  = 0xFFFFF0A8u;
        constexpr uint32_t colBtnBg    = 0xFF2E2934u;
        constexpr uint32_t colDdBg     = 0xFF231F28u;
        constexpr uint32_t colDdHl     = 0xFF5A4722u;
        constexpr uint32_t colSbTrack  = 0xFF18151Cu;
        constexpr uint32_t colSbThumb  = 0xFFD49E2Au;

        uiPushFrame(verts, count, cap, DP_X, DP_Y, DP_W, DP_H, 2.0f, colPanelBg, colPanelRim);
        uiPushRect(verts, count, cap, DP_X + 2.0f, DP_Y + 2.0f, DP_W - 4.0f, 3.0f, colAccent);

        if (g_disp.confirmOpen)
        {
            uiPushFrame(verts, count, cap, CP_X, CP_Y, CP_W, CP_H, 2.0f, 0xFF18151Du, colAccent);
            uiPushRect(verts, count, cap, CP_X + 2.0f, CP_Y + 2.0f, CP_W - 4.0f, 3.0f, colAccent);
            uiPushFrame(verts, count, cap, CP_YES_X, CP_BTN_Y, CP_BTN_W, CP_BTN_H, 1.5f,
                        g_disp.confirmYes ? colPillOn : colBtnBg,
                        g_disp.confirmYes ? colPillRim : colBoxRim);
            uiPushFrame(verts, count, cap, CP_NO_X, CP_BTN_Y, CP_BTN_W, CP_BTN_H, 1.5f,
                        !g_disp.confirmYes ? colPillOn : colBtnBg,
                        !g_disp.confirmYes ? colPillRim : colBoxRim);
            pal_menu_paint_draw(verts, count);

            queueBmpFontCentered(rdram, rt, loc.display, DP_X + DP_W * 0.5f, DP_Y + 28.0f, 360.0f, 0.88f, 255, 224, 96);
            queueBmpFontCentered(rdram, rt, loc.confirmTitle, CP_X + CP_W * 0.5f, CP_Y + 56.0f, CP_W - 24.0f, 0.78f, 255, 232, 128);
            queueBmpFontCentered(rdram, rt, loc.yes, CP_YES_X + CP_BTN_W * 0.5f, CP_BTN_Y + CP_BTN_H * 0.5f,
                                 CP_BTN_W - 12.0f, 0.72f, 255, 255, 255);
            queueBmpFontCentered(rdram, rt, loc.no, CP_NO_X + CP_BTN_W * 0.5f, CP_BTN_Y + CP_BTN_H * 0.5f,
                                 CP_BTN_W - 12.0f, 0.72f, 255, 255, 255);
            return;
        }

        const float halfW = (DP_CTRL_W - 6.0f) * 0.5f;
        uiPushFrame(verts, count, cap, DP_CTRL_X, DP_WIN_Y, DP_CTRL_W, DP_WIN_H, 1.5f,
                    colBoxBg, g_disp.focus == DISP_FOCUS_WINDOW ? colFocusRim : colBoxRim);
        uiPushFrame(verts, count, cap,
                    g_disp.draftFullscreen ? (DP_CTRL_X + 3.0f + halfW) : (DP_CTRL_X + 3.0f),
                    DP_WIN_Y + 3.0f, halfW, DP_WIN_H - 6.0f, 1.0f, colPillOn, colPillRim);

        uiPushFrame(verts, count, cap, DP_CTRL_X, DP_ASP_Y, DP_CTRL_W, DP_ASP_H, 1.5f,
                    colBoxBg, g_disp.focus == DISP_FOCUS_ASPECT ? colFocusRim : colBoxRim);
        uiPushFrame(verts, count, cap,
                    g_disp.draftWidescreen ? (DP_CTRL_X + 3.0f) : (DP_CTRL_X + 3.0f + halfW),
                    DP_ASP_Y + 3.0f, halfW, DP_ASP_H - 6.0f, 1.0f, colPillOn, colPillRim);

        uiPushFrame(verts, count, cap, DP_CTRL_X, DP_RES_Y, DP_CTRL_W, DP_RES_H, 1.5f,
                    colBoxBg, (g_disp.focus == DISP_FOCUS_SCALE || g_disp.dropdownOpen) ? colFocusRim : colBoxRim);
        uiPushRect(verts, count, cap, DP_CTRL_X + DP_CTRL_W - 24.0f, DP_RES_Y + 2.0f,
                   1.0f, DP_RES_H - 4.0f, colBoxRim);
        const float chevCx = DP_CTRL_X + DP_CTRL_W - 12.0f;
        const float chevCy = DP_RES_Y + DP_RES_H * 0.5f;
        if (g_disp.dropdownOpen)
            uiPushTri(verts, count, cap, chevCx, chevCy - 4.0f, chevCx - 5.0f, chevCy + 4.0f, chevCx + 5.0f, chevCy + 4.0f, colAccent);
        else
            uiPushTri(verts, count, cap, chevCx - 5.0f, chevCy - 3.0f, chevCx + 5.0f, chevCy - 3.0f, chevCx, chevCy + 5.0f, colAccent);

        const bool dirty = displayHasChanges();
        if (g_disp.dropdownOpen)
        {
            uiPushFrame(verts, count, cap, DP_CTRL_X, DP_DD_Y, DP_CTRL_W, DP_DD_H, 1.5f, colDdBg, colFocusRim);
            const float listW = DP_CTRL_W - DP_DD_SB_W - 2.0f;
            for (int i = 0; i < kDisplayDropdownVisible; ++i)
            {
                const int sc = g_disp.dropdownScroll + i;
                if (sc >= cith::kRenderPresetCount) break;
                const float iy = DP_DD_Y + 2.0f + i * DP_DD_ITEM_H;
                if (sc == g_disp.dropdownSel)
                    uiPushFrame(verts, count, cap, DP_CTRL_X + 2.0f, iy, listW, DP_DD_ITEM_H, 1.0f, colDdHl, colAccent);
                else if (sc == g_disp.draftScale)
                    uiPushRect(verts, count, cap, DP_CTRL_X + 2.0f, iy, listW, DP_DD_ITEM_H, 0xFF342D3Bu);
            }
            const float sbX = DP_CTRL_X + DP_CTRL_W - DP_DD_SB_W;
            uiPushRect(verts, count, cap, sbX, DP_DD_Y + 2.0f, DP_DD_SB_W - 2.0f, DP_DD_H - 4.0f, colSbTrack);
            const uint32_t upCol = g_disp.dropdownScroll > 0 ? colAccent : 0xFF56505Au;
            const uint32_t dnCol = g_disp.dropdownScroll < (cith::kRenderPresetCount - kDisplayDropdownVisible) ? colAccent : 0xFF56505Au;
            uiPushTri(verts, count, cap, sbX + 9.0f, DP_DD_Y + 6.0f, sbX + 4.0f, DP_DD_Y + 14.0f, sbX + 14.0f, DP_DD_Y + 14.0f, upCol);
            uiPushTri(verts, count, cap, sbX + 4.0f, DP_DD_Y + DP_DD_H - 14.0f, sbX + 14.0f, DP_DD_Y + DP_DD_H - 14.0f,
                      sbX + 9.0f, DP_DD_Y + DP_DD_H - 6.0f, dnCol);
            const float trackY = DP_DD_Y + 18.0f;
            const float trackH = DP_DD_H - 36.0f;
            const float thumbH = trackH * (static_cast<float>(kDisplayDropdownVisible) / static_cast<float>(cith::kRenderPresetCount));
            const float maxScroll = static_cast<float>(cith::kRenderPresetCount - kDisplayDropdownVisible);
            const float thumbY = trackY + (maxScroll > 0.0f ? (trackH - thumbH) * (static_cast<float>(g_disp.dropdownScroll) / maxScroll) : 0.0f);
            uiPushRect(verts, count, cap, sbX + 3.0f, thumbY, DP_DD_SB_W - 8.0f, thumbH, colSbThumb);
        }
        else
        {
            uiPushFrame(verts, count, cap, DP_APPLY_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H, 1.5f,
                        dirty ? (g_disp.focus == DISP_FOCUS_APPLY ? colPillOn : 0xFF56431Eu) : 0xFF25222Au,
                        g_disp.focus == DISP_FOCUS_APPLY ? colFocusRim : (dirty ? colPanelRim : 0xFF5C565Eu));
            uiPushFrame(verts, count, cap, DP_DEF_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H, 1.5f,
                        g_disp.focus == DISP_FOCUS_DEFAULTS ? colPillOn : colBtnBg,
                        g_disp.focus == DISP_FOCUS_DEFAULTS ? colFocusRim : colBoxRim);
            uiPushFrame(verts, count, cap, DP_BACK_X, DP_BTN_Y, DP_BTN_W, DP_BTN_H, 1.5f,
                        g_disp.focus == DISP_FOCUS_BACK ? colPillOn : colBtnBg,
                        g_disp.focus == DISP_FOCUS_BACK ? colFocusRim : colBoxRim);
        }

        pal_menu_paint_draw(verts, count);

        queueBmpFontCentered(rdram, rt, loc.display, DP_X + DP_W * 0.5f, DP_Y + 28.0f, 360.0f, 0.88f, 255, 224, 96);
        queueBmpFontLeft(rdram, rt, loc.window, DP_LBL_X, DP_WIN_Y + DP_WIN_H * 0.5f, 154.0f, 0.68f,
                         255, g_disp.focus == DISP_FOCUS_WINDOW ? 245 : 220, g_disp.focus == DISP_FOCUS_WINDOW ? 160 : 120);
        queueBmpFontLeft(rdram, rt, loc.aspectRatio, DP_LBL_X, DP_ASP_Y + DP_ASP_H * 0.5f, 154.0f, 0.68f,
                         255, g_disp.focus == DISP_FOCUS_ASPECT ? 245 : 220, g_disp.focus == DISP_FOCUS_ASPECT ? 160 : 120);
        queueBmpFontLeft(rdram, rt, loc.render, DP_LBL_X, DP_RES_Y + DP_RES_H * 0.5f, 154.0f, 0.68f,
                         255, g_disp.focus == DISP_FOCUS_SCALE ? 245 : 220, g_disp.focus == DISP_FOCUS_SCALE ? 160 : 120);

        queueBmpFontCentered(rdram, rt, loc.windowed, DP_CTRL_X + 3.0f + halfW * 0.5f, DP_WIN_Y + DP_WIN_H * 0.5f,
                             halfW - 8.0f, 0.60f,
                             !g_disp.draftFullscreen ? 255 : 175, !g_disp.draftFullscreen ? 255 : 170, !g_disp.draftFullscreen ? 255 : 165);
        queueBmpFontCentered(rdram, rt, loc.fullscreen, DP_CTRL_X + 3.0f + halfW * 1.5f, DP_WIN_Y + DP_WIN_H * 0.5f,
                             halfW - 8.0f, 0.60f,
                             g_disp.draftFullscreen ? 255 : 175, g_disp.draftFullscreen ? 255 : 170, g_disp.draftFullscreen ? 255 : 165);

        queueBmpFontCentered(rdram, rt, "16:9", DP_CTRL_X + 3.0f + halfW * 0.5f, DP_ASP_Y + DP_ASP_H * 0.5f,
                             halfW - 8.0f, 0.72f,
                             g_disp.draftWidescreen ? 255 : 175, g_disp.draftWidescreen ? 255 : 170, g_disp.draftWidescreen ? 255 : 165);
        queueBmpFontCentered(rdram, rt, "4:3", DP_CTRL_X + 3.0f + halfW * 1.5f, DP_ASP_Y + DP_ASP_H * 0.5f,
                             halfW - 8.0f, 0.72f,
                             !g_disp.draftWidescreen ? 255 : 175, !g_disp.draftWidescreen ? 255 : 170, !g_disp.draftWidescreen ? 255 : 165);

        char resBuf[40];
        formatDisplayResolution(g_disp.draftWidescreen, g_disp.draftScale, resBuf, sizeof(resBuf));
        queueBmpFontLeft(rdram, rt, resBuf, DP_CTRL_X + 10.0f, DP_RES_Y + DP_RES_H * 0.5f,
                         DP_CTRL_W - 38.0f, 0.60f, 255, 255, 255);

        if (g_disp.dropdownOpen)
        {
            for (int i = 0; i < kDisplayDropdownVisible; ++i)
            {
                const int sc = g_disp.dropdownScroll + i;
                if (sc >= cith::kRenderPresetCount) break;
                formatDisplayResolution(g_disp.draftWidescreen, sc, resBuf, sizeof(resBuf));
                const float iy = DP_DD_Y + 2.0f + i * DP_DD_ITEM_H + DP_DD_ITEM_H * 0.5f;
                const bool hi = (sc == g_disp.dropdownSel || sc == g_disp.draftScale);
                queueBmpFontLeft(rdram, rt, resBuf, DP_CTRL_X + 10.0f, iy,
                                 DP_CTRL_W - DP_DD_SB_W - 14.0f, 0.58f,
                                 hi ? 255 : 210, hi ? 245 : 205, hi ? 185 : 200);
            }
        }
        else
        {
            if (dirty)
            {
                queueBmpFontCentered(rdram, rt, localizedUnsavedChanges(loc.code),
                                     DP_X + DP_W * 0.5f, 300.0f, DP_W - 32.0f, 0.56f, 255, 214, 96);
            }
            queueBmpFontCentered(rdram, rt, loc.apply, DP_APPLY_X + DP_BTN_W * 0.5f, DP_BTN_Y + DP_BTN_H * 0.5f,
                                 DP_BTN_W - 10.0f, 0.66f,
                                 dirty ? 255 : 140, dirty ? 255 : 138, dirty ? 255 : 138);
            queueBmpFontCentered(rdram, rt, loc.defaults, DP_DEF_X + DP_BTN_W * 0.5f, DP_BTN_Y + DP_BTN_H * 0.5f,
                                 DP_BTN_W - 10.0f, 0.66f, 255, 245, 220);
            queueBmpFontCentered(rdram, rt, loc.back, DP_BACK_X + DP_BTN_W * 0.5f, DP_BTN_Y + DP_BTN_H * 0.5f,
                                 DP_BTN_W - 10.0f, 0.66f, 255, 245, 220);
        }
    }

    // ---- Native Master Volume Slider Rail (1:1 port of cith-recomp/display_menu.c:822-855) ----
    void drawMasterVolumeSliderRail()
    {
        if (!cith::bridge().soundMenuActive.load(std::memory_order_relaxed))
            return;
        const auto &ms = g_menuCore.master_slider;
        if (!ms.visible || !(ms.x1 > ms.x0 + 4.0f) || !(ms.h > 0.0f))
            return;

        const float x0 = ms.x0;
        const float x1 = ms.x1;
        const float cy = ms.y + ms.h * 0.52f;
        const float span = x1 - x0;
        const float frac = static_cast<float>(std::clamp(cith::settings().masterVolume, 0, 100)) / 100.0f;
        const float knobX = x0 + span * frac;
        const float knobH = std::clamp(ms.h * 0.72f, 12.0f, 20.0f);

        constexpr uint32_t borderCol = 0xFF141218u;
        constexpr uint32_t trackCol  = 0xFF423C36u;
        const uint32_t fillCol = ms.selected ? 0xFFFFD83Bu : 0xFFD4A22Au;
        const uint32_t knobCol = ms.selected ? 0xFFFFF8DCu : 0xFFFFD040u;

        PalMenuVertex verts[6 * 5];
        unsigned count = 0u;
        uiPushRect(verts, count, 30u, x0 - 1.0f, cy - 3.0f, span + 2.0f, 6.0f, borderCol);
        uiPushRect(verts, count, 30u, x0,        cy - 2.0f, span,        4.0f, trackCol);
        if (knobX > x0)
            uiPushRect(verts, count, 30u, x0,    cy - 2.0f, knobX - x0,  4.0f, fillCol);
        uiPushRect(verts, count, 30u, knobX - 3.0f, cy - knobH * 0.5f - 1.0f, 6.0f, knobH + 2.0f, borderCol);
        uiPushRect(verts, count, 30u, knobX - 2.0f, cy - knobH * 0.5f,        4.0f, knobH,        knobCol);
        pal_menu_paint_draw(verts, count);
    }

    // ---- Native Corner Watermarks ("made by null234" & CITH_VERSION_STRING via BMPFONT) ----
    void clearQueuedStringsPreserveFormat(uint8_t *rdram, PS2Runtime &rt)
    {
        uint8_t savedFmt[0x30]{};
        if (kVa_STRING_Format != 0u)
            std::memcpy(savedFmt, rdram + (kVa_STRING_Format & PS2_RAM_MASK), sizeof(savedFmt));
        if (kVa_STRING_ClearBuffer != 0u)
            callGuest4(rt, kVa_STRING_ClearBuffer, 0u);
        if (kVa_STRING_Format != 0u)
            std::memcpy(rdram + (kVa_STRING_Format & PS2_RAM_MASK), savedFmt, sizeof(savedFmt));
    }

    void flushQueuedStringsDirect(uint8_t *rdram, PS2Runtime &rt, CithPs2TwoDPlacement placement)
    {
        if (!g_orig_STRING_RenderStrings)
            return;
        cithGlGsSetTwoDPlacement(placement);
        GuestStackScope stack;
        R5900Context subCtx{};
        subCtx.r[28] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(g_guestGp)));
        subCtx.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(stack.sp())));
        subCtx.r[31] = _mm_set_epi64x(0, 0);
        subCtx.pc = kVa_STRING_RenderStrings;
        g_orig_STRING_RenderStrings(rdram, &subCtx, &rt);
        if (kVa_SPDMA_StartDMA != 0u)
            callGuest4(rt, kVa_SPDMA_StartDMA, 0u);
        cithGlGsSetCaptureFont1Texture(false);
    }

    void renderCornerWatermarks(uint8_t *rdram, PS2Runtime &rt)
    {
        constexpr float kScale = 0.44f;
        constexpr int16_t kY = kPalVideo ? 456 : 424;
        clearQueuedStringsPreserveFormat(rdram, rt);
        g_forcedStringPlacement = CithPs2TwoDPlacement::Left;
        queueCustomBmpFontText(rdram, &rt, CITH_AUTHOR_STRING, 14, kY, kScale, 210u, 205u, 198u, 105u);
        g_forcedStringPlacement = CithPs2TwoDPlacement::Auto;
        flushQueuedStringsDirect(rdram, rt, CithPs2TwoDPlacement::Left);

        const unsigned verW = measureBmpFontTextWidth(rdram, CITH_VERSION_STRING);
        const int16_t rightX = static_cast<int16_t>(std::max(14.0f, 626.0f - static_cast<float>(verW) * kScale));
        clearQueuedStringsPreserveFormat(rdram, rt);
        g_forcedStringPlacement = CithPs2TwoDPlacement::Right;
        queueCustomBmpFontText(rdram, &rt, CITH_VERSION_STRING, rightX, kY, kScale, 210u, 205u, 198u, 105u);
        g_forcedStringPlacement = CithPs2TwoDPlacement::Auto;
        flushQueuedStringsDirect(rdram, rt, CithPs2TwoDPlacement::Right);
    }

    // ---- 16:9 Widescreen HUD & House Prompt Helpers (1:1 port of cith-recomp/widescreen.c + menu_prompts.c) ----
    inline bool isWidescreenActive()
    {
        return cith::settings().widescreen16x9 && !cith::bridge().inFmv.load(std::memory_order_relaxed);
    }

    inline CithPs2TwoDPlacement hudItemPlacement(const uint8_t *rdram, uint32_t hudObjVa)
    {
        using namespace cith_ps2_addrs;
        if (!isWidescreenActive() || hudObjVa < 0x00100000u || hudObjVa >= PS2_RAM_SIZE - 0x48u)
            return CithPs2TwoDPlacement::Auto;
        using P = CithPs2TwoDPlacement;
        // Exact match with Xbox cith-recomp/widescreen.c:83:
        // [0]=Heart(L), [1]=Cake(L), [2]=Magic(R), [3]=MagicLabel(R), [4]=Keys(L),
        // [5]=Diamond(C), [6]=Clapper(R), [7]=ClapperLabel(R), [8]=HouseChest(C),
        // [9]=HouseMagicLabel(C), [10]=BossHealth(R)
        static constexpr P kAnchors[11] = {
            P::Left, P::Left, P::Right, P::Right, P::Left,
            P::Centre, P::Right, P::Right, P::Centre, P::Centre, P::Right
        };
        if (kVa_MAINHUD_Items != 0u && hudObjVa >= kVa_MAINHUD_Items)
        {
            const uint32_t off = hudObjVa - kVa_MAINHUD_Items;
            if (off % kHudItemStride == 0u && (off / kHudItemStride) < 11u)
                return kAnchors[off / kHudItemStride];
        }
        float x = 320.0f;
        std::memcpy(&x, rdram + ((hudObjVa + 0x08u) & PS2_RAM_MASK), 4);
        if (x < 200.0f) return P::Left;
        if (x > 440.0f) return P::Right;
        return P::Centre;
    }

    inline float mapHudX(float origX, CithPs2TwoDPlacement pl)
    {
        switch (pl)
        {
        case CithPs2TwoDPlacement::Left:
            return origX * 0.75f;
        case CithPs2TwoDPlacement::Right:
            return 160.0f + origX * 0.75f;
        case CithPs2TwoDPlacement::Centre:
        case CithPs2TwoDPlacement::Auto:
        default:
            return 320.0f + (origX - 320.0f) * 0.75f;
        }
    }

    inline bool raiseLevelCollectible(uint8_t *rdram, uint32_t hudObjVa, float &outSavedY)
    {
        using namespace cith_ps2_addrs;
        if (!isWidescreenActive() || kVa_MAINHUD_Items == 0u || kVa_MAIN_uCurLevel == 0u)
            return false;
        if (hudObjVa < kVa_MAINHUD_Items)
            return false;
        const uint32_t off = hudObjVa - kVa_MAINHUD_Items;
        if (off % kHudItemStride != 0u)
            return false;
        const uint32_t slot = off / kHudItemStride;
        float lift = 0.0f;
        if (slot == 5u) lift = 22.5f;
        else if (slot == 6u || slot == 7u) lift = 30.0f;
        else return false;
        if (rd32(rdram, kVa_MAIN_uCurLevel) <= 1u)
            return false;
        std::memcpy(&outSavedY, rdram + ((hudObjVa + 0x0Cu) & PS2_RAM_MASK), 4);
        const float raisedY = outSavedY - lift;
        std::memcpy(rdram + ((hudObjVa + 0x0Cu) & PS2_RAM_MASK), &raisedY, 4);
        return true;
    }

    inline void restoreLevelCollectible(uint8_t *rdram, uint32_t objVa, bool patchedY, float savedY)
    {
        if (patchedY && objVa != 0u)
            std::memcpy(rdram + ((objVa + 0x0Cu) & PS2_RAM_MASK), &savedY, 4);
    }

    bool translateHousePrompt(const unsigned char *raw, size_t len, size_t visible,
                              bool usesKb, CithPromptResult &outRes, CithPs2TwoDPlacement &outPlacement)
    {
        outPlacement = CithPs2TwoDPlacement::Auto;
        if (!raw || len == 0u || len >= CITH_MENU_PROMPT_CAP || visible != len)
            return false;

        // Strip trailing spaces for matching
        size_t trimmedLen = len;
        while (trimmedLen > 0u && raw[trimmedLen - 1u] == ' ')
            --trimmedLen;

        auto matchPrefixGlyph = [&](unsigned char glyph, size_t &afterPrefix) -> bool {
            if (trimmedLen < 3u || raw[0] != glyph)
                return false;
            size_t i = 1u;
            if (i < trimmedLen && raw[i] == ' ') ++i;
            if (i >= trimmedLen || raw[i] != ':') return false;
            ++i;
            if (i < trimmedLen && raw[i] == ' ') ++i;
            afterPrefix = i;
            return afterPrefix < trimmedLen;
        };

        auto eqSlice = [&](size_t start, const char *lit) -> bool {
            const size_t n = std::strlen(lit);
            return (trimmedLen - start) == n && std::memcmp(raw + start, lit, n) == 0;
        };

        struct HouseLabels { const char *select, *enter, *yes, *no; };
        static constexpr HouseLabels kLabels[] = {
            {"Select",        "Enter Level",          "Yes", "No"},
            {"W\xE4hlen",     "Level betreten",       "Ja",  "Nein"},
            {"S\xE9lectionner", "Entrer dans le niveau", "Oui", "Non"},
            {"Seleziona",     "Entra nel livello",    "S\xEC", "No"},
            {"Seleccionar",   "Entrar en el nivel",   "S\xED", "No"},
        };

        size_t after = 0u;
        if (matchPrefixGlyph(0x80u, after))
        {
            outPlacement = CithPs2TwoDPlacement::Left;
            for (const auto &lbl : kLabels)
            {
                const char *rep = nullptr;
                if (eqSlice(after, lbl.select)) rep = lbl.enter;
                else if (eqSlice(after, lbl.yes)) rep = lbl.yes;
                if (rep)
                {
                    if (!usesKb)
                        return false;
                    const size_t n = std::strlen(rep);
                    std::memcpy(outRes.text, rep, n + 1u);
                    outRes.changed = true;
                    outRes.len = n;
                    outRes.visible = n;
                    return true;
                }
            }
            return false;
        }
        if (matchPrefixGlyph(0x7Fu, after))
        {
            outPlacement = CithPs2TwoDPlacement::Right;
            for (const auto &lbl : kLabels)
            {
                if (eqSlice(after, lbl.no))
                {
                    if (!usesKb)
                        return false;
                    const size_t n = std::strlen(lbl.no);
                    std::memcpy(outRes.text, lbl.no, n + 1u);
                    outRes.changed = true;
                    outRes.len = n;
                    outRes.visible = n;
                    return true;
                }
            }
            return false;
        }

        // Check localized Move prompt ("Left, Right: Move", "Links, Rechts: Bewegen", etc.)
        const char *s = reinterpret_cast<const char *>(raw);
        for (const char *pfx : {"Left, Right", "Links, Rechts", "Gauche, Droite",
                                "Gauche / Droite", "Sinistra, Destra", "Izquierda, Derecha"})
        {
            const size_t pn = std::strlen(pfx);
            if (trimmedLen > pn && std::memcmp(s, pfx, pn) == 0)
            {
                outPlacement = CithPs2TwoDPlacement::Right;
                if (!usesKb)
                    return false;
                // Replace "Left, Right" with BMPFONT arrow glyphs "], [" (']' = <-, '[' = ->), matching Xbox b80b1fa8.png
                const size_t restLen = len - pn;
                if (4u + restLen < sizeof(outRes.text))
                {
                    std::memcpy(outRes.text, "], [", 4u);
                    std::memcpy(outRes.text + 4u, s + pn, restLen);
                    outRes.text[4u + restLen] = '\0';
                    outRes.changed = true;
                    outRes.len = 4u + restLen;
                    outRes.visible = outRes.len;
                    return true;
                }
            }
        }
        return false;
    }

    // ---- Shared Menu Prompt, Hitbox & Direct Web-UI Mouse Wrappers ----
    CithPromptResult translatePrompt(const unsigned char *raw, size_t len, size_t visible, bool inSoundMenu)
    {
        CithPromptResult res{};
        const auto &ui = cith::uiStrings();
        const bool usesKb = cith::bridge().usesKeyboard.load(std::memory_order_relaxed);
        const bool menuOpen = cith::bridge().menuActive.load(std::memory_order_relaxed) ||
                              cith::bridge().saveScreenActive.load(std::memory_order_relaxed) ||
                              cith::bridge().inFrontend.load(std::memory_order_relaxed);
        cith_menu_core_format_prompt(raw, len, visible,
                                     usesKb, cith::settings().modernControls,
                                     menuOpen, inSoundMenu,
                                     cith::settings().masterVolume,
                                     ui.masterLabel, ui.pressAnyKey,
                                     &res);
        return res;
    }

    void recordMenuRowAndSliderGeometry(uint8_t *rdram, const char *str, size_t len, const CithPromptResult &tr)
    {
        if (kVa_STRING_Format == 0u || kVa_FONT_FontStyle == 0u)
            return;
        const CithGuestMem mem = makePs2GuestMem(rdram);
        const CithFontMetricsCfg fontCfg = makePs2FontCfg();
        const uint32_t activeMenuVa = (kVa_MENU_pActiveMenu != 0u) ? rd32(rdram, kVa_MENU_pActiveMenu) : 0u;
        const bool dlgActive = cith::bridge().dialogueActive.load(std::memory_order_relaxed);

        // Both hitboxes and mouse.uiX/uiY live directly in virtual 640x480 UI space -> widescreen_compress_x = false!
        cith_menu_core_record_draw(&g_menuCore, &mem, &fontCfg,
                                   kVa_STRING_Format, activeMenuVa, dlgActive, false,
                                   str, len, &tr);
    }

    void handleNativeMenuEnhancements(uint8_t *rdram, PS2Runtime *runtime, uint32_t menuVa)
    {
        if (menuVa < 0x00100000u || menuVa >= PS2_RAM_SIZE)
            return;
        if (cith::bridge().displayPanelActive.load(std::memory_order_acquire) ||
            cith::bridge().modalInputActive.load(std::memory_order_acquire))
            return;

        const uint32_t state = rd32(rdram, menuVa + 0x14u);
        if (state != 1u && state != 2u)
            return;

        // 1. Sync native Controls combo (Modern/Oldschool) across Frontend & Pause pools
        const uint32_t activeComboVa = cith::bridge().inFrontend.load(std::memory_order_relaxed)
                                           ? g_feControlsComboVa
                                           : g_pmControlsComboVa;
        if (activeComboVa != 0u)
        {
            const uint8_t cur = rdram[(activeComboVa + 5u) & PS2_RAM_MASK];
            const bool wantModern = (cur == 0u);
            if (wantModern != cith::settings().modernControls)
            {
                cith::settings().modernControls = wantModern;
                cith::saveSettings();
                if (g_feControlsComboVa != 0u) wr8(rdram, g_feControlsComboVa + 5u, cur);
                if (g_pmControlsComboVa != 0u) wr8(rdram, g_pmControlsComboVa + 5u, cur);
            }
        }

        // 2. Handle 1%-step Master Volume slider via keyboard/gamepad in Sound menu
        const bool isSoundMenu = (menuVa == g_feSoundMenuVa || menuVa == g_pmSoundMenuVa);
        if (isSoundMenu)
        {
            const uint32_t itemsVa = rd32(rdram, menuVa + 0x00u);
            const uint8_t count = rdram[(menuVa + 0x04u) & PS2_RAM_MASK];
            if (count >= 5u && itemsVa >= 0x00100000u && itemsVa < PS2_RAM_SIZE)
            {
                const int curVal = static_cast<int>(rd32(rdram, itemsVa + 0x4Cu));
                if (curVal != g_prevMasterSliderVal)
                {
                    const int delta = (curVal > g_prevMasterSliderVal) ? 1 : -1;
                    auto &st = cith::settings();
                    st.masterVolume = std::clamp(st.masterVolume + delta, 0, 100);
                    cith::applyMasterVolumeNow(st.masterVolume);
                    cith::saveSettings();
                    const uint32_t resetVal = (st.masterVolume <= 0) ? 0u : (st.masterVolume >= 100 ? 10u : 5u);
                    wr32(rdram, itemsVa + 0x4Cu, resetVal);
                    g_prevMasterSliderVal = static_cast<int>(resetVal);
                }
            }
        }

        // 3. Process direct Web-UI mouse clicks, footer buttons & Master drag in virtual 640x480 UI space
        cith::NativeMouseInput m{};
        {
            std::lock_guard<std::mutex> lock(cith::bridge().uiMutex);
            m = cith::bridge().mouse;
        }
        const CithGuestMem mem = makePs2GuestMem(rdram);
        const CithMouseSnapshot snap{m.uiX, m.uiY, m.inViewport, m.leftDown, m.leftClickGen, m.rightClickGen};
        bool hoveringAny = false;
        const CithMouseAction act = cith_menu_core_process_mouse(&g_menuCore, &mem, menuVa, isSoundMenu,
                                                                 cith::settings().masterVolume, &snap, &hoveringAny);
        cith::bridge().nativeMenuHovering.store(hoveringAny, std::memory_order_relaxed);

        switch (act.kind)
        {
        case CITH_MOUSE_ACTION_CONFIRM:
        case CITH_MOUSE_ACTION_DIALOGUE_NEXT:
            cith::bridge().nativeMouseConfirmPulse.store(true, std::memory_order_release);
            break;
        case CITH_MOUSE_ACTION_BACK:
            cith::bridge().nativeMouseBackPulse.store(true, std::memory_order_release);
            break;
        case CITH_MOUSE_ACTION_MASTER_CHANGED:
            cith::settings().masterVolume = act.new_value;
            cith::applyMasterVolumeNow(act.new_value);
            if (act.should_save)
                cith::saveSettings();
            break;
        case CITH_MOUSE_ACTION_SLIDER_CHANGED:
        {
            auto &st = cith::settings();
            if (act.row_index == 1) st.sfxVolume = act.new_value;
            else if (act.row_index == 2) st.speechVolume = act.new_value;
            else if (act.row_index == 3) st.musicVolume = act.new_value;
            cith::saveSettings();
            g_suppressVolumeSave = true;
            writeSavedVolumesToGuest(rdram, runtime, true);
            g_suppressVolumeSave = false;
            if (runtime && kVa_PAUSEMENU_PlayMenuMoveSFX != 0u)
                callGuest4(*runtime, kVa_PAUSEMENU_PlayMenuMoveSFX, 0u);
            break;
        }
        case CITH_MOUSE_ACTION_COMBO_TOGGLED:
            if (act.combo_va == g_feControlsComboVa || act.combo_va == g_pmControlsComboVa)
            {
                cith::settings().modernControls = (act.new_value == 0);
                cith::saveSettings();
                const uint8_t v8 = static_cast<uint8_t>(act.new_value);
                if (g_feControlsComboVa != 0u) wr8(rdram, g_feControlsComboVa + 5u, v8);
                if (g_pmControlsComboVa != 0u) wr8(rdram, g_pmControlsComboVa + 5u, v8);
            }
            if (runtime && kVa_PAUSEMENU_PlayAcceptSFX != 0u)
                callGuest4(*runtime, kVa_PAUSEMENU_PlayAcceptSFX, 0u);
            break;
        default:
            break;
        }
    }

    // ---- Hooks ----
    bool loadRelIntoFixedVa(uint8_t *rdram, const std::filesystem::path &relPath, uint32_t baseVa, uint32_t maxBytes)
    {
        std::ifstream f(relPath, std::ios::binary | std::ios::ate);
        if (!f.is_open())
            return false;
        const std::streamsize sz = f.tellg();
        if (sz <= 48 || static_cast<uint64_t>(sz) > maxBytes)
            return false;
        f.seekg(0, std::ios::beg);
        uint8_t *dst = rdram + (baseVa & PS2_RAM_MASK);
        std::memset(dst, 0, maxBytes);
        if (!f.read(reinterpret_cast<char *>(dst), sz))
            return false;
        std::fprintf(stderr, "[cith] Loaded %s (%lld bytes) -> 0x%08X\n",
                     relPath.filename().string().c_str(), static_cast<long long>(sz), baseVa);
        std::fflush(stderr);
        return true;
    }

    void hook_IO_LoadFilePermIfTrue(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_IO_LoadFilePermIfTrue)
        {
            const uint32_t pathPtr = getRegU32(ctx, 4);
            if (pathPtr != 0u)
            {
                const std::string upper = toUpperAscii(readGuestCString(rdram, pathPtr));
                const auto &io = PS2Runtime::getIoPaths();
                const std::filesystem::path root = !io.cdRoot.empty() ? io.cdRoot : io.elfDirectory;

                if (upper.find("FRONTEND.REL") != std::string::npos)
                {
                    if (loadRelIntoFixedVa(rdram, root / "MENUS" / "FRONTEND.REL", kFrontendRelBaseVa, kRelRegionMaxBytes))
                    {
                        clearFrontendMenuVas();
                        cith::bridge().inFrontend.store(true, std::memory_order_relaxed);
                        setReturnU32(ctx, kFrontendRelBaseVa);
                        ctx->pc = getRegU32(ctx, 31);
                        return;
                    }
                }
                else if (upper.find("HUB.REL") != std::string::npos)
                {
                    if (loadRelIntoFixedVa(rdram, root / "MENUS" / "HUB.REL", kHubRelBaseVa, kRelRegionMaxBytes))
                    {
                        clearFrontendMenuVas();
                        cith::bridge().inFrontend.store(false, std::memory_order_relaxed);
                        setReturnU32(ctx, kHubRelBaseVa);
                        ctx->pc = getRegU32(ctx, 31);
                        return;
                    }
                }
#ifdef CITH_PS2_HAS_LEVEL_OVERLAYS
                else if (upper.find("TEST.REL") != std::string::npos)
                {
                    if (loadRelIntoFixedVa(rdram, root / "NOTDISK" / "TEST.REL", kTestRelBaseVa, kSmallRelMaxBytes))
                    {
                        clearFrontendMenuVas();
                        cith::bridge().inFrontend.store(false, std::memory_order_relaxed);
                        setReturnU32(ctx, kTestRelBaseVa);
                        ctx->pc = getRegU32(ctx, 31);
                        return;
                    }
                }
                else if (upper.find("LEVEL.REL") != std::string::npos)
                {
                    if (loadRelIntoFixedVa(rdram, root / "NOTDISK" / "LEVEL.REL", kLevelRelBaseVa, kSmallRelMaxBytes))
                    {
                        clearFrontendMenuVas();
                        cith::bridge().inFrontend.store(false, std::memory_order_relaxed);
                        setReturnU32(ctx, kLevelRelBaseVa);
                        ctx->pc = getRegU32(ctx, 31);
                        return;
                    }
                }
#endif
            }
        }
        if (g_orig_IO_LoadFilePermIfTrue)
            g_orig_IO_LoadFilePermIfTrue(rdram, ctx, runtime);
    }

    void hook_IOMTM_InitFastload(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t gp = getRegU32(ctx, 28);
        if (gp != 0u)
            g_guestGp = gp;
        if (runtime)
        {
            int oldPrio = 0;
            runtime->eeScheduler().changePriority(0, 2, false, oldPrio);
        }
        wr32(rdram, kVa_IOMTM_uselib, 1u);
        setReturnU32(ctx, 0u);
        ctx->pc = getRegU32(ctx, 31);
    }

    void hook_eofread(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime * /*runtime*/)
    {
        setReturnU32(ctx, 0u);
        ctx->pc = getRegU32(ctx, 31);
    }

    void hook_FMV_Skip(uint8_t *rdram, R5900Context *ctx, PS2Runtime * /*runtime*/)
    {
        const uint32_t pathPtr = getRegU32(ctx, 4);
        const std::string fmv = pathPtr ? readGuestCString(rdram, pathPtr) : "";
        std::fprintf(stderr, "[cith] Skipping FMV(%s)\n", fmv.c_str());
        std::fflush(stderr);
        setReturnU32(ctx, 0u);
        ctx->pc = getRegU32(ctx, 31);
    }

    void hook_FMV_AspectWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool isQuitEntry = (kVa_FMV_PlayFullScreenQuit != 0u && ctx->pc == kVa_FMV_PlayFullScreenQuit);
        const bool isPlayEntry = (kVa_FMV_PlayFullScreen != 0u && ctx->pc == kVa_FMV_PlayFullScreen);
        if (isQuitEntry || isPlayEntry)
        {
            g_fmvFrames.push_back(HookFmvFrame{getRegU32(ctx, 31), isQuitEntry});
            cith::bridge().inFmv.store(true, std::memory_order_relaxed);
        }
        const bool isQuit = !g_fmvFrames.empty() ? g_fmvFrames.back().isQuit : false;
        auto orig = isQuit ? g_orig_FMV_PlayFullScreenQuit : g_orig_FMV_PlayFullScreen;
        if (orig)
            orig(rdram, ctx, runtime);
        if (!g_fmvFrames.empty() && ctx->pc == g_fmvFrames.back().savedRa)
        {
            g_fmvFrames.pop_back();
            cith::bridge().inFmv.store(false, std::memory_order_relaxed);
        }
    }

    // FMV_PlayExclusive(path, skipMask, minFrames): stock ignores the skip button (Cross = Space)
    // until minFrames have played (30/60 frames for the intro, 120 for story movies). Xbox
    // skips on the first press, so drop the lock and keep the skip mask (-1 = unskippable).
    //
    // Every movie plays through here. The disc's movies are 25 FPS and the player is paced for PAL
    // fields (two 50 Hz vblanks per picture); on the runtime's 60 Hz vblank they ran at ~20 FPS, so the
    // movie runs on the disc's field rate. The runtime's picture clock follows the vblank period.
    //
    // The movie blocks on sceGsSyncV every picture, so the function returns to the scheduler and resumes
    // mid-body through this hook many times. The return address must outlive the entry call: with a local
    // the 60 Hz restore never ran and the whole game stayed on 50 Hz vblanks after the first intro movie.
    // Test aid: CITH_PS2_FMV_TEST=[<file>][,<subtitle start field>,<subtitle string id>] gives the first movie
    // that subtitle (both paths) and, natively, plays <file> instead, e.g. P_END_UK.PSS,0x208,0xAD as the hub does.
    const std::string &fmvTestSpec()
    {
        static const std::string spec = [] {
            const char *v = std::getenv("CITH_PS2_FMV_TEST");
            return std::string(v ? v : "");
        }();
        return spec;
    }

    void applyFmvTestSubtitle(uint8_t *rdram)
    {
        static bool s_done = false;
        const std::string &spec = fmvTestSpec();
        const size_t c1 = spec.find(',');
        if (s_done || c1 == std::string::npos || kVa_FMV_SUBTITLE_Startframe == 0u || kVa_FMV_SUBTITLE_IDS == 0u)
            return;
        s_done = true;
        const size_t c2 = spec.find(',', c1 + 1u);
        wr32(rdram, kVa_FMV_SUBTITLE_Startframe,
             static_cast<uint32_t>(std::strtoul(spec.substr(c1 + 1u, c2 - c1 - 1u).c_str(), nullptr, 0)));
        if (c2 != std::string::npos)
            wr32(rdram, kVa_FMV_SUBTITLE_IDS, static_cast<uint32_t>(std::strtoul(spec.substr(c2 + 1u).c_str(), nullptr, 0)));
    }

    void hook_FMV_PlayExclusive(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static uint32_t s_returnRa = 0u;
        if (ctx->pc == kVa_FMV_PlayExclusive)
        {
            if (getRegU32(ctx, 5) != 0xFFFFFFFFu)
                ctx->r[6] = _mm_set_epi64x(0, 0);
            s_returnRa = getRegU32(ctx, 31);
            if (kPalVideo)
                ps2_set_vblank_period_us(20000u);
            g_fmvInExclusive = true;
            applyFmvTestSubtitle(rdram);
        }
        if (g_orig_FMV_PlayExclusive)
            g_orig_FMV_PlayExclusive(rdram, ctx, runtime);
        if (s_returnRa != 0u && ctx->pc == s_returnRa)
        {
            s_returnRa = 0u;
            ps2_set_vblank_period_us(0u);
            g_fmvInExclusive = false;
            if (g_fmvNative)
            {
                cith::fmv::close();
                g_fmvNative = false;
            }
        }
    }

    // ---- Native movie playback (CITH_PS2_FMV_EMULATED=1 keeps the stock path) ----
    // FMV_PlayExclusive keeps running as stock: its loop waits for the vblank, swaps the display
    // buffers, draws the subtitles, polls the pad (skip) and calls FMV_Shutdown/FMV_ClearSubtitles at
    // the end. Only the movie itself moves to the host: FMV_Play opens the native player instead of
    // the CD stream, FMV_Render draws the picture due at the player's audio clock into the draw buffer,
    // and sceMpegIsEnd/fmv_playpss_close stand in for the emulated decoder they would ask.

    // "cdrom0:\PAL\P_VUG.PSS;1" -> <disc folder>/PAL/P_VUG.PSS, matching names case-insensitively.
    std::filesystem::path resolveDiscFile(const std::string &guestPath)
    {
        std::string rel = guestPath;
        if (const size_t colon = rel.find(':'); colon != std::string::npos)
            rel = rel.substr(colon + 1u);
        if (const size_t semi = rel.find(';'); semi != std::string::npos)
            rel.resize(semi);
        std::replace(rel.begin(), rel.end(), '\\', '/');
        const auto &io = PS2Runtime::getIoPaths();
        std::filesystem::path cur = !io.cdRoot.empty() ? io.cdRoot : io.elfDirectory;
        std::error_code ec;
        size_t pos = 0u;
        while (pos <= rel.size())
        {
            const size_t next = std::min(rel.find('/', pos), rel.size());
            const std::string part = rel.substr(pos, next - pos);
            pos = next + 1u;
            if (part.empty() || part == ".")
                continue;
            if (part == "..")
                return {};
            if (std::filesystem::exists(cur / part, ec))
            {
                cur /= part;
                continue;
            }
            const std::string want = toUpperAscii(part);
            bool found = false;
            for (const auto &entry : std::filesystem::directory_iterator(cur, ec))
            {
                if (toUpperAscii(entry.path().filename().string()) == want)
                {
                    cur = entry.path();
                    found = true;
                    break;
                }
            }
            if (!found)
                return {};
        }
        return std::filesystem::is_regular_file(cur, ec) ? cur : std::filesystem::path{};
    }

    void hook_FMV_Play(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_FMV_Play && g_fmvInExclusive && kVa_FMV_State != 0u && cith::fmv::nativeEnabled())
        {
            std::string path = readGuestCString(rdram, getRegU32(ctx, 4), 128u);
            // Test aid (see fmvTestSpec): play another disc movie in place of the first one.
            static bool s_testFileDone = false;
            if (const std::string file = fmvTestSpec().substr(0, fmvTestSpec().find(',')); !file.empty() && !s_testFileDone)
            {
                s_testFileDone = true;
                path = "cdrom0:\\PAL\\" + file;
            }
            // Stock replaces "##" with the two-letter code of the current language.
            if (const size_t hash = path.find('#'); hash != std::string::npos && kVa_LANGUAGE_Current != 0u)
            {
                path[hash] = static_cast<char>(rdram[kVa_LANGUAGE_Current & PS2_RAM_MASK]);
                if (hash + 1u < path.size())
                    path[hash + 1u] = static_cast<char>(rdram[(kVa_LANGUAGE_Current + 1u) & PS2_RAM_MASK]);
            }
            const std::filesystem::path file = resolveDiscFile(path);
            if (!file.empty() && cith::fmv::open(file))
            {
                // Guest state as FMV_Play leaves it after a successful open: playing (4), frame 0,
                // no CD stream and no IOP audio decoder to tear down later.
                const uint32_t st = kVa_FMV_State;
                wr32(rdram, st + 0x2Cu, rd32(rdram, st + 0x28u));
                wr32(rdram, st + 0x30u, 4u);
                wr32(rdram, st + 0x34u, 0u);
                wr32(rdram, st + 0x38u, 0u);
                wr32(rdram, st + 0x3Cu, 0u);
                wr32(rdram, st + 0x40u, 0u);
                wr32(rdram, st + 0x48u, 1u);
                wr32(rdram, st + 0x4Cu, 0u);
                wr32(rdram, st + 0x14Cu, 0u);
                g_fmvNative = true;
                g_fmvUploadedSerial = 0u;
                setReturnU32(ctx, 1u);
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            std::fprintf(stderr, "[cith-fmv] %s: not playable natively, using the emulated player\n", path.c_str());
            std::fflush(stderr);
        }
        if (g_orig_FMV_Play)
            g_orig_FMV_Play(rdram, ctx, runtime);
    }

    void renderNativeFmv(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t st = kVa_FMV_State;
        if (rd32(rdram, st + 0x30u) != 4u || rd32(rdram, st + 0x34u) != 0u)
            return;
        cith::fmv::Picture pic;
        const cith::fmv::Status status = cith::fmv::update(pic);
        // The stock counter advances once per FMV_Render call, i.e. per vblank; subtitles start on it.
        const double fieldRate = kPalVideo ? 50.0 : 60.0;
        wr32(rdram, st + 0x14Cu, 1u + static_cast<uint32_t>(std::max(0.0, status.clockSeconds) * fieldRate));
        if (status.hasPicture && runtime)
        {
            // Draw buffer as the stock blit gets it: GetDisplayAddress(&shown, &draw).
            const uint32_t out = (getRegU32(ctx, 29) - 0x40u) & ~0xFu;
            callGuest4(*runtime, kVa_GetDisplayAddress, out, out + 4u);
            const uint32_t drawAddr = rd32(rdram, out + 4u);
            int x = static_cast<int32_t>(rd32(rdram, st + 0x00u));
            int y = static_cast<int32_t>(rd32(rdram, st + 0x04u));
            if (x == -1)
                x = 320 - pic.width / 2;
            if (y == -1)
                y = 240 - pic.height / 2;
            CithPs2MovieFrame frame;
            frame.fbp = drawAddr >> 11u; // word address -> 2048-word framebuffer page
            frame.x = x;
            frame.y = y;
            frame.width = pic.width;
            frame.height = pic.height;
            frame.planeY = pic.y;
            frame.planeU = pic.u;
            frame.planeV = pic.v;
            frame.upload = pic.serial != g_fmvUploadedSerial;
            cithGlGsDrawMovieFrame(frame);
            g_fmvUploadedSerial = pic.serial;
        }
        if (runtime && kVa_FMV_SUBTITLE_IDS != 0u && std::getenv("CITH_FMV_TRACE"))
        {
            static uint32_t s_lastLog = 0u;
            const uint32_t frameNo = rd32(rdram, st + 0x14Cu);
            const uint32_t ids = rd32(rdram, kVa_FMV_SUBTITLE_IDS);
            if (ids != 0u && frameNo / 100u != s_lastLog)
            {
                s_lastLog = frameNo / 100u;
                const uint32_t str = callGuest4(*runtime, kVa_LSTRINGS_GetStringWithDefine, ids);
                std::fprintf(stderr, "[cith-fmv-trace] subtitle frame=%u start=%u id=0x%X text=\"%s\"\n", frameNo,
                             rd32(rdram, kVa_FMV_SUBTITLE_Startframe), ids,
                             str ? readGuestCString(rdram, str, 96u).c_str() : "(null)");
            }
        }
        if (status.ended)
        {
            wr32(rdram, st + 0x48u, 0u);
            wr32(rdram, st + 0x30u, 5u);
        }
    }

    void hook_FMV_Render(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_fmvNative && ctx->pc == kVa_FMV_Render)
        {
            renderNativeFmv(rdram, ctx, runtime);
            setReturnU32(ctx, 1u);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_FMV_Render)
            g_orig_FMV_Render(rdram, ctx, runtime);
    }

    void hook_sceMpegIsEnd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_fmvNative && ctx->pc == kVa_sceMpegIsEnd)
        {
            // The emulated decoder never saw this movie; the end comes from FMV_Render (state 5).
            setReturnU32(ctx, 0u);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_sceMpegIsEnd)
            g_orig_sceMpegIsEnd(rdram, ctx, runtime);
    }

    void hook_fmv_playpss_close(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_fmvNative && ctx->pc == kVa_fmv_playpss_close)
        {
            // Stops the sound at once on a skip; FMV_Shutdown then runs as stock (SPU2 volumes, CD music).
            cith::fmv::close();
            wr32(rdram, kVa_FMV_State + 0x154u, 0u);
            wr32(rdram, kVa_FMV_State + 0x40u, 0u);
            setReturnU32(ctx, 1u);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_fmv_playpss_close)
            g_orig_fmv_playpss_close(rdram, ctx, runtime);
    }

    // ---- Guest pause overlay (Xbox pal-session.c: REQUEST_OVERLAY + CITH_WorldStep) ----
    // main() starts the white fade and the audio fade on the first pause frame, then enters the blocking
    // LVLLOAD_PauseMenuScreen once the fade completes. A guest skips both, so the fade never completes.
    bool skipMainPauseFade(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t entry)
    {
        if (ctx->pc != entry || !runtime)
            return false;
        const uint32_t savedRa = getRegU32(ctx, 31);
        if (!callerIs(runtime, savedRa, kVa_main) || !cith::stockSyncGuestPauseOverlay(rdram))
            return false;
        ctx->pc = savedRa;
        return true;
    }

    void hook_EFFECTS_StartFadeToWhite(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (skipMainPauseFade(rdram, ctx, runtime, kVa_EFFECTS_StartFadeToWhite))
            return;
        if (g_orig_EFFECTS_StartFadeToWhite)
            g_orig_EFFECTS_StartFadeToWhite(rdram, ctx, runtime);
    }

    void hook_AUDIO_FadeDown(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (skipMainPauseFade(rdram, ctx, runtime, kVa_AUDIO_FadeDown))
            return;
        if (g_orig_AUDIO_FadeDown)
            g_orig_AUDIO_FadeDown(rdram, ctx, runtime);
    }

    // The pause screen loop stopped the audio before; an overlay pause never did, so nothing to resume.
    void hook_AUDIO_ResumeAfterPauseMenu(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_AUDIO_ResumeAfterPauseMenu &&
            callerIs(runtime, getRegU32(ctx, 31), kVa_GAMESTATE_PauseExit) && cith::stockSyncTakeOverlayPauseExit())
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_AUDIO_ResumeAfterPauseMenu)
            g_orig_AUDIO_ResumeAfterPauseMenu(rdram, ctx, runtime);
    }

    // Stock skips MENU_Update in the pause row (the pause screen loop runs it); the overlay runs it here.
    void hook_UPDATE_MenuUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_UPDATE_MenuUpdate && runtime && kVa_MENU_Update != 0u &&
            cith::stockSyncGuestPauseOverlay(rdram))
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            callGuest4(*runtime, kVa_MENU_Update, 0u);
            ctx->pc = savedRa;
            return;
        }
        if (g_orig_UPDATE_MenuUpdate)
            g_orig_UPDATE_MenuUpdate(rdram, ctx, runtime);
    }

    inline bool shouldForceLangSel()
    {
        // The fixed hub measuring point (CITH_PS2_BENCH_HUB) takes no input at all: saved language.
        return (std::getenv("CITH_FORCE_LANGSEL") != nullptr) ||
               (std::getenv("CITH_PS2_AUTOTEST_DIR") != nullptr &&
                std::getenv("CITH_PS2_E2E") == nullptr &&
                std::getenv("CITH_PS2_BENCH_HUB") == nullptr);
    }

    inline void persistGuestSelectedLanguage(uint8_t *rdram)
    {
        if (!rdram || kVa_LANGSEL_uLanguage == 0u)
            return;
        if (!kPalVideo)
        {
            cith::bridge().activeLanguageGameIndex.store(0, std::memory_order_relaxed);
            return;
        }
        const uint16_t chosen = rd16(rdram, kVa_LANGSEL_uLanguage);
        const char *code = cith::languageCodeFromGameIndex(static_cast<int>(chosen));
        cith::bridge().activeLanguageGameIndex.store(static_cast<int>(chosen), std::memory_order_relaxed);
        if (!shouldForceLangSel())
        {
            cith::settings().language = code;
            cith::saveSettings();
            std::fprintf(stderr, "[cith] Saved language '%s' (index=%u)\n", code, chosen);
            std::fflush(stderr);
        }
    }

    void hook_LANGSEL_SelectLanguage(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool forceLangSel = shouldForceLangSel();
        if (ctx->pc == kVa_LANGSEL_SelectLanguage)
        {
            if (!kPalVideo)
            {
                cith::bridge().activeLanguageGameIndex.store(0, std::memory_order_relaxed);
                g_langselFrames.push_back(getRegU32(ctx, 31));
            }
            else if (!forceLangSel && cith::settings().hasSavedLanguage() && runtime)
            {
                const int idx = cith::gameLanguageIndexFromCode(cith::settings().language.c_str());
                if (idx >= 0)
                {
                    if (kVa_LANGSEL_uLanguage != 0u)
                        wr16(rdram, kVa_LANGSEL_uLanguage, static_cast<uint16_t>(idx));
                    if (kVa_LSTRINGS_uNumberOfTextBlocks != 0u)
                        wr32(rdram, kVa_LSTRINGS_uNumberOfTextBlocks, 0u);
                    callGuest4(*runtime, kVa_LANGUAGE_Set, static_cast<uint32_t>(idx),
                               writeGuestProductCode(rdram), 0u, 0u);
                    callGuest4(*runtime, kVa_AUDIO_LanguageInit, 0u, 0u, 0u, 0u);
                    cith::bridge().activeLanguageGameIndex.store(idx, std::memory_order_relaxed);
                    std::fprintf(stderr, "[cith] Applied saved language '%s' (index=%d), skipping startup selector\n",
                                 cith::settings().language.c_str(), idx);
                    std::fflush(stderr);
                    ctx->pc = getRegU32(ctx, 31);
                    return;
                }
            }
            g_langselFrames.push_back(getRegU32(ctx, 31));
        }

        if (g_orig_LANGSEL_SelectLanguage)
            g_orig_LANGSEL_SelectLanguage(rdram, ctx, runtime);

        if (!g_langselFrames.empty() && ctx->pc == g_langselFrames.back())
        {
            g_langselFrames.pop_back();
            persistGuestSelectedLanguage(rdram);
        }
    }

    void hook_LANGSEL_Exit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LANGSEL_Exit)
            persistGuestSelectedLanguage(rdram);
        if (g_orig_LANGSEL_Exit)
            g_orig_LANGSEL_Exit(rdram, ctx, runtime);
    }

    void syncUiContextFlags(uint8_t *rdram)
    {
        const uint32_t curLvl = (kVa_MAIN_uCurLevel != 0u) ? rd32(rdram, kVa_MAIN_uCurLevel) : 0u;
        if (curLvl == 0u)
        {
            if (kVa_DO_DEMO != 0u)
                wr32(rdram, kVa_DO_DEMO, 0u);
            if (kVa_PADCAPTURE_uStatus != 0u)
                wr32(rdram, kVa_PADCAPTURE_uStatus + 4u, 0u);
        }
        if (curLvl >= 1u)
            cith::bridge().inFrontend.store(false, std::memory_order_relaxed);

        uint32_t curGameState = 0xFFFFFFFFu;
        if (kVa_GAMESTATE_pFSM != 0u)
        {
            const uint32_t fsmVa = rd32(rdram, kVa_GAMESTATE_pFSM);
            if (fsmVa >= 0x00100000u && fsmVa + 0x10u <= PS2_RAM_SIZE)
            {
                const uint32_t count = rd32(rdram, fsmVa + 0x04u);
                const uint32_t cur = rd32(rdram, fsmVa + 0x0Cu);
                if (cur < count)
                    curGameState = cur;
            }
        }

        const uint32_t activeMenuVa = (kVa_MENU_pActiveMenu != 0u) ? rd32(rdram, kVa_MENU_pActiveMenu) : 0u;
        const bool menuOpen = (activeMenuVa >= 0x00100000u && activeMenuVa < PS2_RAM_SIZE);

        const bool inSaveGameState = (curGameState == 7u);
        const uint32_t sgState = (kVa_SAVEGAME_CurrentState != 0u) ? rd32(rdram, kVa_SAVEGAME_CurrentState) : 0u;
        const uint64_t sgSeq = g_saveUpdateFrameSeq.load(std::memory_order_relaxed);
        const uint64_t padSeq = cith::bridge().guestPadPollSeq.load(std::memory_order_relaxed);
        const bool saveActiveNow = (sgSeq != 0u && sgSeq + 2u >= padSeq);
        const bool saveOpen = inSaveGameState || (saveActiveNow && sgState < 20u);

        const uint32_t activeMenuState = (menuOpen && activeMenuVa + 0x20u <= PS2_RAM_SIZE)
                                             ? rd32(rdram, activeMenuVa + 0x14u)
                                             : 0u;
        if (!menuOpen || (activeMenuState != 1u && activeMenuState != 2u))
        {
            cith::NativeMouseInput m{};
            {
                std::lock_guard<std::mutex> lock(cith::bridge().uiMutex);
                m = cith::bridge().mouse;
            }
            cith_menu_core_sync_mouse_gens(&g_menuCore, m.leftClickGen, m.rightClickGen);
        }
        if (!menuOpen && !saveOpen)
        {
            g_saveUpdateFrameSeq.store(0u, std::memory_order_relaxed);
            g_saveUi.gensSynced = false;
            if (g_pauseOwnsProfileEditor)
                cancelPauseProfileEditor();
        }

        const uint32_t pauseRootVa = (g_pmRootMenuVa != 0u)
            ? g_pmRootMenuVa
            : ((kVa_PAUSEMENU_Menus != 0u) ? rd32(rdram, kVa_PAUSEMENU_Menus) : 0u);
        const bool pauseRoot = menuOpen && !saveOpen && (pauseRootVa != 0u && activeMenuVa == pauseRootVa);
        const bool dlgOpen = (kVa_COMMS_Hud != 0u && rd32(rdram, kVa_COMMS_Hud) != 0u);
        bool houseConfirm = false;
        if (curLvl == 1u && kVa_HUB_State != 0u)
        {
            const uint32_t hubState = rd32(rdram, kVa_HUB_State);
            houseConfirm = (hubState == CITH_HOUSE_STATE_OPENING_CONFIRM ||
                            hubState == CITH_HOUSE_STATE_CONFIRM_PORTAL);
        }

        cith::bridge().menuActive.store(menuOpen, std::memory_order_relaxed);
        cith::bridge().pauseRootActive.store(pauseRoot, std::memory_order_relaxed);
        cith::bridge().saveScreenActive.store(saveOpen, std::memory_order_relaxed);
        cith::bridge().dialogueActive.store(dlgOpen, std::memory_order_relaxed);
        cith::bridge().houseConfirmActive.store(houseConfirm, std::memory_order_relaxed);
    }

    // Hang report: the game polls the pad every frame. When that stops for a long time while the process
    // keeps running (frozen picture, looping sound), the log names where the game thread is.
    std::atomic<R5900Context *> g_padCtx{nullptr};
    std::atomic<uint8_t *> g_padRdram{nullptr};
    std::atomic<bool> g_stopDebugThreads{false};
    std::mutex g_debugThreadMutex;
    std::thread g_hangWatchThread;
    std::thread g_hitchProfThread;

    void runHangWatch()
    {
        using namespace std::chrono;
        uint32_t lastSeq = 0u;
        auto lastChange = steady_clock::now();
        bool reported = false;
        while (!g_stopDebugThreads.load(std::memory_order_acquire))
        {
            std::this_thread::sleep_for(milliseconds(100));
            if (g_stopDebugThreads.load(std::memory_order_acquire))
                break;
            const uint32_t seq = cith::bridge().guestPadPollSeq.load(std::memory_order_relaxed);
            const auto now = steady_clock::now();
            if (seq != lastSeq)
            {
                if (reported)
                    std::fprintf(stderr, "[cith] game thread resumed after %lld ms\n",
                                 static_cast<long long>(duration_cast<milliseconds>(now - lastChange).count()));
                lastSeq = seq;
                lastChange = now;
                reported = false;
                continue;
            }
            R5900Context *ctx = g_padCtx.load(std::memory_order_acquire);
            uint8_t *rdram = g_padRdram.load(std::memory_order_acquire);
            if (reported || seq == 0u || !ctx || !rdram || now - lastChange < seconds(8))
                continue;
            reported = true;
            // Racy reads on purpose: this only describes a thread that has stopped making progress.
            uint32_t pcs[8]{}, ras[8]{};
            for (int i = 0; i < 8 && !g_stopDebugThreads.load(std::memory_order_acquire); ++i)
            {
                pcs[i] = ctx->pc;
                ras[i] = getRegU32(ctx, 31);
                std::this_thread::sleep_for(milliseconds(20));
            }
            if (g_stopDebugThreads.load(std::memory_order_acquire))
                break;
            const uint32_t lvl = kVa_MAIN_uCurLevel ? rd32(rdram, kVa_MAIN_uCurLevel) : 0u;
            const uint32_t room = kVa_LEVEL_nActiveSection ? rd32(rdram, kVa_LEVEL_nActiveSection) : 0u;
            std::fprintf(stderr, "[cith] game thread stalled 8 s (level=%u room=%u):", lvl, room);
            for (int i = 0; i < 8; ++i)
                std::fprintf(stderr, " pc=%08x/ra=%08x", pcs[i], ras[i]);
            std::fprintf(stderr, "\n");
        }
    }

    // Debug: CITH_PS2_HITCH_PROFILE=1 samples the game thread's current guest function every millisecond. When a
    // game frame (pad poll to pad poll) takes longer than 60 ms, it logs where the samples of that frame fell:
    // [cith-hitch-prof] t=<ms> frame=<ms> level room  pc:ra×count ...
    void runHitchProfiler()
    {
        using namespace std::chrono;
        std::unordered_map<uint64_t, unsigned> hist;
        uint32_t lastSeq = 0u;
        auto frameStart = steady_clock::now();
        while (!g_stopDebugThreads.load(std::memory_order_acquire))
        {
            std::this_thread::sleep_for(microseconds(1000));
            if (g_stopDebugThreads.load(std::memory_order_acquire))
                break;
            R5900Context *ctx = g_padCtx.load(std::memory_order_acquire);
            uint8_t *rdram = g_padRdram.load(std::memory_order_acquire);
            if (!ctx || !rdram)
                continue;
            const uint32_t seq = cith::bridge().guestPadPollSeq.load(std::memory_order_relaxed);
            const auto now = steady_clock::now();
            if (seq != lastSeq)
            {
                const long long frameMs = duration_cast<milliseconds>(now - frameStart).count();
                if (lastSeq != 0u && frameMs > 60 && frameMs < 5000)
                {
                    std::vector<std::pair<unsigned, uint64_t>> top;
                    for (const auto &kv : hist)
                        top.push_back({kv.second, kv.first});
                    std::sort(top.begin(), top.end(), std::greater<>());
                    const uint32_t lvl = kVa_MAIN_uCurLevel ? rd32(rdram, kVa_MAIN_uCurLevel) : 0u;
                    const uint32_t room = kVa_LEVEL_nActiveSection ? rd32(rdram, kVa_LEVEL_nActiveSection) : 0u;
                    std::fprintf(stderr, "[cith-hitch-prof] t=%lld frame=%lldms level=%u room=%u",
                                 static_cast<long long>(duration_cast<milliseconds>(now.time_since_epoch()).count()),
                                 frameMs, lvl, room);
                    for (size_t i = 0u; i < top.size() && i < 8u; ++i)
                        std::fprintf(stderr, " %08x:%08x*%u", static_cast<uint32_t>(top[i].second >> 32),
                                     static_cast<uint32_t>(top[i].second), top[i].first);
                    std::fprintf(stderr, "\n");
                }
                hist.clear();
                lastSeq = seq;
                frameStart = now;
            }
            // Racy reads on purpose: a sample only needs to be roughly right.
            const uint64_t key = (static_cast<uint64_t>(ctx->pc) << 32) | getRegU32(ctx, 31);
            ++hist[key];
        }
    }

    void hook_PAD_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PAD_Update)
        {
            if (g_padCtx.load(std::memory_order_relaxed) != ctx)
            {
                g_padRdram.store(rdram, std::memory_order_release);
                g_padCtx.store(ctx, std::memory_order_release);
                static std::once_flag watchStarted;
                std::call_once(watchStarted, [] {
                    std::lock_guard<std::mutex> lock(g_debugThreadMutex);
                    if (g_stopDebugThreads.load(std::memory_order_acquire))
                        return;
                    if (const char *hw = std::getenv("CITH_PS2_HANG_WATCH"); hw && hw[0] != '\0' && std::strcmp(hw, "0") != 0)
                        g_hangWatchThread = std::thread(runHangWatch);
                    if (const char *hp = std::getenv("CITH_PS2_HITCH_PROFILE"); hp && hp[0] != '\0' && std::strcmp(hp, "0") != 0)
                        g_hitchProfThread = std::thread(runHitchProfiler);
                });
            }
            if (g_savedAutoSaveSuppressFlag && kVa_SAVEGAME_bAlwaysShowCompletionCutscene != 0u)
            {
                wr32(rdram, kVa_SAVEGAME_bAlwaysShowCompletionCutscene, g_savedAutoSaveSuppressVal);
                g_savedAutoSaveSuppressFlag = false;
            }
            cith::bridge().guestPadPollSeq.fetch_add(1u, std::memory_order_relaxed);
            syncUiContextFlags(rdram);
            g_padFrames.push_back(getRegU32(ctx, 31));
        }
        if (g_orig_PAD_Update)
            g_orig_PAD_Update(rdram, ctx, runtime);
        if (!g_padFrames.empty() && ctx->pc == g_padFrames.back())
        {
            g_padFrames.pop_back();
            if (kVa_PAD_Data != 0u)
            {
                const uint32_t activeMenuVa = (kVa_MENU_pActiveMenu != 0u) ? rd32(rdram, kVa_MENU_pActiveMenu) : 0u;
                const bool menuOpen = (activeMenuVa >= 0x00100000u && activeMenuVa + 0x20u <= PS2_RAM_SIZE);
                const uint32_t activeMenuState = menuOpen ? rd32(rdram, activeMenuVa + 0x14u) : 0u;
                const bool saveOpen = cith::bridge().saveScreenActive.load(std::memory_order_relaxed);
                const bool inFrontend = cith::bridge().inFrontend.load(std::memory_order_relaxed);
                const bool houseConfirm = cith::bridge().houseConfirmActive.load(std::memory_order_relaxed);

                const uint32_t escGen = cith::bridge().escapePressGen.load(std::memory_order_acquire);
                if (escGen != g_lastHandledEscapeGen)
                {
                    g_lastHandledEscapeGen = escGen;
                    // Ignore Escape mid-menu-transition; inject exact 1-frame rising edge in steady states.
                    if (!menuOpen || saveOpen || activeMenuState == 1u || activeMenuState == 2u)
                    {
                        const uint32_t padBit = (inFrontend || menuOpen || saveOpen || houseConfirm) ? 0x0010u : 0x0800u;
                        wr32(rdram, kVa_PAD_Data + 0x90u, rd32(rdram, kVa_PAD_Data + 0x90u) | padBit);
                        if (kVa_PAD_LastData != 0u)
                            wr32(rdram, kVa_PAD_LastData + 0x90u, rd32(rdram, kVa_PAD_LastData + 0x90u) & ~padBit);
                    }
                }

                // Prevent held movement/arrow keys from moving cursor on menu open transition frame (state == 0).
                if (menuOpen && !saveOpen && activeMenuState == 0u)
                {
                    wr32(rdram, kVa_PAD_Data + 0x90u, rd32(rdram, kVa_PAD_Data + 0x90u) & ~0xF000u);
                    rdram[(kVa_PAD_Data + 0x9Au) & PS2_RAM_MASK] = 0x80u;
                    rdram[(kVa_PAD_Data + 0x9Bu) & PS2_RAM_MASK] = 0x80u;
                }
            }
        }
    }

    void hook_MTRX_C_MakeFrustum(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_MTRX_C_MakeFrustum && cith::settings().widescreen16x9)
        {
            const uint32_t outMat = getRegU32(ctx, 4);
            if (outMat == kVa_mMatrixViewToScreen ||
                outMat == kVa_mMatrixViewToInnerClip ||
                outMat == kVa_CAMERA_mClipMatrix)
            {
                constexpr float kWideAspectScale = 4.0f / 3.0f;
                ctx->f[12] *= kWideAspectScale;
                ctx->f[13] *= kWideAspectScale;
            }
        }
        if (g_orig_MTRX_C_MakeFrustum)
            g_orig_MTRX_C_MakeFrustum(rdram, ctx, runtime);
    }

    void hook_TIMER_clock(uint8_t * /*rdram*/, R5900Context *ctx, PS2Runtime *runtime)
    {
        // CITH_PS2_DETERMINISTIC=1 (tests only): the game clock follows the guest's own EE cycle count
        // (294.912 MHz / 512 = 576 kHz) instead of host time, so two runs see the same frame times and
        // their GL-op hashes can be compared frame by frame. Slower hosts then run in slow motion.
        static const bool s_deterministic = [] {
            const char *v = std::getenv("CITH_PS2_DETERMINISTIC");
            return v && v[0] == '1';
        }();
        if (s_deterministic && runtime)
        {
            const uint64_t ticks = 1000ull + runtime->eeScheduler().guestCycle() / 512ull;
            ctx->r[2] = _mm_set_epi64x(0, static_cast<int64_t>(ticks));
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (!g_timerClockInit)
        {
            g_timerClockInit = true;
            g_timerClockOrigin = now;
            g_timerClockLastTicks = 1000ull;
        }
        const int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - g_timerClockOrigin).count();
        const uint64_t uns = (ns > 0) ? static_cast<uint64_t>(ns) : 0ull;
        const uint64_t sec = uns / 1000000000ull;
        const uint64_t rem = uns % 1000000000ull;
        uint64_t ticks = 1000ull + sec * 576000ull + (rem * 576ull) / 1000000ull;
        if (ticks < g_timerClockLastTicks)
            ticks = g_timerClockLastTicks;
        g_timerClockLastTicks = ticks;
        ctx->r[2] = _mm_set_epi64x(0, static_cast<int64_t>(ticks));
        ctx->pc = getRegU32(ctx, 31);
    }

    void hook_HUD_SetupAnimRenderState(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_HUD_SetupAnimRenderState)
        {
            HookHudFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            fr.wantWide = isWidescreenActive();
            if (fr.wantWide)
            {
                const uint32_t hudObjVa = getRegU32(ctx, 4);
                if (hudObjVa >= 0x00100000u && hudObjVa < PS2_RAM_SIZE - 0x48u)
                {
                    CithPs2TwoDPlacement pl = hudItemPlacement(rdram, hudObjVa);
                    if (!g_galleryRenderFrames.empty())
                        pl = CithPs2TwoDPlacement::Centre;
                    std::memcpy(&fr.savedOrigX, rdram + ((hudObjVa + 0x08u) & PS2_RAM_MASK), 4);
                    const float mappedX = mapHudX(fr.savedOrigX, pl);
                    std::memcpy(rdram + ((hudObjVa + 0x08u) & PS2_RAM_MASK), &mappedX, 4);
                    fr.patchedObjVa = hudObjVa;
                    fr.patchedY = raiseLevelCollectible(rdram, hudObjVa, fr.savedOrigY);
                }
                g_inHudAnimSetup = true;
            }
            g_hudSetupFrames.push_back(fr);
        }
        if (g_orig_HUD_SetupAnimRenderState)
            g_orig_HUD_SetupAnimRenderState(rdram, ctx, runtime);
        if (!g_hudSetupFrames.empty() && ctx->pc == g_hudSetupFrames.back().savedRa)
        {
            const HookHudFrame fr = g_hudSetupFrames.back();
            g_hudSetupFrames.pop_back();
            if (fr.wantWide)
            {
                g_inHudAnimSetup = false;
                if (fr.patchedObjVa != 0u)
                {
                    std::memcpy(rdram + ((fr.patchedObjVa + 0x08u) & PS2_RAM_MASK), &fr.savedOrigX, 4);
                    restoreLevelCollectible(rdram, fr.patchedObjVa, fr.patchedY, fr.savedOrigY);
                }
            }
        }
    }

    void hook_HUD_RenderSprite(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_HUD_RenderSprite)
        {
            HookTwoDPlacementFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            fr.prevPlacement = cithGlGsGetTwoDPlacement();
            if (isWidescreenActive())
            {
                const uint32_t hudObjVa = getRegU32(ctx, 4);
                if (!g_commsFrames.empty())
                {
                    // COMMS_Render's only sprite is the speaker portrait. Don't toggle TwoDPlacement to Left
                    // (SPDMA flushes after HUD_RenderSprite returns, so COMMS_Render's Centre placement wins).
                    // Shift pos.x in RAM so Centre(x - 320/3) == Left(x) with zero SPDMA race.
                    const uint32_t posVa = getRegU32(ctx, 5);
                    if (posVa >= 0x00100000u && posVa < PS2_RAM_SIZE - 8u)
                    {
                        float origX = 0.0f;
                        std::memcpy(&origX, rdram + (posVa & PS2_RAM_MASK), 4);
                        const float shiftedX = origX - (320.0f / 3.0f);
                        std::memcpy(rdram + (posVa & PS2_RAM_MASK), &shiftedX, 4);
                        fr.patchedPosVa = posVa;
                        fr.savedPosX = origX;
                    }
                    cithGlGsSetTwoDPlacement(CithPs2TwoDPlacement::Centre);
                }
                else
                {
                    CithPs2TwoDPlacement pl = hudItemPlacement(rdram, hudObjVa);
                    // House gallery: the clip icons go through HUD_SetupAnimRenderState (centred 4:3 x); the
                    // selection frame around the chosen clip is a sprite too large for the automatic squeeze,
                    // so it stayed at stretched 4:3 coordinates. Centre it the same way as the icons.
                    const uint32_t galleryRender = kVa_PAUSEMENU_pGalleryFnRender != 0u
                                                       ? rd32(rdram, kVa_PAUSEMENU_pGalleryFnRender) : 0u;
                    if (!g_galleryRenderFrames.empty() ||
                        (galleryRender != 0u && fr.savedRa >= galleryRender && fr.savedRa < galleryRender + 0x600u))
                        pl = CithPs2TwoDPlacement::Centre;
                    cithGlGsSetTwoDPlacement(pl);
                    if (hudObjVa >= 0x00100000u && hudObjVa < PS2_RAM_SIZE - 0x48u)
                    {
                        fr.patchedObjVa = hudObjVa;
                        fr.patchedY = raiseLevelCollectible(rdram, hudObjVa, fr.savedOrigY);
                    }
                }
            }
            g_hudSpriteFrames.push_back(fr);
        }
        if (g_orig_HUD_RenderSprite)
            g_orig_HUD_RenderSprite(rdram, ctx, runtime);
        if (!g_hudSpriteFrames.empty() && ctx->pc == g_hudSpriteFrames.back().savedRa)
        {
            const HookTwoDPlacementFrame fr = g_hudSpriteFrames.back();
            g_hudSpriteFrames.pop_back();
            if (fr.patchedPosVa != 0u)
                std::memcpy(rdram + (fr.patchedPosVa & PS2_RAM_MASK), &fr.savedPosX, 4);
            restoreLevelCollectible(rdram, fr.patchedObjVa, fr.patchedY, fr.savedOrigY);
            cithGlGsSetTwoDPlacement(fr.prevPlacement);
        }
    }

    void hook_HUD_RenderString(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_HUD_RenderString)
        {
            HookHudStringFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            fr.prevLabelPlacement = g_activeHudLabelPlacement;
            if (isWidescreenActive())
            {
                const uint32_t hudObjVa = getRegU32(ctx, 4);
                g_activeHudLabelPlacement = hudItemPlacement(rdram, hudObjVa);
                if (hudObjVa >= 0x00100000u && hudObjVa < PS2_RAM_SIZE - 0x48u)
                {
                    fr.patchedObjVa = hudObjVa;
                    fr.patchedY = raiseLevelCollectible(rdram, hudObjVa, fr.savedOrigY);
                }
            }
            g_hudStringFrames.push_back(fr);
        }
        if (g_orig_HUD_RenderString)
            g_orig_HUD_RenderString(rdram, ctx, runtime);
        if (!g_hudStringFrames.empty() && ctx->pc == g_hudStringFrames.back().savedRa)
        {
            const HookHudStringFrame fr = g_hudStringFrames.back();
            g_hudStringFrames.pop_back();
            restoreLevelCollectible(rdram, fr.patchedObjVa, fr.patchedY, fr.savedOrigY);
            g_activeHudLabelPlacement = fr.prevLabelPlacement;
        }
    }

    void hook_HUDPICKUP_RenderEmitter(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_HUDPICKUP_RenderEmitter)
        {
            HookTwoDPlacementFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            fr.prevPlacement = cithGlGsGetTwoDPlacement();
            if (isWidescreenActive())
                cithGlGsSetTwoDPlacement(CithPs2TwoDPlacement::Left);
            g_pickupBurstFrames.push_back(fr);
        }
        if (g_orig_HUDPICKUP_RenderEmitter)
            g_orig_HUDPICKUP_RenderEmitter(rdram, ctx, runtime);
        if (!g_pickupBurstFrames.empty() && ctx->pc == g_pickupBurstFrames.back().savedRa)
        {
            const HookTwoDPlacementFrame fr = g_pickupBurstFrames.back();
            g_pickupBurstFrames.pop_back();
            cithGlGsSetTwoDPlacement(fr.prevPlacement);
        }
    }

    void hook_BOSS_RenderBossHealth(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOSS_RenderBossHealth)
        {
            HookTwoDPlacementFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            fr.prevPlacement = cithGlGsGetTwoDPlacement();
            if (isWidescreenActive())
                cithGlGsSetTwoDPlacement(CithPs2TwoDPlacement::Right);
            g_bossHealthFrames.push_back(fr);
        }
        if (g_orig_BOSS_RenderBossHealth)
            g_orig_BOSS_RenderBossHealth(rdram, ctx, runtime);
        if (!g_bossHealthFrames.empty() && ctx->pc == g_bossHealthFrames.back().savedRa)
        {
            const HookTwoDPlacementFrame fr = g_bossHealthFrames.back();
            g_bossHealthFrames.pop_back();
            cithGlGsSetTwoDPlacement(fr.prevPlacement);
        }
    }

    void hook_COMMS_Render(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_COMMS_Render)
        {
            HookTwoDPlacementFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            fr.prevPlacement = g_forcedStringPlacement;
            if (isWidescreenActive())
            {
                cithGlGsSetTwoDPlacement(CithPs2TwoDPlacement::Centre);
                g_forcedStringPlacement = CithPs2TwoDPlacement::Centre;
            }
            g_commsFrames.push_back(fr);

            if (runtime)
            {
                static uint8_t *s_dlgRdram = nullptr;
                static PS2Runtime *s_dlgRt = nullptr;
                s_dlgRdram = rdram;
                s_dlgRt = runtime;
                auto drawStock = []() {
                    if (!s_dlgRdram || !s_dlgRt || !g_orig_COMMS_Render)
                        return;
                    GuestStackScope stack;
                    R5900Context sub{};
                    sub.r[28] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(g_guestGp)));
                    sub.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(stack.sp())));
                    sub.r[31] = _mm_set_epi64x(0, 0);
                    sub.pc = kVa_COMMS_Render;
                    g_orig_COMMS_Render(s_dlgRdram, &sub, s_dlgRt);
                };
                if (cith::stockSyncTryDrawRemoteDialogue(rdram, drawStock))
                {
                    g_commsFrames.pop_back();
                    g_forcedStringPlacement = fr.prevPlacement;
                    ctx->pc = fr.savedRa;
                    return;
                }
            }
        }
        if (g_orig_COMMS_Render)
            g_orig_COMMS_Render(rdram, ctx, runtime);
        if (!g_commsFrames.empty() && ctx->pc == g_commsFrames.back().savedRa)
        {
            const HookTwoDPlacementFrame fr = g_commsFrames.back();
            g_commsFrames.pop_back();
            g_forcedStringPlacement = fr.prevPlacement;
        }
    }

    void hook_VU1OBJECT_UploadProjectionMatrix(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_VU1OBJECT_UploadProjectionMatrix && g_inHudAnimSetup &&
            cith::settings().widescreen16x9)
        {
            const uint32_t viewScreenMatVa = getRegU32(ctx, 4);
            if (viewScreenMatVa >= 0x00010000u && viewScreenMatVa < PS2_RAM_SIZE - 0x40u)
            {
                float m00 = 0.0f;
                std::memcpy(&m00, rdram + (viewScreenMatVa & PS2_RAM_MASK), 4);
                m00 *= 0.75f;
                std::memcpy(rdram + (viewScreenMatVa & PS2_RAM_MASK), &m00, 4);
            }
        }
        if (g_orig_VU1OBJECT_UploadProjectionMatrix)
            g_orig_VU1OBJECT_UploadProjectionMatrix(rdram, ctx, runtime);
    }

    void hook_AUDIO_Initialise(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_AUDIO_Initialise)
            g_audioInitFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_AUDIO_Initialise)
            g_orig_AUDIO_Initialise(rdram, ctx, runtime);
        if (!g_audioInitFrames.empty() && ctx->pc == g_audioInitFrames.back())
        {
            g_audioInitFrames.pop_back();
            g_suppressVolumeSave = true;
            writeSavedVolumesToGuest(rdram, runtime, false);
            cith::applyMasterVolumeNow(cith::settings().masterVolume);
            g_suppressVolumeSave = false;
        }
    }

    void hook_AUDIO_SetUserVolume(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_AUDIO_SetUserVolume)
            g_audioVolFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_AUDIO_SetUserVolume)
            g_orig_AUDIO_SetUserVolume(rdram, ctx, runtime);
        if (!g_audioVolFrames.empty() && ctx->pc == g_audioVolFrames.back())
        {
            g_audioVolFrames.pop_back();
            if (!g_suppressVolumeSave && kVa_AUDIO_UserSetVolume != 0u)
            {
                uint32_t vols[3]{};
                std::memcpy(vols, rdram + (kVa_AUDIO_UserSetVolume & PS2_RAM_MASK), sizeof(vols));
                auto &st = cith::settings();
                const int newSfx = cith::guestVolumeToSlider(vols[0]);
                const int newSpeech = cith::guestVolumeToSlider(vols[1]);
                const int newMusic = cith::guestVolumeToSlider(vols[2]);
                if (newSfx != st.sfxVolume || newSpeech != st.speechVolume || newMusic != st.musicVolume)
                {
                    st.sfxVolume = newSfx;
                    st.speechVolume = newSpeech;
                    st.musicVolume = newMusic;
                    cith::saveSettings();
                }
            }
        }
    }

    // The PC build has no memory card or DUALSHOCK: like the Xbox build without its console notices, the
    // card and controller messages read as plain save-data and controller text. Latin-1, as in GLOBAL.WAD.
    std::string neutralConsoleText(const std::string &text)
    {
        const auto has = [&](const char *needle) { return text.find(needle) != std::string::npos; };
        const bool card = has("PlayStation") || has("MEMORY CARD") || has("emory card") || has("emory Card");
        if (!card && !has("DUALSHOCK"))
            return {};
        enum { EN, DE, FR, IT, ES };
        if (!card)
        {
            const int lang = has("Bitte") ? DE : has("Brancher") ? FR : has("Collega") ? IT : has("Conecta") ? ES : EN;
            static const char *const kPad[] = {"Please connect a controller.", "Bitte einen Controller anschlie\xDF" "en.",
                                               "Veuillez brancher une manette.", "Collega un controller.",
                                               "Conecta un mando."};
            return kPad[lang];
        }
        const int lang = has("f\xFCr PlayStation") ? DE : has("pour PlayStation") ? FR : has("per PlayStation") ? IT
                       : has("para PlayStation") ? ES : EN;
        static const char *const kWait[] = {"Please do not close the game.", "Bitte das Spiel nicht beenden.",
                                            "Ne pas quitter le jeu.", "Non chiudere il gioco.", "No cierres el juego."};
        static const char *const kRetry[] = {"Please try again.", "Bitte versuch es noch einmal.",
                                             "Veuillez r\xE9" "essayer.", "Riprova.", "Int\xE9" "ntalo de nuevo."};
        static const char *const kNoSave[] = {"No saved game found.", "Kein Spielstand gefunden.",
                                              "Aucune sauvegarde trouv\xE9" "e.", "Nessun salvataggio trovato.",
                                              "No se ha encontrado ninguna partida guardada."};
        static const char *const kSpace[] = {"Not enough free space to save.",
                                             "Nicht genug freier Speicherplatz zum Speichern.",
                                             "Espace libre insuffisant pour sauvegarder.",
                                             "Spazio libero insufficiente per salvare.",
                                             "No hay espacio libre suficiente para guardar."};
        static const char *const kOther[] = {"Saved games could not be accessed.",
                                             "Auf die Spielst\xE4" "nde konnte nicht zugegriffen werden.",
                                             "Impossible d'acc\xE9" "der aux sauvegardes.",
                                             "Impossibile accedere ai salvataggi.",
                                             "No se puede acceder a las partidas guardadas."};
        if (has("save data present") || has("Keine gespeicherten") || has("Pas de donn") ||
            has("Nessun dato salvato") || has("No hay datos guardados"))
            return kNoSave[lang];
        if (has("Insufficient") || has("Ungen\xFCgend") || has("Espace insuffisant") ||
            has("Spazio libero insufficiente") || has("No hay espacio"))
            return kSpace[lang];
        // Keep a leading status sentence ("Loading data.", "Save failed!") and drop the card notice.
        size_t cut = std::string::npos;
        for (const char *end : {". ", "! ", " Non rimuovere"})
        {
            const size_t at = text.find(end);
            if (at != std::string::npos && at < cut)
                cut = (end[0] == ' ') ? at : at + 1u;
        }
        if (cut != std::string::npos && cut <= 48u)
        {
            const std::string lead = text.substr(0, cut);
            const auto leadHas = [&](const char *needle) { return lead.find(needle) != std::string::npos; };
            if (!leadHas("PlayStation") && !leadHas("card") && !leadHas("Card") && !leadHas("CARD"))
            {
                const bool failed = leadHas("failed") || leadHas("Failed") || leadHas("gescheitert") || leadHas("chec") ||
                                    leadHas("fallit") || leadHas("Error");
                return lead + " " + (failed ? kRetry[lang] : kWait[lang]);
            }
        }
        return kOther[lang];
    }

    void hook_LSTRINGS_GetStringFromBlock(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LSTRINGS_GetStringFromBlock)
            g_lstringBlockFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_LSTRINGS_GetStringFromBlock)
            g_orig_LSTRINGS_GetStringFromBlock(rdram, ctx, runtime);
        if (g_lstringBlockFrames.empty() || ctx->pc != g_lstringBlockFrames.back())
            return;
        g_lstringBlockFrames.pop_back();
        const uint32_t ptr = getRegU32(ctx, 2);
        const std::string text = readGuestCString(rdram, ptr, 600);
        const std::string neutral = neutralConsoleText(text);
        if (neutral.empty())
            return;
        // Rewrite the loaded string in place: the neutral text is shorter, and callers may keep the pointer.
        if (neutral.size() <= text.size())
        {
            std::memcpy(rdram + (ptr & PS2_RAM_MASK), neutral.c_str(), neutral.size() + 1u);
            return;
        }
        setReturnU32(ctx, writeTmpCString(rdram, neutral.c_str()));
    }

    void hook_LSTRINGS_GetStringWithDefine(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LSTRINGS_GetStringWithDefine)
        {
            const uint32_t defId = getRegU32(ctx, 4);
            if (defId == kLangDefine_Modern)
            {
                setReturnU32(ctx, writeTmpCString(rdram, cith::uiStrings().modern));
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            if (defId == kLangDefine_Oldschool)
            {
                setReturnU32(ctx, writeTmpCString(rdram, cith::uiStrings().oldschool));
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            g_lstringsFrames.push_back(getRegU32(ctx, 31));
        }
        if (g_orig_LSTRINGS_GetStringWithDefine)
            g_orig_LSTRINGS_GetStringWithDefine(rdram, ctx, runtime);
        if (g_lstringsFrames.empty() || ctx->pc != g_lstringsFrames.back())
            return;
        g_lstringsFrames.pop_back();

        const uint32_t retPtr = getRegU32(ctx, 2);
        const std::string text = readGuestCString(rdram, retPtr, 512);
        if (text.empty())
            return;
        const std::string up = toUpperAscii(text);

        if (up.find("PS2") != std::string::npos)
        {
            std::string cleaned = text;
            for (const char *pat : {" (PS2)", "(PS2)", " PS2", "PS2"})
            {
                size_t pos = cleaned.find(pat);
                while (pos != std::string::npos)
                {
                    cleaned.erase(pos, std::strlen(pat));
                    pos = cleaned.find(pat);
                }
            }
            setReturnU32(ctx, writeTmpCString(rdram, cleaned.c_str()));
        }
    }

    void hook_STRING_ClearBuffer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_STRING_ClearBuffer)
            g_stringSlotPlacement.fill(CithPs2TwoDPlacement::Auto);
        if (g_orig_STRING_ClearBuffer)
            g_orig_STRING_ClearBuffer(rdram, ctx, runtime);
    }

    void hook_STRING_GetStringWidth(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_STRING_GetStringWidth && kVa_STRING_Format != 0u)
        {
            const uint8_t fontIdx = rdram[(kVa_STRING_Format + 0x24u) & PS2_RAM_MASK];
            const uint32_t strPtr = getRegU32(ctx, 4);
            const uint32_t len = getRegU32(ctx, 5);
            if (fontIdx == 1u && strPtr >= 0x00100000u && strPtr < PS2_RAM_SIZE && len > 0u && len < CITH_MENU_PROMPT_CAP)
            {
                CithPromptResult tr{};
                CithPs2TwoDPlacement dummyPl = CithPs2TwoDPlacement::Auto;
                const bool usesKb = cith::bridge().usesKeyboard.load(std::memory_order_relaxed);
                if (!g_hubDisplayFrames.empty() &&
                    translateHousePrompt(rdram + (strPtr & PS2_RAM_MASK), len, len, usesKb, tr, dummyPl) &&
                    tr.changed)
                {
                    const uint32_t tmpVa = writeTmpCString(rdram, tr.text, tr.len);
                    ctx->r[4] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(tmpVa)));
                    ctx->r[5] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(tr.len)));
                }
                else
                {
                    tr = translatePrompt(rdram + (strPtr & PS2_RAM_MASK), len, len,
                                         cith::bridge().soundMenuActive.load(std::memory_order_relaxed));
                    if (tr.changed)
                    {
                        const uint32_t tmpVa = writeTmpCString(rdram, tr.text, tr.len);
                        ctx->r[4] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(tmpVa)));
                        ctx->r[5] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(tr.len)));
                    }
                }
            }
        }
        if (g_orig_STRING_GetStringWidth)
            g_orig_STRING_GetStringWidth(rdram, ctx, runtime);
    }

    void recordSaveUiDraw(uint8_t *rdram, const char *str, size_t len)
    {
        if (g_saveUi.recording == SaveUiHit::None || !str || len == 0u || kVa_STRING_Format == 0u ||
            kVa_FONT_FontStyle == 0u)
            return;
        const uint8_t fontIdx = rdram[(kVa_STRING_Format + CITH_STYLE_OFF_FONT) & PS2_RAM_MASK];
        const uint16_t flags = rd16(rdram, kVa_STRING_Format + CITH_STYLE_OFF_FLAGS);
        float scale = 1.0f;
        if (flags & CITH_FONT_FLAG_SCALED)
            std::memcpy(&scale, rdram + ((kVa_STRING_Format + CITH_STYLE_OFF_SCALE) & PS2_RAM_MASK), sizeof(scale));
        if (!(scale > 0.1f && scale < 8.0f))
            scale = 1.0f;
        const CithGuestMem mem = makePs2GuestMem(rdram);
        const CithFontMetricsCfg fontCfg = makePs2FontCfg();
        const float w = cith_menu_core_measure_text(&mem, &fontCfg, fontIdx, str, len, scale);
        const float x = static_cast<float>(rdS16(rdram, kVa_STRING_Format + 0x00u));
        const float y = static_cast<float>(rdS16(rdram, kVa_STRING_Format + 0x02u));
        const float h = std::max(18.0f, 26.0f * scale);
        const SaveUiRect r{x - 12.0f, y - 4.0f, x + w + 12.0f, y + h + 4.0f};
        switch (g_saveUi.recording)
        {
        case SaveUiHit::Slot:
            // The slot list draws its title first, at the message position; the rows follow below it.
            if (kVa_SAVEGAME_MESSAGE_Y != 0u && y <= static_cast<float>(rdS16(rdram, kVa_SAVEGAME_MESSAGE_Y)))
                break;
            if (g_saveUi.slotCount < static_cast<int>(g_saveUi.slots.size()))
                g_saveUi.slots[g_saveUi.slotCount++] = r;
            break;
        case SaveUiHit::Confirm:
            if (g_saveUi.confirmCount < static_cast<int>(g_saveUi.confirm.size()))
                g_saveUi.confirm[g_saveUi.confirmCount++] = r;
            break;
        case SaveUiHit::Back:
            if (g_saveUi.backCount < static_cast<int>(g_saveUi.back.size()))
                g_saveUi.back[g_saveUi.backCount++] = r;
            break;
        default:
            break;
        }
    }

    // Marks what a save-screen draw function puts on screen while it runs.
    template <uint32_t Va, SaveUiHit Kind>
    struct SaveUiDrawHook
    {
        struct Frame
        {
            uint32_t ra;
            SaveUiHit outer;
        };
        static inline PS2Runtime::RecompiledFunction orig = nullptr;
        static inline std::vector<Frame> frames;

        static void hook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (ctx->pc == Va)
            {
                frames.push_back({getRegU32(ctx, 31), g_saveUi.recording});
                g_saveUi.recording = Kind;
            }
            if (orig)
                orig(rdram, ctx, runtime);
            if (!frames.empty() && ctx->pc == frames.back().ra)
            {
                g_saveUi.recording = frames.back().outer;
                frames.pop_back();
            }
        }
    };

    void hook_STRING_AddStringEx(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_STRING_AddStringEx)
        {
            if (g_suppressStockMenuStrings)
            {
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            if (kVa_STRING_Format != 0u)
            {
                const uint8_t fontIdx = rdram[(kVa_STRING_Format + 0x24u) & PS2_RAM_MASK];
                const uint32_t strPtr = getRegU32(ctx, 4);
                const uint32_t len = getRegU32(ctx, 5) & 0xFFFFu;
                const uint32_t vis = getRegU32(ctx, 6) & 0xFFFFu;
                const uint32_t slot = (kVa_STRING_Buffer != 0u)
                                          ? rd32(rdram, kVa_STRING_Buffer + kStringCountOff)
                                          : kStringQueueCap;
                CithPs2TwoDPlacement slotPl = g_forcedStringPlacement;
                if (slotPl == CithPs2TwoDPlacement::Auto)
                    slotPl = g_activeHudLabelPlacement;

                if (fontIdx == 1u && strPtr >= 0x00100000u && strPtr < PS2_RAM_SIZE && len > 0u && len < CITH_MENU_PROMPT_CAP)
                {
                    CithPromptResult tr{};
                    CithPs2TwoDPlacement housePl = CithPs2TwoDPlacement::Auto;
                    const bool usesKb = cith::bridge().usesKeyboard.load(std::memory_order_relaxed);
                    bool handledHouse = false;
                    if (!g_hubDisplayFrames.empty())
                    {
                        const bool houseRewritten =
                            translateHousePrompt(rdram + (strPtr & PS2_RAM_MASK), len, vis, usesKb, tr, housePl);
                        if (housePl != CithPs2TwoDPlacement::Auto)
                        {
                            slotPl = housePl;
                        }
                        else
                        {
                            const int16_t sx = rdS16(rdram, kVa_STRING_Format + 0x00u);
                            const int16_t sy = rdS16(rdram, kVa_STRING_Format + 0x02u);
                            if (sy >= 360)
                                slotPl = (sx < 320) ? CithPs2TwoDPlacement::Left : CithPs2TwoDPlacement::Right;
                            else
                                slotPl = CithPs2TwoDPlacement::Centre;
                        }
                        handledHouse = houseRewritten;
                    }
                    if (!handledHouse)
                    {
                        tr = translatePrompt(rdram + (strPtr & PS2_RAM_MASK), len, vis,
                                             cith::bridge().soundMenuActive.load(std::memory_order_relaxed));
                    }
                    const char *finalStr = reinterpret_cast<const char *>(rdram + (strPtr & PS2_RAM_MASK));
                    size_t finalLen = len;
                    if (tr.changed)
                    {
                        const uint32_t tmpVa = writeTmpCString(rdram, tr.text, tr.len);
                        ctx->r[4] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(tmpVa)));
                        ctx->r[5] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(tr.len)));
                        ctx->r[6] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(tr.visible)));
                        finalStr = tr.text;
                        finalLen = tr.len;
                    }
                    recordMenuRowAndSliderGeometry(rdram, finalStr, finalLen, tr);
                    recordSaveUiDraw(rdram, finalStr, finalLen);
                }
                else if (strPtr >= 0x00100000u && strPtr < PS2_RAM_SIZE && len > 0u && len < CITH_MENU_PROMPT_CAP)
                {
                    recordSaveUiDraw(rdram, reinterpret_cast<const char *>(rdram + (strPtr & PS2_RAM_MASK)), len);
                }

                if (slot < kStringQueueCap)
                    g_stringSlotPlacement[slot] = slotPl;
            }
        }
        if (g_orig_STRING_AddStringEx)
            g_orig_STRING_AddStringEx(rdram, ctx, runtime);
    }

    void hook_STRING_RenderString(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_STRING_RenderString)
        {
            HookTwoDPlacementFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            fr.prevPlacement = cithGlGsGetTwoDPlacement();
            // Only the queue flush keeps a record in $s1 (stock code orders RenderStrings,
            // its two small setup helpers, then RenderString).
            const bool fromQueueFlush = kVa_STRING_RenderStrings != 0u &&
                                        fr.savedRa > kVa_STRING_RenderStrings &&
                                        fr.savedRa < kVa_STRING_RenderString;
            if (isWidescreenActive() && kVa_STRING_Buffer != 0u && fromQueueFlush)
            {
                // STRING_RenderStrings passes the text pointer in $a0 (pool offset + STRING_Buffer)
                // and keeps the queued record in $s1 (STRING_Buffer + 0x1000 + i * 0x30) across the
                // call. Reading $a0 never matched a record, so every HUD label (lives on the heart,
                // magic/clapper counts) fell back to the centre squeeze instead of its item anchor.
                const uint32_t recVa = getRegU32(ctx, 17);
                const uint32_t recBase = kVa_STRING_Buffer + kStringRecordsOff;
                if (recVa >= recBase)
                {
                    const uint32_t rel = recVa - recBase;
                    if (rel % kStringRecordStride == 0u)
                    {
                        const uint32_t slot = rel / kStringRecordStride;
                        const CithPs2TwoDPlacement pl = (slot < kStringQueueCap) ? g_stringSlotPlacement[slot]
                                                                                 : CithPs2TwoDPlacement::Auto;
                        if (pl != CithPs2TwoDPlacement::Auto && pl != fr.prevPlacement && runtime &&
                            kVa_SPDMA_StartDMA != 0u)
                        {
                            // The GS consumes STRING_RenderString's packets when the scratchpad DMA
                            // starts, not during this call. Flush earlier text under its own placement,
                            // then this string under the item's anchor before restoring.
                            callGuest4(*runtime, kVa_SPDMA_StartDMA, 0u);
                            cithGlGsSetTwoDPlacement(pl);
                            fr.flushOnExit = true;
                        }
                    }
                }
            }
            g_stringRenderOneFrames.push_back(fr);
        }
        if (g_orig_STRING_RenderString)
            g_orig_STRING_RenderString(rdram, ctx, runtime);
        if (!g_stringRenderOneFrames.empty() && ctx->pc == g_stringRenderOneFrames.back().savedRa)
        {
            const HookTwoDPlacementFrame fr = g_stringRenderOneFrames.back();
            g_stringRenderOneFrames.pop_back();
            if (fr.flushOnExit && runtime)
                callGuest4(*runtime, kVa_SPDMA_StartDMA, 0u);
            cithGlGsSetTwoDPlacement(fr.prevPlacement);
        }
    }

    void hook_HUB_RenderDisplayData(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_HUB_RenderDisplayData)
        {
            HookHubDisplayFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            if (cith::coopRole() == 2 && kVa_HUB_NodeDisplayData != 0u)
            {
                fr.guestMasked = true;
                fr.saved10 = rd32(rdram, kVa_HUB_NodeDisplayData + 0x10u);
                fr.saved14 = rd32(rdram, kVa_HUB_NodeDisplayData + 0x14u);
                fr.saved18 = rd32(rdram, kVa_HUB_NodeDisplayData + 0x18u);
                fr.saved1C = rd32(rdram, kVa_HUB_NodeDisplayData + 0x1Cu);
                // Match Xbox coop/pal-session.c:1596-1612: Guest hides button prompts (+0x10/+0x14/+0x18),
                // and only shows localized door title (+0x1C) when settled at Host's node.
                wr32(rdram, kVa_HUB_NodeDisplayData + 0x10u, 0u);
                wr32(rdram, kVa_HUB_NodeDisplayData + 0x14u, 0u);
                wr32(rdram, kVa_HUB_NodeDisplayData + 0x18u, 0u);
                if (!cith::coopHubIsGuestAtHostNode(rdram))
                    wr32(rdram, kVa_HUB_NodeDisplayData + 0x1Cu, 0u);
            }
            g_hubDisplayFrames.push_back(fr);
        }
        if (g_orig_HUB_RenderDisplayData)
            g_orig_HUB_RenderDisplayData(rdram, ctx, runtime);
        if (!g_hubDisplayFrames.empty() && ctx->pc == g_hubDisplayFrames.back().savedRa)
        {
            const HookHubDisplayFrame fr = g_hubDisplayFrames.back();
            g_hubDisplayFrames.pop_back();
            if (fr.guestMasked && kVa_HUB_NodeDisplayData != 0u)
            {
                wr32(rdram, kVa_HUB_NodeDisplayData + 0x10u, fr.saved10);
                wr32(rdram, kVa_HUB_NodeDisplayData + 0x14u, fr.saved14);
                wr32(rdram, kVa_HUB_NodeDisplayData + 0x18u, fr.saved18);
                wr32(rdram, kVa_HUB_NodeDisplayData + 0x1Cu, fr.saved1C);
            }
        }
    }

    void hook_STRING_SetupFont(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_STRING_SetupFont && runtime)
        {
            if (kVa_SPDMA_StartDMA != 0u)
                callGuest4(*runtime, kVa_SPDMA_StartDMA, 0u);
            cithGlGsSetCaptureFont1Texture(getRegU32(ctx, 4) == 1u);
        }
        if (g_orig_STRING_SetupFont)
            g_orig_STRING_SetupFont(rdram, ctx, runtime);
    }

    void hook_STRING_RenderStrings(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!runtime || !g_orig_STRING_RenderStrings)
            return;

        if (ctx->pc == kVa_STRING_RenderStrings)
        {
            g_paintRdram = rdram;
            g_paintRt = runtime;
            cith::coopBindEeContext(rdram, runtime, callGuest4);

            const uint32_t curLvl = (kVa_MAIN_uCurLevel != 0u) ? rd32(rdram, kVa_MAIN_uCurLevel) : 0u;
            const uint32_t exitState = (kVa_LEVELEXIT_eExitState != 0u) ? rd32(rdram, kVa_LEVELEXIT_eExitState) : 0u;
            const bool inFmv = cith::bridge().inFmv.load(std::memory_order_relaxed);
            const uint32_t activeMenuVa = (kVa_MENU_pActiveMenu != 0u) ? rd32(rdram, kVa_MENU_pActiveMenu) : 0u;
            const uint32_t activeMenuState = (activeMenuVa >= 0x00100000u && activeMenuVa < PS2_RAM_SIZE - 0x20u)
                                                 ? rd32(rdram, activeMenuVa + 0x14u)
                                                 : 0u;
            const bool menuInteractive = (activeMenuState == 1u || activeMenuState == 2u);
            const bool inFrontend = cith::bridge().inFrontend.load(std::memory_order_relaxed) && curLvl == 0u;
            const bool hostTransitioning = (g_hostChoice != HostChoice::Idle) || (exitState != 0u);
            const bool feRendered = g_frontendRenderedThisFrame;
            g_frontendRenderedThisFrame = false;
            const bool attractMode = (kVa_PADCAPTURE_uStatus != 0u && rd32(rdram, kVa_PADCAPTURE_uStatus) == 4u);

            HookStringRenderFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            fr.dispOpen = cith::bridge().displayPanelActive.load(std::memory_order_acquire) &&
                          (activeMenuVa == g_feScreenAlignMenuVa || activeMenuVa == g_pmScreenAlignMenuVa);
            fr.feProfileModal = feRendered && inFrontend && !inFmv && !hostTransitioning && menuInteractive &&
                                activeMenuVa != 0u && g_profileMenuVa != 0u &&
                                g_profileMenuVa != g_feStockLoadMenuVa && pal_nickname_editing();
            fr.feAddressModal = feRendered && inFrontend && !inFmv && !hostTransitioning && menuInteractive &&
                                g_addressEditorActive && g_feLobbyMenuVa != 0u && activeMenuVa == g_feLobbyMenuVa;
            if ((!inFrontend || exitState != 0u) && pal_online_guest_lobby_active())
            {
                pal_online_guest_lobby_close();
                syncModalInputFlag();
            }
            fr.feBrowserModal = feRendered && inFrontend && !inFmv && !hostTransitioning && menuInteractive &&
                                pal_online_browser_active();
            fr.feGuestLobbyModal = feRendered && inFrontend && !inFmv && !hostTransitioning && menuInteractive &&
                                   pal_online_guest_lobby_active();
            fr.feLobbySummary = feRendered && inFrontend && !inFmv && !hostTransitioning && menuInteractive &&
                                !fr.feProfileModal && !fr.feAddressModal && !fr.feBrowserModal &&
                                !fr.feGuestLobbyModal && !pal_online_host_modal_active() &&
                                g_feLobbyMenuVa != 0u && activeMenuVa == g_feLobbyMenuVa && pal_nickname_available();
            fr.feResultsBanner = false;
            fr.feHostModal = feRendered && inFrontend && !inFmv && !hostTransitioning && menuInteractive &&
                             pal_online_host_modal_active();
            fr.pmProfileModal = !inFrontend && g_pauseOwnsProfileEditor && pal_nickname_editing() &&
                                activeMenuVa == g_pmRootMenuVa;
            fr.pmLobbySettingsModal = !inFrontend && g_pauseOwnsLobbySettings && pal_online_lobby_settings_active() &&
                                      activeMenuVa == g_pmRootMenuVa;
            fr.roomCodeBar = (!inFrontend && pal_pause_menu_open() && activeMenuVa == g_pmRootMenuVa &&
                              rd32(rdram, g_pmRootMenuVa + 0x14u) == 1u &&
                              !g_pauseOwnsProfileEditor && !g_pauseOwnsLobbySettings && pal_net_role() == 1) ||
                             (feRendered && inFrontend && !inFmv && !hostTransitioning &&
                              activeMenuVa == g_feHostMenuVa && !pal_online_host_modal_active() &&
                              pal_net_role() == 1);
            fr.loadProfileCard = feRendered && inFrontend && !inFmv && !hostTransitioning && menuInteractive &&
                                 g_loadProfileDrawPending && g_feStockLoadMenuVa != 0u &&
                                 activeMenuVa == g_feStockLoadMenuVa;
            g_loadProfileDrawPending = false;
            fr.hasOverlayPanel = fr.dispOpen || fr.feProfileModal || fr.feAddressModal || fr.feBrowserModal ||
                                 fr.feLobbySummary || fr.feResultsBanner || fr.feHostModal ||
                                 fr.feGuestLobbyModal ||
                                 fr.roomCodeBar || fr.pmProfileModal || fr.pmLobbySettingsModal || fr.loadProfileCard;
            fr.allowWatermarks = feRendered && inFrontend && curLvl == 0u && !inFmv && exitState == 0u && !attractMode;
            g_stringRenderFrames.push_back(fr);

            // Sound Master Volume slider rail draws right behind the queued "Master <   >" text in Pass 1
            drawMasterVolumeSliderRail();
            cithGlGsSetTwoDPlacement(CithPs2TwoDPlacement::Centre);
        }

        g_orig_STRING_RenderStrings(rdram, ctx, runtime);

        if (!g_stringRenderFrames.empty() && ctx->pc == g_stringRenderFrames.back().savedRa)
        {
            const HookStringRenderFrame fr = g_stringRenderFrames.back();
            g_stringRenderFrames.pop_back();

            if (kVa_SPDMA_StartDMA != 0u)
                callGuest4(*runtime, kVa_SPDMA_StartDMA, 0u);
            cithGlGsSetCaptureFont1Texture(false);

            clearQueuedStringsPreserveFormat(rdram, *runtime);
            if (fr.hasOverlayPanel)
            {
                if (fr.dispOpen)
                    drawDisplayPanelNative(rdram, runtime);
                else if (fr.feProfileModal || fr.pmProfileModal)
                    pal_nickname_draw(PAL_PROFILE_X, PAL_PROFILE_Y, true);
                else if (fr.pmLobbySettingsModal)
                    pal_online_lobby_settings_draw();
                else if (fr.feAddressModal)
                    pal_join_address_draw();
                else if (fr.feBrowserModal)
                    pal_online_browser_draw();
                else if (fr.feHostModal)
                    pal_online_host_modal_draw();
                else if (fr.loadProfileCard)
                {
                    if (g_profileMenuVa == g_feStockLoadMenuVa && pal_nickname_editing())
                        pal_nickname_draw(PAL_PROFILE_X, PAL_PROFILE_Y, true);
                    else
                        pal_nickname_draw_host();
                }
                else if (fr.feGuestLobbyModal)
                    pal_online_guest_lobby_draw();
                else if (fr.feLobbySummary)
                    pal_nickname_draw(kLobbyNameX, kLobbyNameY, false);
                if (fr.roomCodeBar && !fr.feHostModal && !fr.pmProfileModal && !fr.pmLobbySettingsModal && !fr.dispOpen)
                    pal_online_room_bar_draw(370.0f, 16.0f);
            }
            cith::coopDrawLobbyNotices(rdram, queueNoticeCaptionThunk);
            if (!fr.allowWatermarks)
            {
                if (pal_host_pause_visible())
                {
                    const float bannerY = pal_pause_menu_open() ? (kPalVideo ? 360.0f : 340.0f) : 228.0f;
                    queueBmpFontCentered(rdram, runtime, "Host paused the game", 320.0f, bannerY, 520.0f, 1.1f, 248u, 244u, 230u);
                }
                else if (const char *waitMsg = pal_boss_wait_message(); waitMsg && waitMsg[0] != '\0')
                {
                    queueBmpFontCentered(rdram, runtime, waitMsg, 320.0f, 224.0f, 540.0f, 0.95f, 248u, 244u, 230u);
                }
            }
            flushQueuedStringsDirect(rdram, *runtime, CithPs2TwoDPlacement::Centre);

            if (!fr.allowWatermarks && !pal_host_pause_visible() &&
                !(pal_boss_wait_message() && pal_boss_wait_message()[0] != '\0') &&
                !pal_pause_menu_open() && !cith::bridge().dialogueActive.load(std::memory_order_relaxed))
            {
                unsigned targets = 0u;
                const unsigned seat = pal_bonus_spectator_target(&targets);
                if (seat >= 1u && seat <= 8u)
                {
                    char specBuf[64];
                    std::snprintf(specBuf, sizeof(specBuf), "Spectating Player %u%s", seat,
                                  (targets & (targets - 1u)) ? "    ] [  Switch player" : "");
                    clearQueuedStringsPreserveFormat(rdram, *runtime);
                    queueBmpFontLeft(rdram, runtime, specBuf, 24.0f, kPalVideo ? 455.0f : 423.0f, 560.0f, 0.76f, 255u, 255u, 255u);
                    flushQueuedStringsDirect(rdram, *runtime, CithPs2TwoDPlacement::Left);
                }
            }

            if (!fr.allowWatermarks && !pal_host_pause_visible() && !pal_pause_menu_open() &&
                !cith::bridge().dialogueActive.load(std::memory_order_relaxed) &&
                (kVa_LEVELEXIT_eExitState == 0u || rd32(rdram, kVa_LEVELEXIT_eExitState) == 0u))
                drawObjectQaPanel(rdram, *runtime);

            if (fr.allowWatermarks)
                renderCornerWatermarks(rdram, *runtime);

            cithGlGsSetTwoDPlacement(CithPs2TwoDPlacement::Auto);
        }
    }

    // ---- Stock Gameplay, World, Hub & Boss Crossplay Hooks ----
    void hook_UPDATE_WorldUpdateBeforePlayer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_UPDATE_WorldUpdateBeforePlayer && runtime)
        {
            // A host pause runs this like a stock pause (clock bit cleared in UPDATE_Part2), so the guest
            // still gets GAMESTATE_Poll, HUD_Update and AUDIO_Update. Only the Co-op world step waits.
            const bool hostPaused = cith::stockSyncHostPaused();
            if (!hostPaused && cith::stockSyncWorldFrozen(rdram))
            {
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            if (!hostPaused)
                cith::stockSyncOnWorldStep(rdram, *runtime);
        }
        if (g_orig_UPDATE_WorldUpdateBeforePlayer)
            g_orig_UPDATE_WorldUpdateBeforePlayer(rdram, ctx, runtime);
    }

    void hook_PLAYER_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYER_Update && cith::stockSyncCatFrozen(rdram))
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_PLAYER_Update)
            g_orig_PLAYER_Update(rdram, ctx, runtime);
    }

    void hook_CREATION_PlaceObjects(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_CREATION_PlaceObjects)
        {
            g_creationFrames.push_back(getRegU32(ctx, 31));
            cith::stockSyncBeforeRoomPlaced(rdram);
        }
        if (g_orig_CREATION_PlaceObjects)
            g_orig_CREATION_PlaceObjects(rdram, ctx, runtime);
        if (!g_creationFrames.empty() && ctx->pc == g_creationFrames.back())
        {
            g_creationFrames.pop_back();
            cith::stockSyncOnRoomPlaced(rdram);
        }
    }

    void hook_PICKUP_Create(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PICKUP_Create)
            g_pickupCreateFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_PICKUP_Create)
            g_orig_PICKUP_Create(rdram, ctx, runtime);
        if (!g_pickupCreateFrames.empty() && ctx->pc == g_pickupCreateFrames.back())
        {
            const uint32_t ra = g_pickupCreateFrames.back();
            g_pickupCreateFrames.pop_back();
            cith::stockSyncOnPickupCreated(rdram, getRegU32(ctx, 2), callerIs(runtime, ra, kVa_CREATION_PlaceObjects),
                                           callerIs(runtime, ra, kVa_CONTAINER_ProcessModifiers));
        }
    }

    void hook_PICKUP_Collect(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PICKUP_Collect)
        {
            if (cith::stockSyncCatInactive(rdram) || cith::stockSyncCatHeldDown(rdram))
            {
                setReturnU32(ctx, 0u);
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            const uint32_t actor = getRegU32(ctx, 4);
            g_pickupCollectFrames.push_back({getRegU32(ctx, 31), actor, cith::stockSyncPickupBeforeCollect(rdram, actor)});
        }
        if (g_orig_PICKUP_Collect)
            g_orig_PICKUP_Collect(rdram, ctx, runtime);
        if (!g_pickupCollectFrames.empty() && ctx->pc == g_pickupCollectFrames.back().savedRa)
        {
            const HookPickupCollectFrame fr = g_pickupCollectFrames.back();
            g_pickupCollectFrames.pop_back();
            if (getRegU32(ctx, 2) != 0u)
                cith::stockSyncOnPickupCollected(rdram, fr.before);
        }
    }

    // Xbox pal-pickup-trace.c observe(): a shared pickup the team already has keeps its award; the
    // per-type collect routine is skipped and returns 1, so PICKUP_Collect only retires this copy.
    void hookPickupAward(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t va,
                         PS2Runtime::RecompiledFunction orig)
    {
        if (ctx->pc == va && !g_pickupCollectFrames.empty() && g_pickupCollectFrames.back().before.alreadyCredited &&
            g_pickupCollectFrames.back().actorVa == getRegU32(ctx, 4))
        {
            setReturnU32(ctx, 1u);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (orig)
            orig(rdram, ctx, runtime);
    }

    void hook_PICKUP_Collect_Magic(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hookPickupAward(rdram, ctx, runtime, kVa_PICKUP_Collect_Magic, g_orig_PICKUP_Collect_Magic);
    }

    void hook_PICKUP_Collect_Life(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hookPickupAward(rdram, ctx, runtime, kVa_PICKUP_Collect_Life, g_orig_PICKUP_Collect_Life);
    }

    void hook_PICKUP_Collect_ClapperBoard(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hookPickupAward(rdram, ctx, runtime, kVa_PICKUP_Collect_ClapperBoard, g_orig_PICKUP_Collect_ClapperBoard);
    }

    void hook_PICKUP_Collect_Restart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PICKUP_Collect_Restart)
            g_checkpointFrames.push_back({getRegU32(ctx, 31), getRegU32(ctx, 4)});
        if (g_orig_PICKUP_Collect_Restart)
            g_orig_PICKUP_Collect_Restart(rdram, ctx, runtime);
        if (!g_checkpointFrames.empty() && ctx->pc == g_checkpointFrames.back().savedRa)
        {
            const HookActorArgFrame fr = g_checkpointFrames.back();
            g_checkpointFrames.pop_back();
            cith::stockSyncOnCheckpointCollected(rdram, fr.actorVa);
        }
    }

    void hook_CONTAINER_Open(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_CONTAINER_Open)
            g_containerFrames.push_back({getRegU32(ctx, 31), getRegU32(ctx, 4), getRegU32(ctx, 5)});
        if (g_orig_CONTAINER_Open)
            g_orig_CONTAINER_Open(rdram, ctx, runtime);
        if (!g_containerFrames.empty() && ctx->pc == g_containerFrames.back().savedRa)
        {
            const HookContainerOpenFrame fr = g_containerFrames.back();
            g_containerFrames.pop_back();
            cith::stockSyncOnContainerOpened(rdram, fr.boxVa, fr.dropContents);
        }
    }

    void hook_CONTAINER_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_CONTAINER_Update)
            cith::stockSyncBeforeContainerUpdate(rdram);
        if (g_orig_CONTAINER_Update)
            g_orig_CONTAINER_Update(rdram, ctx, runtime);
    }

    void hook_PICKUP_Collect_KeyEx(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PICKUP_Collect_KeyEx)
            g_keyCollectFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_PICKUP_Collect_KeyEx)
            g_orig_PICKUP_Collect_KeyEx(rdram, ctx, runtime);
        if (!g_keyCollectFrames.empty() && ctx->pc == g_keyCollectFrames.back())
        {
            g_keyCollectFrames.pop_back();
            cith::stockSyncOnKeyCollected(rdram);
        }
    }

    void hook_KEY_ToDoor(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_KEY_ToDoor)
            g_keyToDoorFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_KEY_ToDoor)
            g_orig_KEY_ToDoor(rdram, ctx, runtime);
        if (!g_keyToDoorFrames.empty() && ctx->pc == g_keyToDoorFrames.back())
        {
            g_keyToDoorFrames.pop_back();
            cith::stockSyncOnKeyToDoor(rdram);
        }
    }

    void hook_SWITCH_Create(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SWITCH_Create)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            g_switchCreateFrames.push_back({savedRa, callerIs(runtime, savedRa, kVa_CREATION_PlaceObjects)});
        }
        if (g_orig_SWITCH_Create)
            g_orig_SWITCH_Create(rdram, ctx, runtime);
        if (!g_switchCreateFrames.empty() && ctx->pc == g_switchCreateFrames.back().savedRa)
        {
            const HookSwitchCreateFrame fr = g_switchCreateFrames.back();
            g_switchCreateFrames.pop_back();
            cith::stockSyncOnSwitchCreated(rdram, getRegU32(ctx, 2), fr.authored);
        }
    }

    void hook_SWITCH_TriggerListContents(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SWITCH_TriggerListContents)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const bool isImmediate = callerIs(runtime, savedRa, kVa_SWITCH_TurnOn);
            const bool isCamera = callerIs(runtime, savedRa, kVa_CAMCS_DoStateHold);
            const bool isRestore = callerIs(runtime, savedRa, kVa_SWITCH_SetEntityInfoFromSavedata);
            g_switchTriggerFrames.push_back({savedRa, getRegU32(ctx, 4), getRegU32(ctx, 5),
                                             isImmediate, isCamera, isRestore});
        }
        if (g_orig_SWITCH_TriggerListContents)
            g_orig_SWITCH_TriggerListContents(rdram, ctx, runtime);
        if (!g_switchTriggerFrames.empty() && ctx->pc == g_switchTriggerFrames.back().savedRa)
        {
            const HookSwitchTriggerFrame fr = g_switchTriggerFrames.back();
            g_switchTriggerFrames.pop_back();
            cith::stockSyncOnSwitchTriggerList(rdram, fr.childrenVa, fr.count,
                                               fr.isImmediate, fr.isCamera, fr.isRestore);
        }
    }

    void hook_SWITCH_TurnOff(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SWITCH_TurnOff)
            g_switchOffFrames.push_back({getRegU32(ctx, 31), getRegU32(ctx, 4)});
        if (g_orig_SWITCH_TurnOff)
            g_orig_SWITCH_TurnOff(rdram, ctx, runtime);
        if (!g_switchOffFrames.empty() && ctx->pc == g_switchOffFrames.back().savedRa)
        {
            const HookActorArgFrame fr = g_switchOffFrames.back();
            g_switchOffFrames.pop_back();
            cith::stockSyncOnSwitchTurnOff(rdram, fr.actorVa);
        }
    }

    void hook_LVLLOAD_LoadLevel(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LVLLOAD_LoadLevel)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            g_loadCatalogFrames.push_back({savedRa, callerIs(runtime, savedRa, kVa_LVLLOAD_Loading)});
        }
        if (g_orig_LVLLOAD_LoadLevel)
            g_orig_LVLLOAD_LoadLevel(rdram, ctx, runtime);
        if (!g_loadCatalogFrames.empty() && ctx->pc == g_loadCatalogFrames.back().savedRa)
        {
            const HookLoadCatalogFrame fr = g_loadCatalogFrames.back();
            g_loadCatalogFrames.pop_back();
            if (fr.fromLoading)
                cith::stockSyncOnLoadCatalogPost(rdram, *runtime);
        }
    }

    void hook_LEVEL_InitialiseLevelSection(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LEVEL_InitialiseLevelSection && callerIs(runtime, getRegU32(ctx, 31), kVa_main))
            cith::stockSyncOnLoadRoomPre(rdram);
        if (g_orig_LEVEL_InitialiseLevelSection)
            g_orig_LEVEL_InitialiseLevelSection(rdram, ctx, runtime);
    }

    void hook_PLATFORM_Create(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLATFORM_Create)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const bool direct = callerIs(runtime, savedRa, kVa_CREATION_PlaceObjects);
            const bool authored = direct || callerIs(runtime, savedRa, kVa_SWITCH_ProcessModifiers);
            const uint32_t rowVa = authored ? getRegU32(ctx, 5) : 0u;
            const uint32_t firstRowVa = (authored && kVa_CREATION_pObjectEntries != 0u)
                ? rd32(rdram, kVa_CREATION_pObjectEntries) : 0u;
            g_platCreateFrames.push_back({savedRa, authored, direct, rowVa, firstRowVa});
        }
        if (g_orig_PLATFORM_Create)
            g_orig_PLATFORM_Create(rdram, ctx, runtime);
        if (!g_platCreateFrames.empty() && ctx->pc == g_platCreateFrames.back().savedRa)
        {
            const HookPlatCreateFrame fr = g_platCreateFrames.back();
            g_platCreateFrames.pop_back();
            cith::stockSyncOnPlatformCreated(rdram, getRegU32(ctx, 2), fr.authored, fr.directAuthored, fr.rowVa, fr.firstRowVa);
        }
    }

    void hook_PLATFORM_UpdatePlatforms(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLATFORM_UpdatePlatforms)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const bool isFrame = callerIs(runtime, savedRa, kVa_UPDATE_PlayerUpdateCollisionAndPlayerDependentUpdate);
            if (isFrame)
                cith::stockSyncOnPlatformFramePre(rdram);
            g_platUpdateFrames.push_back({savedRa, isFrame});
        }
        if (g_orig_PLATFORM_UpdatePlatforms)
            g_orig_PLATFORM_UpdatePlatforms(rdram, ctx, runtime);
        if (!g_platUpdateFrames.empty() && ctx->pc == g_platUpdateFrames.back().savedRa)
        {
            const HookPlatUpdateFrame fr = g_platUpdateFrames.back();
            g_platUpdateFrames.pop_back();
            if (fr.isFrame)
                cith::stockSyncOnPlatformFramePost(rdram);
        }
    }

    void hook_PLATFORM_UpdateRotate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLATFORM_UpdateRotate)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            HookPlatRotateFrame fr{};
            fr.savedRa = savedRa;
            if (callerIs(runtime, savedRa, kVa_PLATFORM_UpdatePlatforms))
                cith::stockSyncOnPlatformRotatePre(rdram, getRegU32(ctx, 4), &fr.state);
            g_platRotateFrames.push_back(fr);
        }
        if (g_orig_PLATFORM_UpdateRotate)
            g_orig_PLATFORM_UpdateRotate(rdram, ctx, runtime);
        if (!g_platRotateFrames.empty() && ctx->pc == g_platRotateFrames.back().savedRa)
        {
            const HookPlatRotateFrame fr = g_platRotateFrames.back();
            g_platRotateFrames.pop_back();
            cith::stockSyncOnPlatformRotatePost(rdram, &fr.state);
        }
    }

    void hook_PLATFORM_UpdateCrumble(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLATFORM_UpdateCrumble)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            HookPlatCrumbleFrame fr{};
            fr.savedRa = savedRa;
            if (callerIs(runtime, savedRa, kVa_PLATFORM_UpdatePlatforms))
                cith::stockSyncOnPlatformCrumblePre(rdram, getRegU32(ctx, 4), &fr.state);
            g_crumbleFrames.push_back(fr);
        }
        if (g_orig_PLATFORM_UpdateCrumble)
            g_orig_PLATFORM_UpdateCrumble(rdram, ctx, runtime);
        if (!g_crumbleFrames.empty() && ctx->pc == g_crumbleFrames.back().savedRa)
        {
            const HookPlatCrumbleFrame fr = g_crumbleFrames.back();
            g_crumbleFrames.pop_back();
            cith::stockSyncOnPlatformCrumblePost(rdram, &fr.state);
        }
    }

    void hook_PLATFORM_UpdateNormal(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLATFORM_UpdateNormal)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            HookPlatRiderFrame fr{};
            fr.savedRa = savedRa;
            if (callerIs(runtime, savedRa, kVa_PLATFORM_UpdatePlatforms))
                cith::stockSyncOnPlatformRiderPre(rdram, getRegU32(ctx, 4), &fr.state);
            g_platRiderFrames.push_back(fr);
        }
        if (g_orig_PLATFORM_UpdateNormal)
            g_orig_PLATFORM_UpdateNormal(rdram, ctx, runtime);
        if (!g_platRiderFrames.empty() && ctx->pc == g_platRiderFrames.back().savedRa)
        {
            const HookPlatRiderFrame fr = g_platRiderFrames.back();
            g_platRiderFrames.pop_back();
            cith::stockSyncOnPlatformRiderPost(rdram, &fr.state);
        }
    }

    void hook_PLATFORM_UpdateIntelligent(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLATFORM_UpdateIntelligent)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            if (callerIs(runtime, savedRa, kVa_PLATFORM_UpdatePlatforms) &&
                cith::stockSyncShouldSkipPlatformRiderSteer(rdram, getRegU32(ctx, 4)))
            {
                ctx->pc = savedRa;
                return;
            }
        }
        if (g_orig_PLATFORM_UpdateIntelligent)
            g_orig_PLATFORM_UpdateIntelligent(rdram, ctx, runtime);
    }

    void hook_OBJECTPATH_UpdatePathFollower(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_OBJECTPATH_UpdatePathFollower)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            if (callerIs(runtime, savedRa, kVa_ENEMY_Update) &&
                pal_enemy_spline_move(getRegU32(ctx, 4)))
            {
                ctx->pc = savedRa;
                return;
            }
            const bool isPlat = callerIs(runtime, savedRa, kVa_PLATFORM_UpdatePlatforms);
            const bool isEmit = !isPlat && callerIs(runtime, savedRa, kVa_OBJEMIT_FollowPath);
            HookPlatSplineFrame fr{};
            fr.savedRa = savedRa;
            fr.origDt = ctx->f[13];
            if (isPlat || isEmit)
            {
                float applied = fr.origDt;
                if (cith::stockSyncOnPlatformSplinePre(rdram, getRegU32(ctx, 4), getRegU32(ctx, 5),
                                                       fr.origDt, isEmit, &fr.state, &applied))
                    ctx->f[13] = applied;
            }
            g_platSplineFrames.push_back(fr);
        }
        if (g_orig_OBJECTPATH_UpdatePathFollower)
            g_orig_OBJECTPATH_UpdatePathFollower(rdram, ctx, runtime);
        if (!g_platSplineFrames.empty() && ctx->pc == g_platSplineFrames.back().savedRa)
        {
            const HookPlatSplineFrame fr = g_platSplineFrames.back();
            g_platSplineFrames.pop_back();
            if (fr.state.active)
            {
                ctx->f[13] = fr.origDt;
                cith::stockSyncOnPlatformSplinePost(rdram, &fr.state);
            }
        }
    }

    void handleHazardCreateHook(unsigned kind, uint32_t entryVa, PS2Runtime::RecompiledFunction origFn,
                                uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == entryVa)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const bool authored = callerIs(runtime, savedRa, kVa_CREATION_PlaceObjects);
            const uint32_t recordVa = authored ? getRegU32(ctx, 5) : 0u;
            const uint32_t firstVa = (authored && kVa_CREATION_pObjectEntries != 0u)
                ? rd32(rdram, kVa_CREATION_pObjectEntries) : 0u;
            const unsigned placementId = (authored && kind == 17u) ? (getRegU32(ctx, 6) & 0xFFFFu) : 0u;
            g_hazardCreateFrames.push_back({savedRa, kind, authored, recordVa, firstVa, placementId});
        }
        if (origFn)
            origFn(rdram, ctx, runtime);
        if (!g_hazardCreateFrames.empty() && ctx->pc == g_hazardCreateFrames.back().savedRa)
        {
            const HookHazardCreateFrame fr = g_hazardCreateFrames.back();
            g_hazardCreateFrames.pop_back();
            cith::stockSyncOnHazardCreated(rdram, fr.kind, getRegU32(ctx, 2), fr.authored,
                                           fr.recordVa, fr.firstVa, fr.placementId);
        }
    }

    void hook_OBJINT_Create(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        handleHazardCreateHook(11u, kVa_OBJINT_Create, g_orig_OBJINT_Create, rdram, ctx, runtime);
    }

    void hook_OBJEMIT_Create(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        handleHazardCreateHook(17u, kVa_OBJEMIT_Create, g_orig_OBJEMIT_Create, rdram, ctx, runtime);
    }

    void hook_OBJGEN_Create(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        handleHazardCreateHook(18u, kVa_OBJGEN_Create, g_orig_OBJGEN_Create, rdram, ctx, runtime);
    }

    void hook_OBJSCRIPT_HandleScript(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_OBJSCRIPT_HandleScript)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            unsigned kind = 0u;
            if (callerIs(runtime, savedRa, kVa_OBJINT_Update)) kind = 11u;
            else if (callerIs(runtime, savedRa, kVa_OBJEMIT_Update)) kind = 17u;
            else if (callerIs(runtime, savedRa, kVa_OBJGEN_Update)) kind = 18u;
            HookHazardStepFrame fr{};
            fr.savedRa = savedRa;
            fr.origDt = ctx->f[12];
            if (kind != 0u)
            {
                float applied = fr.origDt;
                if (cith::stockSyncOnHazardStepPre(rdram, kind, getRegU32(ctx, 4), getRegU32(ctx, 5),
                                                   fr.origDt, getRegU32(ctx, 6), &fr.state, &applied))
                {
                    if (fr.state.synchronized && std::isfinite(fr.state.elapsed))
                        ctx->f[12] = applied;
                }
            }
            g_hazardStepFrames.push_back(fr);
        }
        if (g_orig_OBJSCRIPT_HandleScript)
            g_orig_OBJSCRIPT_HandleScript(rdram, ctx, runtime);
        if (!g_hazardStepFrames.empty() && ctx->pc == g_hazardStepFrames.back().savedRa)
        {
            const HookHazardStepFrame fr = g_hazardStepFrames.back();
            g_hazardStepFrames.pop_back();
            if (fr.state.active)
            {
                ctx->f[12] = fr.origDt;
                cith::stockSyncOnHazardStepPost(rdram, &fr.state);
            }
        }
    }

    // ENTITYLINK_RemoveFromList unlinks through the actor's own links without checking membership: swapping an
    // actor that is not in the source list makes it its own successor in the target list, and the next walk of
    // that list never ends (PICKUP_SaveEntityInfo at a checkpoint). The game never does that; this reports it if
    // any caller ever does, without changing the call.
    bool entityInList(const uint8_t *rdram, uint32_t listVa, uint32_t actorVa)
    {
        if (listVa < 0x00100000u || listVa + 4u > PS2_RAM_SIZE)
            return true;
        uint32_t next = rd32(rdram, listVa);
        for (unsigned guard = 0u; next != 0u && guard < 4096u; ++guard)
        {
            if (next == actorVa)
                return true;
            if (next < 0x00100000u || next + 0x100u > PS2_RAM_SIZE)
                return false;
            next = rd32(rdram, next + 0xFCu);
        }
        return false;
    }

    // Xbox MASS_RETIRE_CALLER 0x64C4D: KillEnemy run by the boss's bulk hide is not a local hit.
    void hook_ENEMY_KillEnemy(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_ENEMY_KillEnemy)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            g_killEnemyMassFrames.push_back({savedRa, callerIs(runtime, savedRa, kVa_BOSS_HideEnemies)});
        }
        if (g_orig_ENEMY_KillEnemy)
            g_orig_ENEMY_KillEnemy(rdram, ctx, runtime);
        if (!g_killEnemyMassFrames.empty() && ctx->pc == g_killEnemyMassFrames.back().savedRa)
            g_killEnemyMassFrames.pop_back();
    }

    void hook_ENTITYLINK_SwapBetweenLists(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const bool s_checkLists = []() {
            const char *v = std::getenv("CITH_PS2_CHECK_LISTS");
            return v && v[0] != '\0' && std::strcmp(v, "0") != 0;
        }();
        if (s_checkLists && ctx->pc == kVa_ENTITYLINK_SwapBetweenLists && getRegU32(ctx, 4) != 0u &&
            !entityInList(rdram, getRegU32(ctx, 5), getRegU32(ctx, 4)))
        {
            static unsigned s_reported = 0u;
            if (s_reported < 16u)
            {
                ++s_reported;
                std::fprintf(stderr, "[cith] list swap of %08x that is not in list %08x (ra=%08x)\n",
                             getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 31));
            }
        }
        if (g_inStockSwapListsOrig)
        {
            if (g_orig_ENTITYLINK_SwapBetweenLists)
                g_orig_ENTITYLINK_SwapBetweenLists(rdram, ctx, runtime);
            return;
        }
        if (ctx->pc == kVa_ENTITYLINK_SwapBetweenLists)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const bool fromPickupCollect = callerIs(runtime, savedRa, kVa_PICKUP_Collect);
            uint32_t site = cith::kLifecycleOtherSite;
            if (callerIs(runtime, savedRa, kVa_ENEMY_KillEnemy) && !g_killEnemyMassFrames.empty() &&
                !g_killEnemyMassFrames.back().mass)
                site = cith::kLifecycleRetireSite;
            else if (callerIs(runtime, savedRa, kVa_ENEMY_Update))
                site = cith::kLifecycleRespawnSite;
            g_swapListsFrames.push_back({savedRa, getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6), fromPickupCollect, site});
        }
        if (g_orig_ENTITYLINK_SwapBetweenLists)
            g_orig_ENTITYLINK_SwapBetweenLists(rdram, ctx, runtime);
        if (!g_swapListsFrames.empty() && ctx->pc == g_swapListsFrames.back().savedRa)
        {
            const HookSwapListsFrame fr = g_swapListsFrames.back();
            g_swapListsFrames.pop_back();
            cith::stockSyncOnEntitySwapLists(rdram, fr.savedRa, fr.actorVa, fr.fromListVa, fr.toListVa,
                                              getRegU32(ctx, 2), fr.fromPickupCollect, fr.lifecycleSite);
            // Loose Goo caught in the capture bubble (Xbox LOOSE_CAPTURE_RETURN 0xC74E2). PS2 inlines that capture
            // in PLAYERWEAPON_HandleCaptureBubbleCollisions: TriggerPickup, then this live -> dead swap.
            if (getRegU32(ctx, 2) == 0u && fr.actorVa != 0u && kVa_GOOBOOM_pLiveList != 0u &&
                fr.fromListVa == kVa_GOOBOOM_pLiveList && fr.toListVa == kVa_GOOBOOM_pDeadList &&
                callerIs(runtime, fr.savedRa, kVa_PLAYERWEAPON_HandleCaptureBubbleCollisions))
                cith::stockSyncOnEnemyCaptured(rdram, fr.actorVa, true);
        }
    }

    void hook_UPDATE_Part2(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_UPDATE_Part2 && runtime && cith::objectQaFrame(rdram, *runtime))
        {
            // Object QA (Xbox CITH_GameFrame): input, tour and warps run first. While frozen the whole game
            // update holds (Xbox skips its game frame the same way).
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (ctx->pc == kVa_UPDATE_Part2 && runtime)
        {
            g_part2Frames.push_back(getRegU32(ctx, 31));
            cith::stockSyncOnPart2Pre(rdram, *runtime);
        }
        if (g_orig_UPDATE_Part2)
            g_orig_UPDATE_Part2(rdram, ctx, runtime);
        if (!g_part2Frames.empty() && ctx->pc == g_part2Frames.back())
        {
            g_part2Frames.pop_back();
            if (runtime)
                cith::stockSyncOnPart2Post(rdram, *runtime);
        }
    }

    void hook_ANIM_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_ANIM_Update)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const uint32_t modelVa = getRegU32(ctx, 4);
            if (callerIs(runtime, savedRa, kVa_ENEMY_Update) && modelVa >= 0x100u)
            {
                const float origDt = ctx->f[12];
                ctx->f[12] = pal_enemy_model_advance_dt(modelVa - 0x100u, origDt);
                g_animUpdateFrames.push_back({savedRa, origDt});
            }
        }
        if (g_orig_ANIM_Update)
            g_orig_ANIM_Update(rdram, ctx, runtime);
        if (!g_animUpdateFrames.empty() && ctx->pc == g_animUpdateFrames.back().savedRa)
        {
            ctx->f[12] = g_animUpdateFrames.back().origDt;
            g_animUpdateFrames.pop_back();
        }
    }

    void hook_BOUNCER_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOUNCER_Update &&
            callerIs(runtime, getRegU32(ctx, 31), kVa_ENEMY_Update))
        {
            pal_enemy_bouncer_before_move(getRegU32(ctx, 4));
        }
        if (g_orig_BOUNCER_Update)
            g_orig_BOUNCER_Update(rdram, ctx, runtime);
    }

    void hook_ROAMER_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_ROAMER_Update)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            if (callerIs(runtime, savedRa, kVa_ENEMY_Update))
            {
                PalEnemyRoamerState st{};
                const int mode = pal_enemy_roamer_pre(getRegU32(ctx, 4), ctx->f[12], &st);
                if (mode == PAL_ROAMER_SKIP_STOCK)
                {
                    ctx->pc = savedRa;
                    return;
                }
                if (mode == PAL_ROAMER_RUN_LOCAL_CONTACT)
                    g_roamerContactFrames.push_back({savedRa, st});
            }
        }
        if (g_orig_ROAMER_Update)
            g_orig_ROAMER_Update(rdram, ctx, runtime);
        if (!g_roamerContactFrames.empty() && ctx->pc == g_roamerContactFrames.back().savedRa)
        {
            const HookRoamerFrame fr = g_roamerContactFrames.back();
            g_roamerContactFrames.pop_back();
            pal_enemy_roamer_post_contact(&fr.state);
        }
    }

    void hook_ENEMY_RequestAction(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_ENEMY_RequestAction)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            if (callerIs(runtime, savedRa, kVa_ENEMY_Update))
            {
                PalEnemyActionState st{};
                const bool runStock = pal_enemy_apply_action_pre(getRegU32(ctx, 4), &st);
                if (!runStock)
                {
                    pal_enemy_apply_action_post(&st);
                    ctx->pc = savedRa;
                    return;
                }
                g_enemyActionFrames.push_back({savedRa, st});
            }
        }
        if (g_orig_ENEMY_RequestAction)
            g_orig_ENEMY_RequestAction(rdram, ctx, runtime);
        if (!g_enemyActionFrames.empty() && ctx->pc == g_enemyActionFrames.back().savedRa)
        {
            const HookEnemyActionFrame fr = g_enemyActionFrames.back();
            g_enemyActionFrames.pop_back();
            pal_enemy_apply_action_post(&fr.state);
        }
    }

    // Xbox pal_enemy_projectile_fire_pre covers every cannon model (14 Spikshot, 15 Snail, 16 Hurler).
    // On PS2 the Spikshot fires through SHOOTER_FireWeapon, Snail and Hurler through THROWER_FireWeapon.
    void hookEnemyFire(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t va,
                       PS2Runtime::RecompiledFunction orig, std::vector<uint32_t> &frames)
    {
        if (ctx->pc == va)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            if (!pal_enemy_projectile_fire_pre(getRegU32(ctx, 4)))
            {
                ctx->pc = savedRa;
                return;
            }
            frames.push_back(savedRa);
        }
        if (orig)
            orig(rdram, ctx, runtime);
        if (!frames.empty() && ctx->pc == frames.back())
        {
            frames.pop_back();
            pal_enemy_projectile_fire_post();
        }
    }

    void hook_THROWER_FireWeapon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hookEnemyFire(rdram, ctx, runtime, kVa_THROWER_FireWeapon, g_orig_THROWER_FireWeapon, g_throwerFireFrames);
    }

    void hook_SHOOTER_FireWeapon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hookEnemyFire(rdram, ctx, runtime, kVa_SHOOTER_FireWeapon, g_orig_SHOOTER_FireWeapon, g_shooterFireFrames);
    }

    void hook_SNAIL_CreateWeaponParticleEffect(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SNAIL_CreateWeaponParticleEffect && !cith::stockSyncInProjectileReplay())
            pal_enemy_projectile_muzzle_burst(getRegU32(ctx, 5));
        if (g_orig_SNAIL_CreateWeaponParticleEffect)
            g_orig_SNAIL_CreateWeaponParticleEffect(rdram, ctx, runtime);
    }

    void hook_WEAPONS_Create(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_WEAPONS_Create && !cith::stockSyncInProjectileReplay())
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            unsigned kind = PAL_PROJ_LAUNCH_OTHER;
            if (callerIs(runtime, savedRa, kVa_SHOOTER_FireWeapon)) kind = PAL_PROJ_LAUNCH_SPIKSHOT;
            else if (callerIs(runtime, savedRa, kVa_DROPPER_FireWeapon)) kind = PAL_PROJ_LAUNCH_DROPPER;
            else if (callerIs(runtime, savedRa, kVa_THROWER_FireWeapon)) kind = PAL_PROJ_LAUNCH_CANNON;
            if (kind != PAL_PROJ_LAUNCH_OTHER)
            {
                PalEnemyLaunchState st{};
                if (!pal_enemy_projectile_launch_pre(kind, getRegU32(ctx, 4), getRegU32(ctx, 5),
                                                     getRegU32(ctx, 7), getRegU32(ctx, 8),
                                                     getRegU32(ctx, 9), getRegU32(ctx, 10), &st))
                {
                    ctx->r[2] = _mm_set_epi64x(0, 0);
                    ctx->pc = savedRa;
                    return;
                }
                g_weaponCreateFrames.push_back({savedRa, st});
            }
        }
        if (g_orig_WEAPONS_Create)
            g_orig_WEAPONS_Create(rdram, ctx, runtime);
        if (!g_weaponCreateFrames.empty() && ctx->pc == g_weaponCreateFrames.back().savedRa)
        {
            const HookWeaponCreateFrame fr = g_weaponCreateFrames.back();
            g_weaponCreateFrames.pop_back();
            pal_enemy_projectile_launch_post(&fr.state, getRegU32(ctx, 2));
        }
    }

    void hook_AUDIO_PlaySFXPoint(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_AUDIO_PlaySFXPoint && !cith::stockSyncInProjectileReplay())
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const bool enemyWeaponCaller =
                callerIs(runtime, savedRa, kVa_SNAIL_Update) ||
                callerIs(runtime, savedRa, kVa_SHOOTER_Update) ||
                callerIs(runtime, savedRa, kVa_DROPPER_FireWeapon) ||
                callerIs(runtime, savedRa, kVa_THROWER_FireWeapon) ||
                callerIs(runtime, savedRa, kVa_SHOOTER_FireWeapon);
            if (enemyWeaponCaller && pal_enemy_projectile_mute_audio_at(getRegU32(ctx, 8)))
            {
                ctx->r[2] = _mm_set_epi64x(0, 0);
                ctx->pc = savedRa;
                return;
            }
        }
        if (g_orig_AUDIO_PlaySFXPoint)
            g_orig_AUDIO_PlaySFXPoint(rdram, ctx, runtime);
    }

    void handleBonusChaseHook(unsigned channel, uint32_t entryVa, PS2Runtime::RecompiledFunction origFn,
                              uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static bool g_inChaseReplay[3]{};
        if (ctx->pc == entryVa && runtime && channel < 3u && !g_inChaseReplay[channel])
        {
            PalBonusChaseStep step{};
            if (!pal_bonus_chase_pre(channel, &step))
            {
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            if (step.managed)
            {
                const uint32_t savedRa = getRegU32(ctx, 31);
                g_inChaseReplay[channel] = true;
                for (int i = 0; i < step.steps; ++i)
                    callGuest4(*runtime, entryVa, 0u, 0u, 0u, 0u);
                g_inChaseReplay[channel] = false;
                pal_bonus_chase_post(&step);
                ctx->pc = savedRa;
                return;
            }
        }
        if (origFn)
            origFn(rdram, ctx, runtime);
    }

    void hook_LVLWATER_UpdateRiseInfo(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        handleBonusChaseHook(PAL_CHASE_CH_WATER, kVa_LVLWATER_UpdateRiseInfo, g_orig_LVLWATER_UpdateRiseInfo, rdram, ctx, runtime);
    }

    void hook_OBJGEN_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        handleBonusChaseHook(PAL_CHASE_CH_GENERATED, kVa_OBJGEN_Update, g_orig_OBJGEN_Update, rdram, ctx, runtime);
    }

    void hook_OBJEMIT_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        handleBonusChaseHook(PAL_CHASE_CH_EMITTER, kVa_OBJEMIT_Update, g_orig_OBJEMIT_Update, rdram, ctx, runtime);
    }

    void hook_ENEMY_CollectEnemy(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_ENEMY_CollectEnemy)
            g_enemyCollectFrames.push_back({getRegU32(ctx, 31), getRegU32(ctx, 4)});
        if (g_orig_ENEMY_CollectEnemy)
            g_orig_ENEMY_CollectEnemy(rdram, ctx, runtime);
        if (!g_enemyCollectFrames.empty() && ctx->pc == g_enemyCollectFrames.back().savedRa)
        {
            const HookActorArgFrame fr = g_enemyCollectFrames.back();
            g_enemyCollectFrames.pop_back();
            cith::stockSyncOnEnemyCaptured(rdram, fr.actorVa, false);
        }
    }

    void hook_PLAYERWEAPON_IsEntityCaptured(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // Like Xbox __wrap_sub_000C7520: a peer's hold counts only for the enemy and loose Goo updates, so
        // pal_enemy_capture_stock_local_holds still asks about this Cat's own hold.
        const uint32_t ra = getRegU32(ctx, 31);
        if (ctx->pc == kVa_PLAYERWEAPON_IsEntityCaptured &&
            (callerIs(runtime, ra, kVa_ENEMY_Update) || callerIs(runtime, ra, kVa_GOOBOOM_Update)) &&
            cith::stockSyncIsEntityRemoteHeld(rdram, getRegU32(ctx, 4)))
        {
            ctx->r[2] = _mm_set_epi64x(0, 1);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_PLAYERWEAPON_IsEntityCaptured)
            g_orig_PLAYERWEAPON_IsEntityCaptured(rdram, ctx, runtime);
    }

    void hook_OBJINT_HandleWeaponCollision(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_OBJINT_HandleWeaponCollision)
        {
            const uint32_t objVa = getRegU32(ctx, 4);
            const uint32_t stateVa = (objVa >= 0x100000u && objVa + 0x200u <= PS2_RAM_SIZE)
                                         ? rd32(rdram, objVa + 0x1E8u)
                                         : 0u;
            const bool wasIdle = (stateVa >= 0x100000u && stateVa + 0x130u <= PS2_RAM_SIZE) &&
                                 !(rdF32(rdram, stateVa + 0x120u) > 0.0f);
            g_gooDepositFrames.push_back({getRegU32(ctx, 31), objVa, getRegU32(ctx, 5), getRegU32(ctx, 6), wasIdle});
        }
        if (g_orig_OBJINT_HandleWeaponCollision)
            g_orig_OBJINT_HandleWeaponCollision(rdram, ctx, runtime);
        if (!g_gooDepositFrames.empty() && ctx->pc == g_gooDepositFrames.back().savedRa)
        {
            const HookGooDepositFrame fr = g_gooDepositFrames.back();
            g_gooDepositFrames.pop_back();
            if (fr.wasIdle && fr.mode == 0u && fr.objVa >= 0x100000u && fr.objVa + 0x200u <= PS2_RAM_SIZE)
            {
                const uint32_t stateVa = rd32(rdram, fr.objVa + 0x1E8u);
                if (stateVa >= 0x100000u && stateVa + 0x130u <= PS2_RAM_SIZE &&
                    rd32(rdram, stateVa + 0x11Cu) == fr.proxyVa &&
                    rdF32(rdram, stateVa + 0x120u) > 0.0f)
                {
                    cith::stockSyncOnGooDispenserDeposit(rdram, fr.objVa, fr.proxyVa, fr.mode, fr.wasIdle);
                }
            }
        }
    }

    void hook_PLAYERWEAPON_TriggerPickupFromGooBoomDispenser(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // Xbox __wrap_sub_000C51A0: only the stock dispenser update's own output counts; a replayed spawn
        // (pal_goo_stock_spawn) runs past this hook like Xbox's __real call.
        if (ctx->pc == kVa_PLAYERWEAPON_TriggerPickupFromGooBoomDispenser && !cith::stockSyncReplayingGooSpawn() &&
            callerIs(runtime, getRegU32(ctx, 31), kVa_OBJINT_UpdateGooDispenser))
            g_gooOutputFrames.push_back({getRegU32(ctx, 31), getRegU32(ctx, 4)});
        if (g_orig_PLAYERWEAPON_TriggerPickupFromGooBoomDispenser)
            g_orig_PLAYERWEAPON_TriggerPickupFromGooBoomDispenser(rdram, ctx, runtime);
        if (!g_gooOutputFrames.empty() && ctx->pc == g_gooOutputFrames.back().savedRa)
        {
            const HookActorArgFrame fr = g_gooOutputFrames.back();
            g_gooOutputFrames.pop_back();
            cith::stockSyncOnGooDispenserOutput(rdram, fr.actorVa, getRegU32(ctx, 2));
        }
    }

    void hook_PLAYERWEAPON_FireWeapon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYERWEAPON_FireWeapon)
        {
            g_weaponFireFrames.push_back(getRegU32(ctx, 31));
            cith::stockSyncOnWeaponFired(rdram);
        }
        if (g_orig_PLAYERWEAPON_FireWeapon)
            g_orig_PLAYERWEAPON_FireWeapon(rdram, ctx, runtime);
        if (!g_weaponFireFrames.empty() && ctx->pc == g_weaponFireFrames.back())
        {
            g_weaponFireFrames.pop_back();
            if (kVa_PLAYERWEAPON_bCaptureMode != 0u &&
                rd32(rdram, kVa_PLAYERWEAPON_bCaptureMode) == 0u &&
                !cith::stockSyncCanLaunchCarried(rdram))
            {
                wr32(rdram, kVa_PLAYERWEAPON_bCaptureMode, 1u);
            }
        }
    }

    void hook_PLAYER_HurtPlayer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYER_HurtPlayer && cith::stockSyncInterceptCatHurt(rdram))
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_PLAYER_HurtPlayer)
            g_orig_PLAYER_HurtPlayer(rdram, ctx, runtime);
    }

    void hook_PLAYER_HurtPlayer_NO_INVULNERABLE(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYER_HurtPlayer_NO_INVULNERABLE && cith::stockSyncInterceptCatHurt(rdram))
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_PLAYER_HurtPlayer_NO_INVULNERABLE)
            g_orig_PLAYER_HurtPlayer_NO_INVULNERABLE(rdram, ctx, runtime);
    }

    void hook_PLAYER_KillPlayer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYER_KillPlayer && cith::stockSyncInterceptCatKill(rdram))
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_PLAYER_KillPlayer)
            g_orig_PLAYER_KillPlayer(rdram, ctx, runtime);
    }

    void hook_PLAYER_KillPlayer_IMMEDIATE(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYER_KillPlayer_IMMEDIATE && cith::stockSyncInterceptCatKill(rdram))
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_PLAYER_KillPlayer_IMMEDIATE)
            g_orig_PLAYER_KillPlayer_IMMEDIATE(rdram, ctx, runtime);
    }

    void hook_DYNAM_PollDeathHeight(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_DYNAM_PollDeathHeight)
        {
            const int verdict = cith::stockSyncPollFallDeath(rdram);
            if (verdict >= 0)
            {
                setReturnU32(ctx, static_cast<uint32_t>(verdict));
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
        }
        if (g_orig_DYNAM_PollDeathHeight)
            g_orig_DYNAM_PollDeathHeight(rdram, ctx, runtime);
    }

    void hook_DYNAM_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // Xbox __wrap_sub_0007E810: an inactive (bonus spectator/frozen) or Down Cat skips the movement FSM
        // (no gravity, no state changes, no falling-death poll). A Down Cat's bubble flight runs in the collision slot.
        if (ctx->pc == kVa_DYNAM_Update)
        {
            if (cith::stockSyncCatInactive(rdram) || cith::stockSyncDownedCatFloats(rdram))
            {
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            // Co-op revive: a fresh fire/stomp/shield press, never jump or movement (Xbox parity).
            cith::stockSyncPollRevivePad(rdram);
        }
        if (g_orig_DYNAM_Update)
            g_orig_DYNAM_Update(rdram, ctx, runtime);
    }

    // Xbox __wrap_sub_0002D6D0 / __wrap_sub_0002D9F0: both Cat collision passes of
    // UPDATE_PlayerUpdateCollisionAndPlayerDependentUpdate are skipped while inactive (bonus spectator/frozen)
    // and become the bubble flight while Down, so pushes never move an inactive or floating Cat.
    bool floatInCollisionSlot(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t entryVa)
    {
        if (ctx->pc != entryVa || !runtime ||
            !callerIs(runtime, getRegU32(ctx, 31), kVa_UPDATE_PlayerUpdateCollisionAndPlayerDependentUpdate))
            return false;
        if (cith::stockSyncCatInactive(rdram))
        {
            ctx->pc = getRegU32(ctx, 31);
            return true;
        }
        if (!cith::stockSyncDownedCatFloats(rdram))
            return false;
        cith::stockSyncFloatDownedCat(rdram, *runtime);
        ctx->pc = getRegU32(ctx, 31);
        return true;
    }

    void hook_HULLCOL_DoPlayerCollision(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (floatInCollisionSlot(rdram, ctx, runtime, kVa_HULLCOL_DoPlayerCollision))
            return;
        if (g_orig_HULLCOL_DoPlayerCollision)
            g_orig_HULLCOL_DoPlayerCollision(rdram, ctx, runtime);
    }

    void hook_HULLCOL_DoSimplePlayerSwitchCollision(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (floatInCollisionSlot(rdram, ctx, runtime, kVa_HULLCOL_DoSimplePlayerSwitchCollision))
            return;
        if (g_orig_HULLCOL_DoSimplePlayerSwitchCollision)
            g_orig_HULLCOL_DoSimplePlayerSwitchCollision(rdram, ctx, runtime);
    }

    void hook_GOOBALLOON_TriggerTimer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_GOOBALLOON_TriggerTimer &&
            callerIs(runtime, getRegU32(ctx, 31), kVa_GOOBALLOON_Update) &&
            (cith::stockSyncCatInactive(rdram) || cith::stockSyncDownedCatFloats(rdram)))
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_GOOBALLOON_TriggerTimer)
            g_orig_GOOBALLOON_TriggerTimer(rdram, ctx, runtime);
    }

    void hook_MOVEDEVICE_CheckCollision(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_MOVEDEVICE_CheckCollision &&
            (cith::stockSyncCatInactive(rdram) || cith::stockSyncDownedCatFloats(rdram)))
        {
            if (kVa_DYNAMJUMP_bMidAirJumpAvailable != 0u)
                wr32(rdram, kVa_DYNAMJUMP_bMidAirJumpAvailable, 0u);
            if (kVa_MOVEDEVICE_pCollidedWith != 0u)
                wr32(rdram, kVa_MOVEDEVICE_pCollidedWith, 0u);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_MOVEDEVICE_CheckCollision)
            g_orig_MOVEDEVICE_CheckCollision(rdram, ctx, runtime);
    }

    void hook_ROCKET_CheckCollision(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_ROCKET_CheckCollision &&
            (cith::stockSyncCatInactive(rdram) || cith::stockSyncDownedCatFloats(rdram)))
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_ROCKET_CheckCollision)
            g_orig_ROCKET_CheckCollision(rdram, ctx, runtime);
    }

    void hook_HOOKLINE_CheckCollision(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_HOOKLINE_CheckCollision &&
            (cith::stockSyncCatInactive(rdram) || cith::stockSyncDownedCatFloats(rdram)))
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_HOOKLINE_CheckCollision)
            g_orig_HOOKLINE_CheckCollision(rdram, ctx, runtime);
    }

    // Xbox CITH_RailTeleporterUse: stock already checked tube proximity and the Triangle press;
    // a floating Cat waives only the grounded check.
    void hook_TELEPORTER_PollForUseRequest(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_TELEPORTER_PollForUseRequest)
        {
            HookTeleportUseFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            if (kVa_DYNAM_bfFlags != 0u && cith::stockSyncDownedCatFloats(rdram))
            {
                if (pal_bonus_spectating() || pal_pause_cat_frozen())
                {
                    ctx->pc = fr.savedRa;
                    return;
                }
                const uint32_t flags = rd32(rdram, kVa_DYNAM_bfFlags);
                fr.waived = true;
                fr.ground = flags & kCatOnGroundFlag;
                wr32(rdram, kVa_DYNAM_bfFlags, flags | kCatOnGroundFlag);
            }
            g_teleportUseFrames.push_back(fr);
        }
        if (g_orig_TELEPORTER_PollForUseRequest)
            g_orig_TELEPORTER_PollForUseRequest(rdram, ctx, runtime);
        if (!g_teleportUseFrames.empty() && ctx->pc == g_teleportUseFrames.back().savedRa)
        {
            const HookTeleportUseFrame fr = g_teleportUseFrames.back();
            g_teleportUseFrames.pop_back();
            if (fr.waived)
            {
                wr32(rdram, kVa_DYNAM_bfFlags, (rd32(rdram, kVa_DYNAM_bfFlags) & ~kCatOnGroundFlag) | fr.ground);
                if (kVa_TELEPORTER_bActive != 0u && rd32(rdram, kVa_TELEPORTER_bActive))
                    cith::stockSyncReleaseFloatPose(rdram);
            }
        }
    }

    // Object QA room arrival: LEVEL_Init places the Cat at PLAYERPATH_nStartPoint through
    // PLAYERPATH_InitialiseAtStartOfPath (Xbox 0xCB580 called from 0x9B250). A QA warp into another room
    // lands on its target rail node instead.
    void hook_LEVEL_Init(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LEVEL_Init)
            g_levelInitFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_LEVEL_Init)
            g_orig_LEVEL_Init(rdram, ctx, runtime);
        if (!g_levelInitFrames.empty() && ctx->pc == g_levelInitFrames.back())
            g_levelInitFrames.pop_back();
    }

    void hook_PLAYERPATH_InitialiseAtStartOfPath(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYERPATH_InitialiseAtStartOfPath)
        {
            // Xbox TUBE_RELOCATED_RETURN (pal-team-stock.c __wrap_sub_0002D6D0): the tube has set the Cat down at
            // its exit, so the peers snap to the new place instead of sliding there.
            if (callerIs(runtime, getRegU32(ctx, 31), kVa_TELEPORTER_Update))
                pal_player_mark_teleport();
            HookQaSpawnFrame fr{getRegU32(ctx, 31), !g_levelInitFrames.empty() && cith::stockSyncQaEnabled(), {}};
            if (fr.roomSpawn)
                pal_object_qa_room_spawn_begin(&fr.spawn, getRegU32(ctx, 4));
            g_qaSpawnFrames.push_back(fr);
        }
        if (g_orig_PLAYERPATH_InitialiseAtStartOfPath)
            g_orig_PLAYERPATH_InitialiseAtStartOfPath(rdram, ctx, runtime);
        if (!g_qaSpawnFrames.empty() && ctx->pc == g_qaSpawnFrames.back().savedRa)
        {
            const HookQaSpawnFrame fr = g_qaSpawnFrames.back();
            g_qaSpawnFrames.pop_back();
            if (fr.roomSpawn)
                pal_object_qa_room_spawn_end(&fr.spawn, getRegU32(ctx, 2) != 0u);
        }
    }

    // Xbox __wrap_sub_00058960: a rail change-over into the next section has already set the destination
    // and queues the "gw_out.scr" walk-out (begin SCRIPTS_SetGatewayPoints, end SCRIPTS_GatewayLeaveSection).
    // That cutscene can't drive a floating Cat, so run its completion, the normal room loader, directly.
    void hook_SCRIPTS_PlayScriptNamed(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SCRIPTS_PlayScriptNamed && kVa_SCRIPTS_GatewayLeaveSection != 0u &&
            getRegU32(ctx, 7) == kVa_SCRIPTS_GatewayLeaveSection && cith::stockSyncDownedCatFloats(rdram) &&
            !pal_bonus_spectating())
        {
            const uint32_t ra = getRegU32(ctx, 31);
            callGuest4(*runtime, kVa_SCRIPTS_GatewayLeaveSection, 0u);
            setReturnU32(ctx, 0u);
            ctx->pc = ra;
            return;
        }
        if (g_orig_SCRIPTS_PlayScriptNamed)
            g_orig_SCRIPTS_PlayScriptNamed(rdram, ctx, runtime);
    }

    // Xbox observe_finish at the door callback 0x58F30: the authored door is SCRIPTS_LevelLeave (exit 0 -> 1).
    // A pause exit can also write state 1, but never through this callback.
    void hook_SCRIPTS_LevelLeave(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SCRIPTS_LevelLeave)
        {
            const uint32_t exitBefore = (kVa_LEVELEXIT_eExitState != 0u) ? rd32(rdram, kVa_LEVELEXIT_eExitState) : 0u;
            g_levelLeaveFrames.push_back({getRegU32(ctx, 31), exitBefore});
        }
        if (g_orig_SCRIPTS_LevelLeave)
            g_orig_SCRIPTS_LevelLeave(rdram, ctx, runtime);
        if (!g_levelLeaveFrames.empty() && ctx->pc == g_levelLeaveFrames.back().savedRa)
        {
            const HookExitStateFrame fr = g_levelLeaveFrames.back();
            g_levelLeaveFrames.pop_back();
            if (fr.exitBefore == 0u && rd32(rdram, kVa_LEVELEXIT_eExitState) == 1u)
                cith::stockSyncOnLevelExitStart(rdram);
        }
    }

    // Xbox CITH_LevelDoorStep: a Down Cat can use no finish or bonus door; the step is skipped and its
    // prompt flags stay clear (room gateways are not part of this step).
    void hook_LVLEXITDOOR_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LVLEXITDOOR_Update && cith::stockSyncDownCatInGameplay(rdram))
        {
            wr32(rdram, kVa_LVLEXITDOOR_bTextDisplayed, 0u);
            wr32(rdram, kVa_LVLEXITDOOR_bRenderBonusText, 0u);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_LVLEXITDOOR_Update)
            g_orig_LVLEXITDOOR_Update(rdram, ctx, runtime);
    }

    void hook_LVLEXITDOOR_LoadBonusLevel(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LVLEXITDOOR_LoadBonusLevel)
        {
            const uint32_t exitBefore = (kVa_LEVELEXIT_eExitState != 0u) ? rd32(rdram, kVa_LEVELEXIT_eExitState) : 0u;
            g_bonusLoadFrames.push_back({getRegU32(ctx, 31), exitBefore});
        }
        if (g_orig_LVLEXITDOOR_LoadBonusLevel)
            g_orig_LVLEXITDOOR_LoadBonusLevel(rdram, ctx, runtime);
        if (!g_bonusLoadFrames.empty() && ctx->pc == g_bonusLoadFrames.back().savedRa)
        {
            const HookExitStateFrame fr = g_bonusLoadFrames.back();
            g_bonusLoadFrames.pop_back();
            cith::stockSyncOnBonusDoorAccepted(rdram, fr.exitBefore);
        }
    }

    void hook_PLAYER_HurtInBonusLevel(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYER_HurtInBonusLevel && cith::stockSyncInterceptBonusFail(rdram))
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_PLAYER_HurtInBonusLevel)
            g_orig_PLAYER_HurtInBonusLevel(rdram, ctx, runtime);
    }

    void hook_PICKUP_Collect_BonusCrystal(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PICKUP_Collect_BonusCrystal && cith::stockSyncInterceptBonusCrystal(rdram))
        {
            ctx->r[2] = _mm_set_epi64x(0, 1);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_PICKUP_Collect_BonusCrystal)
            g_orig_PICKUP_Collect_BonusCrystal(rdram, ctx, runtime);
    }

    void hook_PICKUP_Collect_BonusCrystalGhost(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PICKUP_Collect_BonusCrystalGhost && cith::stockSyncInterceptBonusCrystalGhost(rdram))
        {
            ctx->r[2] = _mm_set_epi64x(0, 0);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_PICKUP_Collect_BonusCrystalGhost)
            g_orig_PICKUP_Collect_BonusCrystalGhost(rdram, ctx, runtime);
    }

    // Xbox __wrap_sub_0011EE30: the House waiting/walking stick of a guest reads 0 (it walks the host's route).
    struct HookHouseStickFrame
    {
        uint32_t savedRa = 0u, x = 0u, y = 0u;
        bool waiting = false;
    };
    std::vector<HookHouseStickFrame> g_houseStickFrames;
    PS2Runtime::RecompiledFunction g_orig_PAD_GetAnalogXY = nullptr;

    void hook_PAD_GetAnalogXY(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PAD_GetAnalogXY && cith::coopRole() == 2 && getRegU32(ctx, 4) == 0u &&
            getRegU32(ctx, 5) == 0u)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const bool waiting = callerIs(runtime, savedRa, kVa_HUB_HandleWaiting);
            if (waiting || callerIs(runtime, savedRa, kVa_HUB_HandlePadWhilstWalking))
                g_houseStickFrames.push_back({savedRa, getRegU32(ctx, 6), getRegU32(ctx, 7), waiting});
        }
        if (g_orig_PAD_GetAnalogXY)
            g_orig_PAD_GetAnalogXY(rdram, ctx, runtime);
        if (!g_houseStickFrames.empty() && ctx->pc == g_houseStickFrames.back().savedRa)
        {
            const HookHouseStickFrame fr = g_houseStickFrames.back();
            g_houseStickFrames.pop_back();
            if (cith::stockSyncHouseStick(rdram, fr.waiting))
            {
                if (fr.x)
                    wr32(rdram, fr.x, 0u);
                if (fr.y)
                    wr32(rdram, fr.y, 0u);
            }
        }
    }

    void hook_PAD_CheckButtonState(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PAD_CheckButtonState)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const bool isRetry = callerIs(runtime, savedRa, kVa_RETRYBONUS_Update);
            const bool isPauseQuit = !isRetry && callerIs(runtime, savedRa, kVa_PAUSEMENU_QuitHandler);
            const bool isDialogue = !isRetry && !isPauseQuit && callerIs(runtime, savedRa, kVa_COMMS_UpdateTeletyping);
            const bool isSaveInitCancel = !isRetry && !isPauseQuit && !isDialogue && g_skipAutoSavePrompt &&
                                          callerIs(runtime, savedRa, kVa_SAVEGAME_InitialScreen);
            int houseSite = -1;
            if (!isRetry && !isPauseQuit && !isDialogue && !isSaveInitCancel &&
                cith::coopRole() == 2 && getRegU32(ctx, 4) == 0u)
            {
                if (callerIs(runtime, savedRa, kVa_HUB_HandleWaiting))
                    houseSite = static_cast<int>(cith::StockHouseSite::Waiting);
                else if (callerIs(runtime, savedRa, kVa_HUB_HandlePadWhilstWalking))
                    houseSite = static_cast<int>(cith::StockHouseSite::Walking);
                else if (callerIs(runtime, savedRa, kVa_HUB_HandleRequestEnter))
                    houseSite = static_cast<int>(cith::StockHouseSite::Confirm);
            }
            if (isRetry || isPauseQuit || isDialogue || isSaveInitCancel || houseSite >= 0)
                g_padButtonFrames.push_back({savedRa, getRegU32(ctx, 5), isRetry, isPauseQuit,
                                             getRegU32(ctx, 4), getRegU32(ctx, 6), isDialogue,
                                             isSaveInitCancel, houseSite});
        }
        if (g_orig_PAD_CheckButtonState)
            g_orig_PAD_CheckButtonState(rdram, ctx, runtime);
        if (!g_padButtonFrames.empty() && ctx->pc == g_padButtonFrames.back().savedRa)
        {
            const HookPadButtonFrame fr = g_padButtonFrames.back();
            g_padButtonFrames.pop_back();
            int pressed = static_cast<int>(getRegU32(ctx, 2) & 0xFFu);
            if (fr.isRetry && cith::stockSyncOnBonusRetryButton(rdram, fr.btnMask, &pressed))
            {
                ctx->r[2] = _mm_set_epi64x(0, pressed);
            }
            else if (fr.isPauseQuit && g_pauseQuitMouseBtn != 0u && fr.btnMask == g_pauseQuitMouseBtn)
            {
                if (fr.btnMask == 0x40u && cith::stockSyncInterceptBonusPauseQuit(rdram))
                    ctx->r[2] = _mm_set_epi64x(0, 0);
                else
                    ctx->r[2] = _mm_set_epi64x(0, 2);
            }
            else if (fr.isPauseQuit && fr.btnMask == 0x40u && pressed != 0 &&
                     cith::stockSyncInterceptBonusPauseQuit(rdram))
            {
                ctx->r[2] = _mm_set_epi64x(0, 0);
            }
            else if (fr.isDialogue &&
                     cith::stockSyncOnDialogueButton(rdram, fr.port, fr.btnMask, fr.mode, &pressed))
            {
                ctx->r[2] = _mm_set_epi64x(0, pressed);
            }
            else if (fr.isSaveInitCancel && fr.btnMask == 0x10u)
            {
                // Bypass PAD_BlockButtonsUntilReleased / PAD_BlockPad so the skipped auto-save exits immediately.
                ctx->r[2] = _mm_set_epi64x(0, 2);
            }
            else if (fr.houseSite >= 0)
            {
                const int house = cith::stockSyncHouseButton(rdram, static_cast<cith::StockHouseSite>(fr.houseSite),
                                                             fr.btnMask);
                if (house >= 0)
                    ctx->r[2] = _mm_set_epi64x(0, house);
            }
        }
    }

    void hook_BOSS_Init(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOSS_Init)
            g_bossInitFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_BOSS_Init)
            g_orig_BOSS_Init(rdram, ctx, runtime);
        if (!g_bossInitFrames.empty() && ctx->pc == g_bossInitFrames.back())
        {
            g_bossInitFrames.pop_back();
            cith::stockSyncOnBossInit(rdram);
        }
    }

    void hook_COMMS_QueueData(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_COMMS_QueueData)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            PalBossCommsKind kind = PAL_BOSS_COMMS_NONE;
            if (callerIs(runtime, savedRa, kVa_BOSS_TV_Update) ||
                callerIs(runtime, savedRa, kVa_BOSS_COOKER_Update) ||
                callerIs(runtime, savedRa, kVa_BOSS_TOYBOX_Update))
            {
                kind = PAL_BOSS_COMMS_LOSS;
            }
            else if (callerIs(runtime, savedRa, kVa_BOSS_TV_InitStateBeaten) ||
                     callerIs(runtime, savedRa, kVa_BOSS_COOKER_InitStateBeaten) ||
                     callerIs(runtime, savedRa, kVa_BOSS_TOYBOX_InitStateBeaten))
            {
                kind = PAL_BOSS_COMMS_VICTORY;
            }
            else if (callerIs(runtime, savedRa, kVa_BOSS_TV_UpdateStateIntro))
            {
                kind = (savedRa - kVa_BOSS_TV_UpdateStateIntro < 0x200u)
                           ? PAL_BOSS_COMMS_TUTORIAL
                           : PAL_BOSS_COMMS_OPENING;
            }
            else if (callerIs(runtime, savedRa, kVa_BOSS_COOKER_UpdateStateIntro))
            {
                kind = (savedRa - kVa_BOSS_COOKER_UpdateStateIntro < 0x200u)
                           ? PAL_BOSS_COMMS_TUTORIAL
                           : PAL_BOSS_COMMS_OPENING;
            }
            else if (callerIs(runtime, savedRa, kVa_BOSS_TOYBOX_UpdateStateIntro))
            {
                kind = (savedRa - kVa_BOSS_TOYBOX_UpdateStateIntro < 0x200u)
                           ? PAL_BOSS_COMMS_TUTORIAL
                           : PAL_BOSS_COMMS_OPENING;
            }
            if (kind != PAL_BOSS_COMMS_NONE)
            {
                g_bossCommsEnqueueFrames.push_back({savedRa, kind, getRegU32(ctx, 4), getRegU32(ctx, 5),
                                                    getRegU32(ctx, 6), getRegU32(ctx, 7)});
            }
        }
        if (g_orig_COMMS_QueueData)
            g_orig_COMMS_QueueData(rdram, ctx, runtime);
        if (!g_bossCommsEnqueueFrames.empty() && ctx->pc == g_bossCommsEnqueueFrames.back().savedRa)
        {
            const HookBossCommsEnqueueFrame fr = g_bossCommsEnqueueFrames.back();
            g_bossCommsEnqueueFrames.pop_back();
            cith::stockSyncOnBossCommsEnqueue(rdram, fr.kind, fr.text, fr.mode, fr.portrait, fr.audio,
                                              getRegU32(ctx, 2) != 0u);
        }
    }

    void hook_COMMS_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_COMMS_Update)
        {
            HookBossDialogueUpdateFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            fr.closing = cith::stockSyncOnBossDialogueUpdatePre(rdram);
            g_bossDialogueUpdateFrames.push_back(fr);
        }
        if (g_orig_COMMS_Update)
            g_orig_COMMS_Update(rdram, ctx, runtime);
        if (!g_bossDialogueUpdateFrames.empty() && ctx->pc == g_bossDialogueUpdateFrames.back().savedRa)
        {
            const HookBossDialogueUpdateFrame fr = g_bossDialogueUpdateFrames.back();
            g_bossDialogueUpdateFrames.pop_back();
            cith::stockSyncOnBossDialogueUpdatePost(rdram, fr.closing);
        }
    }

    void hook_BOSS_UpdateEx(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOSS_UpdateEx)
        {
            HookBossStepFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            cith::stockSyncOnBossStepPre(rdram, &fr.state);
            g_bossStepFrames.push_back(fr);
        }
        if (g_orig_BOSS_UpdateEx)
            g_orig_BOSS_UpdateEx(rdram, ctx, runtime);
        if (!g_bossStepFrames.empty() && ctx->pc == g_bossStepFrames.back().savedRa)
        {
            const HookBossStepFrame fr = g_bossStepFrames.back();
            g_bossStepFrames.pop_back();
            cith::stockSyncOnBossStepPost(rdram, &fr.state);
        }
    }

    void hook_BOSS_IncrementTargetAngle(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOSS_IncrementTargetAngle)
            cith::stockSyncOnBossSpinAdvancePre(rdram, ctx->f[12]);
        if (g_orig_BOSS_IncrementTargetAngle)
            g_orig_BOSS_IncrementTargetAngle(rdram, ctx, runtime);
    }

    void hook_BOSS_SetToFaceTargetAngle(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOSS_SetToFaceTargetAngle)
            cith::stockSyncOnBossSpinMatrixPre(rdram);
        if (g_orig_BOSS_SetToFaceTargetAngle)
            g_orig_BOSS_SetToFaceTargetAngle(rdram, ctx, runtime);
    }

    void hook_BOSS_WEAPON_UpdateLasers(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOSS_WEAPON_UpdateLasers)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const bool starting = callerIs(runtime, savedRa, kVa_BOSS_WEAPON_TriggerLasers);
            cith::stockSyncOnBossSweepUpdatePre(rdram, ctx->f[12], starting);
        }
        if (g_orig_BOSS_WEAPON_UpdateLasers)
            g_orig_BOSS_WEAPON_UpdateLasers(rdram, ctx, runtime);
    }

    void hook_BOSS_RequestState(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_inStockBossPhaseOrig)
        {
            if (g_orig_BOSS_RequestState)
                g_orig_BOSS_RequestState(rdram, ctx, runtime);
            return;
        }
        if (ctx->pc == kVa_BOSS_RequestState)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            const uint32_t phase = getRegU32(ctx, 4);
            PalBossPhaseCaller caller = PAL_BOSS_CALLER_OTHER;
            if (callerIs(runtime, savedRa, kVa_BOSS_TV_CrabLockHit) ||
                callerIs(runtime, savedRa, kVa_BOSS_COOKER_CrabLockHit) ||
                callerIs(runtime, savedRa, kVa_BOSS_TOYBOX_CrabLockHit))
                caller = PAL_BOSS_CALLER_CRABLOCK_HIT;
            else if (callerIs(runtime, savedRa, kVa_BOSS_TV_UpdateStatePhase1Throw))
                caller = PAL_BOSS_CALLER_PALM1_START;
            else if (callerIs(runtime, savedRa, kVa_BOSS_TOYBOX_UpdateStatePhase1Throw))
                caller = PAL_BOSS_CALLER_PALM3_START;
            else if (callerIs(runtime, savedRa, kVa_BOSS_TV_UpdateStatePhase2Charge))
                caller = PAL_BOSS_CALLER_CLAP_START;
            else if (callerIs(runtime, savedRa, kVa_BOSS_TV_UpdateStatePhase2Fire))
                caller = PAL_BOSS_CALLER_CLAP_IMPACT;
            else if (callerIs(runtime, savedRa, kVa_BOSS_TV_UpdateStatePhase2Wait))
                caller = (phase == 8u) ? PAL_BOSS_CALLER_CLAP_REPEAT
                                       : (phase == 10u ? PAL_BOSS_CALLER_CLAP_END : PAL_BOSS_CALLER_OTHER);

            HookBossPhaseFrame fr{};
            fr.savedRa = savedRa;
            if (!cith::stockSyncOnBossPhasePre(rdram, caller, phase, &fr.state))
            {
                ctx->r[2] = _mm_set_epi64x(0, 1);
                ctx->pc = savedRa;
                return;
            }
            g_bossPhaseFrames.push_back(fr);
        }
        if (g_orig_BOSS_RequestState)
            g_orig_BOSS_RequestState(rdram, ctx, runtime);
        if (!g_bossPhaseFrames.empty() && ctx->pc == g_bossPhaseFrames.back().savedRa)
        {
            const HookBossPhaseFrame fr = g_bossPhaseFrames.back();
            g_bossPhaseFrames.pop_back();
            cith::stockSyncOnBossPhasePost(rdram, &fr.state, getRegU32(ctx, 2) != 0u);
        }
    }

    void hook_BOSS_TV_UpdateStatePhase1Throw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOSS_TV_UpdateStatePhase1Throw && cith::stockSyncInterceptBossPalmWindup(rdram))
        {
            ctx->r[2] = _mm_set_epi64x(0, 0);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_BOSS_TV_UpdateStatePhase1Throw)
            g_orig_BOSS_TV_UpdateStatePhase1Throw(rdram, ctx, runtime);
    }

    void hook_BOSS_TOYBOX_UpdateStatePhase1Throw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOSS_TOYBOX_UpdateStatePhase1Throw && cith::stockSyncInterceptBossPalmWindup(rdram))
        {
            ctx->r[2] = _mm_set_epi64x(0, 0);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_BOSS_TOYBOX_UpdateStatePhase1Throw)
            g_orig_BOSS_TOYBOX_UpdateStatePhase1Throw(rdram, ctx, runtime);
    }

    void hook_BOSS_COOKER_UpdateStatePhase2Fire(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOSS_COOKER_UpdateStatePhase2Fire)
        {
            HookBossBarrageFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            cith::stockSyncOnBossBarragePre(rdram, &fr.state);
            g_bossBarrageFrames.push_back(fr);
        }
        if (g_orig_BOSS_COOKER_UpdateStatePhase2Fire)
            g_orig_BOSS_COOKER_UpdateStatePhase2Fire(rdram, ctx, runtime);
        if (!g_bossBarrageFrames.empty() && ctx->pc == g_bossBarrageFrames.back().savedRa)
        {
            const HookBossBarrageFrame fr = g_bossBarrageFrames.back();
            g_bossBarrageFrames.pop_back();
            cith::stockSyncOnBossBarragePost(rdram, &fr.state);
        }
    }

    void hook_BOSS_WEAPON_UpdatePlayerWeapon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOSS_WEAPON_UpdatePlayerWeapon)
        {
            HookBossProjectileFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            cith::stockSyncOnBossProjectilePre(rdram, &fr.state);
            g_bossProjectileFrames.push_back(fr);
        }
        if (g_orig_BOSS_WEAPON_UpdatePlayerWeapon)
            g_orig_BOSS_WEAPON_UpdatePlayerWeapon(rdram, ctx, runtime);
        if (!g_bossProjectileFrames.empty() && ctx->pc == g_bossProjectileFrames.back().savedRa)
        {
            const HookBossProjectileFrame fr = g_bossProjectileFrames.back();
            g_bossProjectileFrames.pop_back();
            cith::stockSyncOnBossProjectilePost(rdram, &fr.state);
        }
    }

    void hook_BOSS_UpdateHealthContainer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_BOSS_UpdateHealthContainer)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            if (callerIs(runtime, savedRa, kVa_BOSS_UpdateEx))
            {
                HookBossSupplyTickFrame fr{};
                fr.savedRa = savedRa;
                cith::stockSyncOnBossSupplyTickPre(rdram, &fr.state);
                g_bossSupplyTickFrames.push_back(fr);
            }
        }
        if (g_orig_BOSS_UpdateHealthContainer)
            g_orig_BOSS_UpdateHealthContainer(rdram, ctx, runtime);
        if (!g_bossSupplyTickFrames.empty() && ctx->pc == g_bossSupplyTickFrames.back().savedRa)
        {
            const HookBossSupplyTickFrame fr = g_bossSupplyTickFrames.back();
            g_bossSupplyTickFrames.pop_back();
            cith::stockSyncOnBossSupplyTickPost(rdram, &fr.state);
        }
    }

    void hook_SCRIPTS_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SCRIPTS_Update)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            if (callerIs(runtime, savedRa, kVa_UPDATE_PlayerUpdateCollisionAndPlayerDependentUpdate))
            {
                bool catchingUp = false;
                if (!cith::stockSyncOnScriptsUpdatePre(rdram, &catchingUp))
                {
                    ctx->pc = savedRa;
                    return;
                }
                g_scriptsUpdateFrames.push_back({savedRa, catchingUp});
            }
        }
        if (g_orig_SCRIPTS_Update)
            g_orig_SCRIPTS_Update(rdram, ctx, runtime);
        if (!g_scriptsUpdateFrames.empty() && ctx->pc == g_scriptsUpdateFrames.back().savedRa)
        {
            const HookScriptsUpdateFrame fr = g_scriptsUpdateFrames.back();
            g_scriptsUpdateFrames.pop_back();
            cith::stockSyncOnScriptsUpdatePost(rdram, fr.catchingUp);
        }
    }

    // ---- Debug trace for area-load / camera switches (CITH_FLOAT_TRACE) ----
    void hook_COLSWITCH_TriggerByPlayer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_COLSWITCH_TriggerByPlayer && cith::stockSyncFloatTraceEnabled())
        {
            const uint32_t tri = getRegU32(ctx, 4);
            const uint32_t tag = (tri >= 0x00100000u && tri < PS2_RAM_SIZE - 0x10u) ? rd16(rdram, tri + 0xEu) : 0xFFFFu;
            cith::stockSyncFloatTrace("switch hit tri=0x%08X tag=0x%X pathTag=%u %s", tri, tag,
                                      kVa_LEVEL_PathTag ? rd32(rdram, kVa_LEVEL_PathTag) : 0u,
                                      cith::stockSyncFloatSweepActive() ? "(float)" : "(walk)");
        }
        if (g_orig_COLSWITCH_TriggerByPlayer)
            g_orig_COLSWITCH_TriggerByPlayer(rdram, ctx, runtime);
    }

    void hook_LEVEL_SetPathTag(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LEVEL_SetPathTag && cith::stockSyncFloatTraceEnabled())
        {
            const uint32_t before = kVa_LEVEL_PathTag ? rd32(rdram, kVa_LEVEL_PathTag) : 0u;
            const uint32_t tag = getRegU32(ctx, 4);
            if (tag != before)
                cith::stockSyncFloatTrace("path tag %u -> %u (ra=0x%08X)%s", before, tag, getRegU32(ctx, 31),
                                          cith::stockSyncFloatSweepActive() ? " (float)" : "");
        }
        if (g_orig_LEVEL_SetPathTag)
            g_orig_LEVEL_SetPathTag(rdram, ctx, runtime);
    }

    void hook_COLSWITCH_TriggerCallback(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_COLSWITCH_TriggerCallback)
        {
            const uint32_t tag = getRegU32(ctx, 5);
            const bool floating = cith::stockSyncFloatSweepActive();
            cith::stockSyncFloatTrace("switch callback tag=0x%X %s%s", tag, floating ? "(float)" : "(walk)",
                                      floating && tag == kSwitchBurstBubbleTag ? " suppressed" : "");
            // Tag 0x100 is DYNAMBUBBLE_BurstBubble (stock traversal bubble): never let the
            // collision sweep pop the rescue bubble. Other registered switch handlers still run.
            if (floating && tag == kSwitchBurstBubbleTag)
            {
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
        }
        if (ctx->pc == kVa_COLSWITCH_TriggerCallback)
        {
            const uint32_t savedRa = getRegU32(ctx, 31);
            if (callerIs(runtime, savedRa, kVa_SCRIPTS_Update))
                g_colSwitchFrames.push_back({savedRa, cith::stockSyncIsBonusEntryScriptActive(rdram)});
        }
        if (g_orig_COLSWITCH_TriggerCallback)
            g_orig_COLSWITCH_TriggerCallback(rdram, ctx, runtime);
        if (!g_colSwitchFrames.empty() && ctx->pc == g_colSwitchFrames.back().savedRa)
        {
            const HookColSwitchFrame fr = g_colSwitchFrames.back();
            g_colSwitchFrames.pop_back();
            cith::stockSyncOnTriggerActionSwitchPost(rdram, fr.bonusEntry);
        }
    }

    void hook_SCRIPTS_UpdateCamera(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SCRIPTS_UpdateCamera &&
            callerIs(runtime, getRegU32(ctx, 31), kVa_SCRIPTS_Update))
        {
            cith::stockSyncOnScriptCameraUpdatePre(rdram);
        }
        if (g_orig_SCRIPTS_UpdateCamera)
            g_orig_SCRIPTS_UpdateCamera(rdram, ctx, runtime);
    }

    void hook_SAVEGAME_GiveKeyToCat(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SAVEGAME_GiveKeyToCat)
            g_giveKeyFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_SAVEGAME_GiveKeyToCat)
            g_orig_SAVEGAME_GiveKeyToCat(rdram, ctx, runtime);
        if (!g_giveKeyFrames.empty() && ctx->pc == g_giveKeyFrames.back())
        {
            g_giveKeyFrames.pop_back();
            cith::stockSyncOnKeyCollected(rdram);
        }
    }

    void hook_SAVEGAME_PutKeyInDoor(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SAVEGAME_PutKeyInDoor)
            g_putKeyFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_SAVEGAME_PutKeyInDoor)
            g_orig_SAVEGAME_PutKeyInDoor(rdram, ctx, runtime);
        if (!g_putKeyFrames.empty() && ctx->pc == g_putKeyFrames.back())
        {
            g_putKeyFrames.pop_back();
            cith::stockSyncOnKeyToDoor(rdram);
        }
    }

    void hook_LVLEXITDOOR_TransferKeyToDoor(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LVLEXITDOOR_TransferKeyToDoor)
            g_transferKeyFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_LVLEXITDOOR_TransferKeyToDoor)
            g_orig_LVLEXITDOOR_TransferKeyToDoor(rdram, ctx, runtime);
        if (!g_transferKeyFrames.empty() && ctx->pc == g_transferKeyFrames.back())
        {
            g_transferKeyFrames.pop_back();
            cith::stockSyncOnKeyToDoor(rdram);
        }
    }

    void hook_THING_Hit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_THING_Hit)
        {
            const uint32_t thing = getRegU32(ctx, 4);
            g_thingHitFrames.push_back({getRegU32(ctx, 31), thing, cith::stockSyncBeforeThingHit(rdram, thing)});
        }
        if (g_orig_THING_Hit)
            g_orig_THING_Hit(rdram, ctx, runtime);
        if (!g_thingHitFrames.empty() && ctx->pc == g_thingHitFrames.back().savedRa)
        {
            const HookThingHitFrame fr = g_thingHitFrames.back();
            g_thingHitFrames.pop_back();
            cith::stockSyncOnThingHit(rdram, fr.thingVa, fr.heldBefore);
        }
    }

    void hook_THING_Create(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_THING_Create)
            cith::stockSyncBeforeThingCreate(rdram, getRegU32(ctx, 4));
        if (g_orig_THING_Create)
            g_orig_THING_Create(rdram, ctx, runtime);
    }

    HookQuinnFrame captureQuinnFrame(const uint8_t *rdram, uint32_t savedRa)
    {
        HookQuinnFrame fr{};
        fr.savedRa = savedRa;
        fr.storyBefore = (kVa_savegamedata != 0u) ? rd16(rdram, kVa_savegamedata + 0xBCu) : 0u;
        fr.exitBefore = (kVa_LEVELEXIT_eExitState != 0u) ? rd32(rdram, kVa_LEVELEXIT_eExitState) : 0u;
        return fr;
    }

    void hook_QUINN_TriggerCutscene(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // Xbox CITH_QuinnAdvanceStory: Quinn checks the Cat apart from the exit door; a Down Cat is blocked
        // before the scene starts.
        if (ctx->pc == kVa_QUINN_TriggerCutscene && cith::stockSyncCatHeldDown(rdram))
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (ctx->pc == kVa_QUINN_TriggerCutscene)
            g_quinnCutsceneFrames.push_back(captureQuinnFrame(rdram, getRegU32(ctx, 31)));
        if (g_orig_QUINN_TriggerCutscene)
            g_orig_QUINN_TriggerCutscene(rdram, ctx, runtime);
        if (!g_quinnCutsceneFrames.empty() && ctx->pc == g_quinnCutsceneFrames.back().savedRa)
        {
            const HookQuinnFrame fr = g_quinnCutsceneFrames.back();
            g_quinnCutsceneFrames.pop_back();
            cith::stockSyncOnQuinnStoryCheck(rdram, fr.storyBefore, fr.exitBefore);
        }
    }

    void hook_QUINN_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_QUINN_Update)
            g_quinnUpdateFrames.push_back(captureQuinnFrame(rdram, getRegU32(ctx, 31)));
        if (g_orig_QUINN_Update)
            g_orig_QUINN_Update(rdram, ctx, runtime);
        if (!g_quinnUpdateFrames.empty() && ctx->pc == g_quinnUpdateFrames.back().savedRa)
        {
            const HookQuinnFrame fr = g_quinnUpdateFrames.back();
            g_quinnUpdateFrames.pop_back();
            cith::stockSyncOnQuinnStoryCheck(rdram, fr.storyBefore, fr.exitBefore);
        }
    }

    void hook_PAUSEMENU_QuitHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PAUSEMENU_QuitHandler)
        {
            const uint32_t exitBefore = (kVa_LEVELEXIT_eExitState != 0u) ? rd32(rdram, kVa_LEVELEXIT_eExitState) : 0u;
            g_pauseQuitFrames.push_back({getRegU32(ctx, 31), exitBefore});
            g_pauseQuitMouseBtn = 0u;
            const uint32_t menuVa = getRegU32(ctx, 4);
            const uint32_t state = (menuVa >= 0x00100000u && menuVa + 0x20u <= PS2_RAM_SIZE)
                                       ? rd32(rdram, menuVa + 0x14u)
                                       : 0u;
            if (state != 0u && state != 3u && state != 4u)
            {
                cith::NativeMouseInput m{};
                {
                    std::lock_guard<std::mutex> lock(cith::bridge().uiMutex);
                    m = cith::bridge().mouse;
                }
                const bool changed = (menuVa != g_pauseQuitLastMenuVa);
                g_pauseQuitLastMenuVa = menuVa;
                const bool lClick = !changed && m.inViewport && (m.leftClickGen != g_pauseQuitLastLeftGen);
                const bool rClick = !changed && m.inViewport && (m.rightClickGen != g_pauseQuitLastRightGen);
                g_pauseQuitLastLeftGen = m.leftClickGen;
                g_pauseQuitLastRightGen = m.rightClickGen;
                if (rClick)
                {
                    g_pauseQuitMouseBtn = 0x10u; // Triangle / No
                }
                else if (lClick)
                {
                    const auto &sel = g_menuCore.footer_select;
                    const auto &bck = g_menuCore.footer_back;
                    if (sel.valid && m.uiX >= sel.x0 && m.uiX <= sel.x1 && m.uiY >= sel.y0 && m.uiY <= sel.y1)
                        g_pauseQuitMouseBtn = 0x40u;
                    else if (bck.valid && m.uiX >= bck.x0 && m.uiX <= bck.x1 && m.uiY >= bck.y0 && m.uiY <= bck.y1)
                        g_pauseQuitMouseBtn = 0x10u;
                    else if (m.uiY >= 360.0f && m.uiY <= 475.0f)
                    {
                        if (m.uiX >= 12.0f && m.uiX <= 280.0f)
                            g_pauseQuitMouseBtn = 0x40u; // Cross / Yes
                        else if (m.uiX >= 360.0f && m.uiX <= 630.0f)
                            g_pauseQuitMouseBtn = 0x10u; // Triangle / No
                    }
                }
            }
            else
            {
                g_pauseQuitLastMenuVa = 0u;
            }
        }
        if (g_orig_PAUSEMENU_QuitHandler)
            g_orig_PAUSEMENU_QuitHandler(rdram, ctx, runtime);
        if (!g_pauseQuitFrames.empty() && ctx->pc == g_pauseQuitFrames.back().savedRa)
        {
            const HookExitStateFrame fr = g_pauseQuitFrames.back();
            g_pauseQuitFrames.pop_back();
            g_pauseQuitMouseBtn = 0u;
            cith::stockSyncOnPauseQuitCheck(rdram, fr.exitBefore);
        }
    }

    void hook_LVLEXIT_LevelExitControl(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LVLEXIT_LevelExitControl)
        {
            cith::stockSyncBeforeLevelExitControl(rdram);
            g_lvlExitCtrlFrames.push_back(getRegU32(ctx, 31));
        }
        if (g_orig_LVLEXIT_LevelExitControl)
            g_orig_LVLEXIT_LevelExitControl(rdram, ctx, runtime);
        if (!g_lvlExitCtrlFrames.empty() && ctx->pc == g_lvlExitCtrlFrames.back())
        {
            g_lvlExitCtrlFrames.pop_back();
            cith::stockSyncOnLevelExitControl(rdram);
        }
    }

    void hook_PLAYERWEAPON_HandleEnemyPickupCollisions(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYERWEAPON_HandleEnemyPickupCollisions)
        {
            if (cith::stockSyncSkipBubblePickupScan(rdram))
            {
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            HookPickupCollisionFrame fr{};
            fr.savedRa = getRegU32(ctx, 31);
            if (kVa_PLAYERWEAPON_EnemyPickups != 0u)
            {
                for (unsigned i = 0u; i < 12u; ++i)
                {
                    const uint32_t slotVa = kVa_PLAYERWEAPON_EnemyPickups + i * 0x230u;
                    fr.wasActive[i] = rdF32(rdram, slotVa + 0x1D4u) > 0.0f;
                }
            }
            g_pickupColFrames.push_back(fr);
        }
        if (g_orig_PLAYERWEAPON_HandleEnemyPickupCollisions)
            g_orig_PLAYERWEAPON_HandleEnemyPickupCollisions(rdram, ctx, runtime);
        if (!g_pickupColFrames.empty() && ctx->pc == g_pickupColFrames.back().savedRa)
        {
            const HookPickupCollisionFrame fr = g_pickupColFrames.back();
            g_pickupColFrames.pop_back();
            if (kVa_PLAYERWEAPON_EnemyPickups != 0u)
            {
                for (unsigned i = 0u; i < 12u; ++i)
                {
                    if (!fr.wasActive[i])
                        continue;
                    const uint32_t slotVa = kVa_PLAYERWEAPON_EnemyPickups + i * 0x230u;
                    if (!(rdF32(rdram, slotVa + 0x1D4u) > 0.0f))
                        cith::stockSyncOnPickupSlotCollected(rdram, slotVa);
                }
            }
        }
    }

    void hook_PLAYERWEAPON_Render(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYERWEAPON_Render)
            g_weaponRenderFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_PLAYERWEAPON_Render)
            g_orig_PLAYERWEAPON_Render(rdram, ctx, runtime);
        if (!g_weaponRenderFrames.empty() && ctx->pc == g_weaponRenderFrames.back())
        {
            g_weaponRenderFrames.pop_back();
            if (runtime)
                cith::stockSyncAfterPlayerWeaponRender(rdram, *runtime);
        }
    }

    void hook_PLAYERWEAPON_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYERWEAPON_Update)
            g_weaponUpdateFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_PLAYERWEAPON_Update)
            g_orig_PLAYERWEAPON_Update(rdram, ctx, runtime);
        if (!g_weaponUpdateFrames.empty() && ctx->pc == g_weaponUpdateFrames.back())
        {
            g_weaponUpdateFrames.pop_back();
            cith::stockSyncAfterPlayerWeaponUpdate(rdram);
        }
    }

    void hook_PLAYERWEAPON_RenderBubbles(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PLAYERWEAPON_RenderBubbles)
        {
            const uint32_t drawCtx = (kVa_RENDERCONTEXT_uCurrentContext != 0u)
                                         ? rd32(rdram, kVa_RENDERCONTEXT_uCurrentContext)
                                         : 0u;
            g_weaponBubblesFrames.push_back({getRegU32(ctx, 31), drawCtx});
            cithGlGsSetCaptureBubbleTexture(true);
        }
        if (g_orig_PLAYERWEAPON_RenderBubbles)
            g_orig_PLAYERWEAPON_RenderBubbles(rdram, ctx, runtime);
        if (!g_weaponBubblesFrames.empty() && ctx->pc == g_weaponBubblesFrames.back().savedRa)
        {
            const HookRenderBubblesFrame fr = g_weaponBubblesFrames.back();
            g_weaponBubblesFrames.pop_back();
            if (runtime && kVa_SPDMA_StartDMA != 0u)
                callGuest4(*runtime, kVa_SPDMA_StartDMA, 0u);
            cithGlGsSetCaptureBubbleTexture(false);
            if (runtime)
                cith::stockSyncAfterRenderBubbles(rdram, *runtime, fr.drawCtx, callGuestPtrFloat3);
        }
    }

    void hook_SHADOW_Render(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SHADOW_Render)
            g_shadowRenderFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_SHADOW_Render)
            g_orig_SHADOW_Render(rdram, ctx, runtime);
        if (!g_shadowRenderFrames.empty() && ctx->pc == g_shadowRenderFrames.back())
        {
            g_shadowRenderFrames.pop_back();
            // SHADOW_Render renders into FBP 0x1E0 (TBP0 0x3C00 == BLIT Slot 1 @ 0x000F0000),
            // leaving nTextureInfo[1] pointing at the texture whose VRAM was overwritten.
            if (runtime && kVa_SPDMA_StartDMA != 0u)
                callGuest4(*runtime, kVa_SPDMA_StartDMA, 0u);
            if (kVa_nTextureInfo != 0u)
                wr32(rdram, kVa_nTextureInfo + 4u, 0u);
        }
    }

    bool saveUiHit(const std::array<SaveUiRect, 4> &rects, int count, float x, float y)
    {
        for (int i = 0; i < count; ++i)
        {
            const SaveUiRect &r = rects[static_cast<size_t>(i)];
            if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1)
                return true;
        }
        return false;
    }

    // Mouse on the save/load screens: hovering a slot selects it, a click on a slot or on a confirming prompt
    // presses Cross, a click on a back/cancel/no prompt or a right click presses Triangle (Escape there).
    void processSaveUiMouse(uint8_t *rdram)
    {
        cith::NativeMouseInput m{};
        {
            std::lock_guard<std::mutex> lock(cith::bridge().uiMutex);
            m = cith::bridge().mouse;
        }
        const bool moved = m.moveGen != g_saveUi.lastMoveGen;
        const bool left = m.leftClickGen != g_saveUi.lastLeftGen;
        const bool right = m.rightClickGen != g_saveUi.lastRightGen;
        g_saveUi.lastMoveGen = m.moveGen;
        g_saveUi.lastLeftGen = m.leftClickGen;
        g_saveUi.lastRightGen = m.rightClickGen;
        if (!g_saveUi.gensSynced)
        {
            g_saveUi.gensSynced = true; // clicks from before the screen opened do not count
            return;
        }
        if (cith::bridge().displayPanelActive.load(std::memory_order_acquire) ||
            cith::bridge().modalInputActive.load(std::memory_order_acquire) || !m.inViewport)
            return;

        int slot = -1;
        for (int i = 0; i < g_saveUi.slotCount; ++i)
        {
            const SaveUiRect &r = g_saveUi.slots[static_cast<size_t>(i)];
            if (m.uiX >= r.x0 && m.uiX < r.x1 && m.uiY >= r.y0 && m.uiY < r.y1)
                slot = i;
        }
        if (slot >= 0 && (moved || left) && kVa_SAVEGAME_SelectedSlot != 0u &&
            rd16(rdram, kVa_SAVEGAME_SelectedSlot) != static_cast<uint16_t>(slot))
            wr16(rdram, kVa_SAVEGAME_SelectedSlot, static_cast<uint16_t>(slot));

        if (left)
        {
            if (slot >= 0 || saveUiHit(g_saveUi.confirm, g_saveUi.confirmCount, m.uiX, m.uiY))
                cith::bridge().nativeMouseConfirmPulse.store(true, std::memory_order_release);
            else if (saveUiHit(g_saveUi.back, g_saveUi.backCount, m.uiX, m.uiY))
                cith::bridge().nativeMouseBackPulse.store(true, std::memory_order_release);
        }
        else if (right)
        {
            cith::bridge().nativeMouseBackPulse.store(true, std::memory_order_release);
        }
    }

    void hook_SAVEGAME_Update(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool entry = ctx->pc == kVa_SAVEGAME_Update;
        if (entry)
        {
            const uint64_t padSeq = cith::bridge().guestPadPollSeq.load(std::memory_order_relaxed);
            g_saveUpdateFrameSeq.store(padSeq + 1u, std::memory_order_relaxed);
            syncUiContextFlags(rdram);
            g_saveUi.recording = SaveUiHit::None;
            g_saveUi.slotCount = g_saveUi.confirmCount = g_saveUi.backCount = 0;
            g_saveUpdateFrames.push_back(getRegU32(ctx, 31));
        }
        if (g_orig_SAVEGAME_Update)
            g_orig_SAVEGAME_Update(rdram, ctx, runtime);
        if (!g_saveUpdateFrames.empty() && ctx->pc == g_saveUpdateFrames.back())
        {
            g_saveUpdateFrames.pop_back();
            g_saveUi.recording = SaveUiHit::None;
            processSaveUiMouse(rdram);
        }
    }

    // The automatic save prompt after a level is SAVEGAME_Init called from LVLLOAD_LoadWithFloatingCat (the
    // pause menu's save opens the same screen from elsewhere and is never skipped).
    bool calledFromLevelLoad(PS2Runtime *runtime, uint32_t ra)
    {
        return kVa_LVLLOAD_LoadWithFloatingCat != 0u && callerIs(runtime, ra, kVa_LVLLOAD_LoadWithFloatingCat);
    }

    void hook_SAVEGAME_Init(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SAVEGAME_Init)
            g_skipAutoSavePrompt = calledFromLevelLoad(runtime, getRegU32(ctx, 31)) && cith::stockSyncSkipGuestAutoSave();
        if (g_orig_SAVEGAME_Init)
            g_orig_SAVEGAME_Init(rdram, ctx, runtime);
    }

    // Primary 1:1 Xbox-style guest auto-save skip: LVLLOAD_LoadWithFloatingCat reads
    // SAVEGAME_bAlwaysShowCompletionCutscene right after SAVEGAME_CalculatePercentageComplete and
    // skips SAVEGAME_Init entirely when it is non-zero (no state 7 flash, no cancel SFX).
    // hook_PAD_Update restores the original value once the load loop begins.
    void hook_SAVEGAME_CalculatePercentageComplete(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SAVEGAME_CalculatePercentageComplete &&
            calledFromLevelLoad(runtime, getRegU32(ctx, 31)) &&
            cith::stockSyncSkipGuestAutoSave() &&
            kVa_SAVEGAME_bAlwaysShowCompletionCutscene != 0u)
        {
            if (!g_savedAutoSaveSuppressFlag)
            {
                g_savedAutoSaveSuppressVal = rd32(rdram, kVa_SAVEGAME_bAlwaysShowCompletionCutscene);
                g_savedAutoSaveSuppressFlag = true;
            }
            wr32(rdram, kVa_SAVEGAME_bAlwaysShowCompletionCutscene, 1u);
        }
        if (g_orig_SAVEGAME_CalculatePercentageComplete)
            g_orig_SAVEGAME_CalculatePercentageComplete(rdram, ctx, runtime);
    }

    // Belt-and-suspenders: if SAVEGAME_InitialScreen is ever reached from a skipped automatic prompt,
    // hook_PAD_CheckButtonState returns Triangle (2) directly until GAMESTATE leaves state 7.
    std::vector<uint32_t> g_saveInitScreenFrames;

    void hook_SAVEGAME_InitialScreen(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SAVEGAME_InitialScreen && g_skipAutoSavePrompt)
            g_saveInitScreenFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_SAVEGAME_InitialScreen)
            g_orig_SAVEGAME_InitialScreen(rdram, ctx, runtime);
        if (!g_saveInitScreenFrames.empty() && ctx->pc == g_saveInitScreenFrames.back())
        {
            g_saveInitScreenFrames.pop_back();
            uint32_t fsmState = 0u;
            if (kVa_GAMESTATE_pFSM != 0u)
            {
                const uint32_t fsm = rd32(rdram, kVa_GAMESTATE_pFSM);
                if (fsm >= 0x00100000u && fsm + 0x10u <= PS2_RAM_SIZE)
                    fsmState = rd32(rdram, fsm + 0x0Cu);
            }
            if (fsmState != 7u)
                g_skipAutoSavePrompt = false;
        }
    }

    void hook_SAVEGAME_InitLoadedTree(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_SAVEGAME_InitLoadedTree)
            g_initLoadedTreeFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_SAVEGAME_InitLoadedTree)
            g_orig_SAVEGAME_InitLoadedTree(rdram, ctx, runtime);
        if (!g_initLoadedTreeFrames.empty() && ctx->pc == g_initLoadedTreeFrames.back())
        {
            g_initLoadedTreeFrames.pop_back();
            // Publish the actually loaded save tree for Guests entering from the Frontend Load menu.
            if (pal_net_role() == 1 && kVa_MAIN_uCurLevel != 0u && rd32(rdram, kVa_MAIN_uCurLevel) == 0u)
            {
                cith::stockSyncPublishCampaignNow(rdram);
                cith::coopPublishFrontendStart(2u);
            }
        }
    }

    void hook_HUB_Init(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_HUB_Init && runtime &&
            cith::coopRole() == 2 && cith::coopGuestStartMode() != 1u)
        {
            // Ensure the Host's loaded save flags (including Quinn intro completion) are applied
            // to guest RAM before HUB_Init decides whether to play the New Game intro cutscene.
            cith::stockSyncPullCampaignBeforeLevelLoad(rdram, *runtime);
        }
        if (g_orig_HUB_Init)
            g_orig_HUB_Init(rdram, ctx, runtime);
    }

    void hook_HUB_UpdateStates(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_HUB_UpdateStates)
        {
            if (cith::stockSyncWorldFrozen(rdram))
            {
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            g_hubUpdateFrames.push_back(getRegU32(ctx, 31));
            cith::stockSyncBeforeHubUpdate(rdram);
        }
        if (g_orig_HUB_UpdateStates)
            g_orig_HUB_UpdateStates(rdram, ctx, runtime);
        if (!g_hubUpdateFrames.empty() && ctx->pc == g_hubUpdateFrames.back() && runtime)
        {
            g_hubUpdateFrames.pop_back();
            cith::stockSyncOnHubUpdate(rdram, *runtime);
        }
    }

    void processGalleryUiMouse(uint8_t *rdram, PS2Runtime *runtime, uint32_t menuVa)
    {
        if (kVa_HUB_GALLERY_eState == 0u || kVa_HUB_GALLERY_nActiveItem == 0u || kVa_HUB_GALLERY_Items == 0u)
            return;

        cith::NativeMouseInput m{};
        {
            std::lock_guard<std::mutex> lock(cith::bridge().uiMutex);
            m = cith::bridge().mouse;
        }
        const uint32_t gState = rd32(rdram, kVa_HUB_GALLERY_eState);
        const uint32_t menuState = (menuVa >= 0x00100000u && menuVa + 0x18u <= PS2_RAM_SIZE)
                                       ? rd32(rdram, menuVa + 0x14u)
                                       : 0u;
        const uint64_t nowMs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        if (!g_galleryUi.gensSynced || (nowMs - g_galleryUi.lastCallMs) > 250u || gState != g_galleryUi.lastState)
        {
            g_galleryUi.lastMoveGen = m.moveGen;
            g_galleryUi.lastLeftGen = m.leftClickGen;
            g_galleryUi.lastRightGen = m.rightClickGen;
            g_galleryUi.lastState = gState;
            g_galleryUi.lastCallMs = nowMs;
            g_galleryUi.gensSynced = true;
            return;
        }
        const bool moved = m.moveGen != g_galleryUi.lastMoveGen;
        const bool left = m.leftClickGen != g_galleryUi.lastLeftGen;
        const bool right = m.rightClickGen != g_galleryUi.lastRightGen;
        g_galleryUi.lastMoveGen = m.moveGen;
        g_galleryUi.lastLeftGen = m.leftClickGen;
        g_galleryUi.lastRightGen = m.rightClickGen;
        g_galleryUi.lastCallMs = nowMs;

        if (cith::bridge().displayPanelActive.load(std::memory_order_acquire) ||
            cith::bridge().modalInputActive.load(std::memory_order_acquire) || !m.inViewport)
            return;

        auto findGallerySlot = [&](float px, float py) -> int
        {
            int best = -1;
            float bestD2 = 1e30f;
            for (int i = 0; i < 40; ++i)
            {
                const uint32_t va = kVa_HUB_GALLERY_Items + static_cast<uint32_t>(i) * 12u;
                float gx = 0.0f, gy = 0.0f;
                std::memcpy(&gx, rdram + (va & PS2_RAM_MASK), 4);
                std::memcpy(&gy, rdram + ((va + 4u) & PS2_RAM_MASK), 4);
                const float dx = px - gx;
                const float dy = py - gy;
                if (std::fabs(dx) <= 30.0f && std::fabs(dy) <= 30.0f)
                {
                    const float d2 = dx * dx + dy * dy;
                    if (d2 < bestD2)
                    {
                        bestD2 = d2;
                        best = i;
                    }
                }
            }
            return best;
        };

        if (gState == 0u && menuState == 1u)
        {
            if (moved)
            {
                const int slot = findGallerySlot(m.uiX, m.uiY);
                if (slot >= 0 && rd32(rdram, kVa_HUB_GALLERY_nActiveItem) != static_cast<uint32_t>(slot))
                {
                    wr32(rdram, kVa_HUB_GALLERY_nActiveItem, static_cast<uint32_t>(slot));
                    if (runtime && kVa_PAUSEMENU_PlayMenuMoveSFX != 0u)
                        callGuest4(*runtime, kVa_PAUSEMENU_PlayMenuMoveSFX, 0u);
                }
            }
            if (left)
            {
                const float cx = m.leftClickInViewport ? m.leftClickUiX : m.uiX;
                const float cy = m.leftClickInViewport ? m.leftClickUiY : m.uiY;
                const int slot = findGallerySlot(cx, cy);
                if (slot >= 0)
                {
                    wr32(rdram, kVa_HUB_GALLERY_nActiveItem, static_cast<uint32_t>(slot));
                    cith::bridge().nativeMouseConfirmPulse.store(true, std::memory_order_release);
                }
                else if (cy >= 400.0f && cy < 500.0f && cx >= 20.0f && cx < 210.0f)
                {
                    cith::bridge().nativeMouseConfirmPulse.store(true, std::memory_order_release);
                }
                else if (cy >= 400.0f && cy < 500.0f && cx >= 380.0f && cx < 625.0f)
                {
                    cith::bridge().nativeMouseBackPulse.store(true, std::memory_order_release);
                }
            }
            else if (right)
            {
                cith::bridge().nativeMouseBackPulse.store(true, std::memory_order_release);
            }
        }
        else if (gState == 2u)
        {
            if (left || right)
                cith::bridge().nativeMouseBackPulse.store(true, std::memory_order_release);
        }
    }

    void hook_HUB_GalleryHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_HUB_GalleryHandler)
        {
            syncUiContextFlags(rdram);
            processGalleryUiMouse(rdram, runtime, getRegU32(ctx, 4));
        }
        if (g_orig_HUB_GalleryHandler)
            g_orig_HUB_GalleryHandler(rdram, ctx, runtime);
    }

    void hook_HUB_GalleryRender(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_HUB_GalleryRender)
            g_galleryRenderFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_HUB_GalleryRender)
            g_orig_HUB_GalleryRender(rdram, ctx, runtime);
        if (!g_galleryRenderFrames.empty() && ctx->pc == g_galleryRenderFrames.back())
            g_galleryRenderFrames.pop_back();
    }



    // ---- Co-op 3D Cat, Material Shader & Depth-Buffered 3D Nametag Hooks ----
    void hook_PLAYER_Render(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        cith::coopOnPlayerRender(rdram, ctx, runtime, g_orig_PLAYER_Render, callGuest4);
    }

    void hook_ANIM_Render(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        cith::coopOnAnimRender(rdram, ctx, runtime, g_orig_ANIM_Render);
    }

    void hook_ANIM_RenderListItem(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        cith::coopOnAnimRenderListItem(rdram, ctx, runtime, g_orig_ANIM_RenderListItem, callGuest4);
    }

    void hook_FRACTAL_LIGHTENING_Render(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_FRACTAL_LIGHTENING_Render)
            g_fractalFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_FRACTAL_LIGHTENING_Render)
            g_orig_FRACTAL_LIGHTENING_Render(rdram, ctx, runtime);
        if (!g_fractalFrames.empty() && ctx->pc == g_fractalFrames.back())
        {
            const uint32_t savedRa = g_fractalFrames.back();
            g_fractalFrames.pop_back();
            cith::coopAfterSpritesRender(rdram, runtime, callGuest4);
            // RENDER_MainRender skips MENU_Render in the pause row right after this call; draw the
            // guest's overlay menu in its place so its strings land in this frame's STRING_RenderStrings.
            if (runtime && kVa_MENU_Render != 0u && callerIs(runtime, savedRa, kVa_RENDER_MainRender) &&
                cith::stockSyncGuestPauseOverlay(rdram))
                callGuest4(*runtime, kVa_MENU_Render, 0u);
        }
    }

    void hook_FRONTEND_BuildMenu(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_FRONTEND_BuildMenu)
            g_feBuildFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_FRONTEND_BuildMenu)
            g_orig_FRONTEND_BuildMenu(rdram, ctx, runtime);
        if (!g_feBuildFrames.empty() && ctx->pc == g_feBuildFrames.back())
        {
            g_feBuildFrames.pop_back();
            patchFrontendMenuTree(rdram);
        }
    }

    void hook_PAUSEMENU_BuildMenu(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PAUSEMENU_BuildMenu)
            g_pmBuildFrames.push_back(getRegU32(ctx, 31));
        if (g_orig_PAUSEMENU_BuildMenu)
            g_orig_PAUSEMENU_BuildMenu(rdram, ctx, runtime);
        if (!g_pmBuildFrames.empty() && ctx->pc == g_pmBuildFrames.back())
        {
            g_pmBuildFrames.pop_back();
            patchPauseMenuTree(rdram);
        }
    }

    void hook_FRONTEND_RenderMenu(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_FRONTEND_RenderMenu)
        {
            const uint32_t menuVa = getRegU32(ctx, 4);
            const bool nicknameModal = (g_profileMenuVa != 0u && g_profileMenuVa != g_feStockLoadMenuVa &&
                                        pal_nickname_editing() && menuVa == g_profileMenuVa);
            const bool addrModal = (g_addressEditorActive && menuVa == g_feLobbyMenuVa);
            const bool browserModal = pal_online_browser_active();
            const bool hostModal = pal_online_host_modal_active();
            const bool guestModal = pal_online_guest_lobby_active();
            const bool suppress = nicknameModal || addrModal || browserModal || hostModal || guestModal;
            g_feRenderMenuFrames.push_back(HookFeRenderMenuFrame{getRegU32(ctx, 31), suppress, g_suppressStockMenuStrings});
            if (suppress)
                g_suppressStockMenuStrings = true;
        }
        if (g_orig_FRONTEND_RenderMenu)
            g_orig_FRONTEND_RenderMenu(rdram, ctx, runtime);
        if (!g_feRenderMenuFrames.empty() && ctx->pc == g_feRenderMenuFrames.back().savedRa)
        {
            const HookFeRenderMenuFrame f = g_feRenderMenuFrames.back();
            g_feRenderMenuFrames.pop_back();
            if (f.suppress)
                g_suppressStockMenuStrings = f.prevSuppress;
        }
    }

    void hook_PAUSEMENU_Render(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PAUSEMENU_Render &&
            ((g_pauseOwnsProfileEditor && pal_nickname_editing()) ||
             (g_pauseOwnsLobbySettings && pal_online_lobby_settings_active())))
        {
            const uint32_t menuVa = getRegU32(ctx, 4);
            if (menuVa != 0u && menuVa == g_pmRootMenuVa && rd32(rdram, menuVa + 0x14u) == 1u)
            {
                // Keep native Pause dark fade + "Paused" title, hide rows and footer while editing profile!
                const uint8_t savedCount = rdram[(menuVa + 0x04u) & PS2_RAM_MASK];
                wr8(rdram, menuVa + 0x04u, 0u);
                wr32(rdram, menuVa + 0x14u, 0u);
                if (g_orig_PAUSEMENU_Render)
                    g_orig_PAUSEMENU_Render(rdram, ctx, runtime);
                wr32(rdram, menuVa + 0x14u, 1u);
                wr8(rdram, menuVa + 0x04u, savedCount);
                return;
            }
        }
        if (g_orig_PAUSEMENU_Render)
            g_orig_PAUSEMENU_Render(rdram, ctx, runtime);
    }

    void hook_FRONTEND_UpdateLoadState(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc != kVa_FRONTEND_UpdateLoadState || g_feStockLoadMenuVa == 0u ||
            rd32(rdram, g_feStockLoadMenuVa + 0x30u) != g_feHostMenuVa)
        {
            if (g_orig_FRONTEND_UpdateLoadState)
                g_orig_FRONTEND_UpdateLoadState(rdram, ctx, runtime);
            return;
        }

        g_loadProfileDrawPending = false;
        if (runtime)
            cith::coopPollSessionAttachment(rdram, runtime);

        if (pal_online_host_modal_active())
        {
            syncModalInputFlag();
            pal_online_host_modal_tick();
            float clickX = 0.0f, clickY = 0.0f;
            if (takeMpLeftClick(kMpHostModalScreen, clickX, clickY))
                pal_online_host_modal_click(clickX, clickY);
            if (takeMpRightClick(kMpHostModalScreen, clickX, clickY))
                pal_online_host_modal_right_click(clickX, clickY);
            bool online = false;
            const int res = pal_online_host_modal_take_result(&online);
            if (res != 0)
            {
                syncModalInputFlag();
                if (res > 0)
                {
                    pal_net_set_host_online_enabled(online);
                    g_hostChoice = HostChoice::WaitLoad;
                    if (pal_net_role() != 1)
                        pal_lobby_action(PAL_LOBBY_HOST, 0);
                    if (runtime)
                        cith::coopPollSessionAttachment(rdram, runtime);
                    if (pal_lobby_has_session() && runtime)
                        onCoopHostReady(rdram, runtime);
                }
                else
                {
                    g_hostChoice = HostChoice::Idle;
                }
            }
            g_loadProfileDrawPending = false;
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_hostChoice == HostChoice::WaitLoad)
        {
            if (hostFailed())
                g_hostChoice = HostChoice::Idle;
            ctx->pc = getRegU32(ctx, 31);
            return;
        }

        const bool slotsReady = (kVa_FRONTEND_LoadState != 0u && rd32(rdram, kVa_FRONTEND_LoadState) == 0u) &&
                                (kVa_SAVEGAME_CurrentState != 0u && rd32(rdram, kVa_SAVEGAME_CurrentState) == 1u) &&
                                pal_nickname_available();
        if (!slotsReady && g_profileMenuVa == g_feStockLoadMenuVa)
            closeProfileEditor();

        if (slotsReady)
        {
            g_loadProfileDrawPending = true;
            if (g_profileMenuVa != g_feStockLoadMenuVa)
            {
                if (takeMpClickIn(g_feStockLoadMenuVa, PAL_LOAD_PROFILE_X, PAL_LOAD_PROFILE_Y,
                                  PAL_LOAD_PROFILE_X + PAL_LOAD_PROFILE_WIDTH,
                                  PAL_LOAD_PROFILE_Y + PAL_LOAD_PROFILE_HEIGHT))
                {
                    openProfileEditor(g_feStockLoadMenuVa, false);
                    ctx->pc = getRegU32(ctx, 31);
                    return;
                }
            }
            if (handleFrontendProfileInput(g_feStockLoadMenuVa, false, true))
            {
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            handleNativeMenuEnhancements(rdram, runtime, g_feStockLoadMenuVa);
        }

        if (g_orig_FRONTEND_UpdateLoadState)
            g_orig_FRONTEND_UpdateLoadState(rdram, ctx, runtime);
    }

    void hook_FRONTEND_LoadGameClick(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_FRONTEND_LoadGameClick)
        {
            if (g_feStockLoadMenuVa != 0u &&
                rd32(rdram, g_feStockLoadMenuVa + 0x30u) == g_feHostMenuVa &&
                !pal_lobby_has_session() && pal_lobby_available())
            {
                const uint16_t sel = rd16(rdram, g_feStockLoadMenuVa + 0x06u);
                const int32_t slot = static_cast<int16_t>(sel);
                if (slot >= 0 && slot < 8 && kVa_SAVEGAME_AllSlotsMainData != 0u &&
                    rd32(rdram, kVa_SAVEGAME_AllSlotsMainData + static_cast<uint32_t>(slot) * 0xA0u + 4u) == 0x6Bu)
                {
                    g_pendingLoadSlot = sel;
                    if (!pal_online_host_modal_active())
                    {
                        g_hostModalIsLoad = true;
                        pal_online_host_modal_open();
                        syncModalInputFlag();
                    }
                    ctx->pc = getRegU32(ctx, 31);
                    return;
                }
            }
            g_feLoadClickFrames.push_back(getRegU32(ctx, 31));
        }
        if (g_orig_FRONTEND_LoadGameClick)
            g_orig_FRONTEND_LoadGameClick(rdram, ctx, runtime);
        if (!g_feLoadClickFrames.empty() && ctx->pc == g_feLoadClickFrames.back())
            g_feLoadClickFrames.pop_back();
    }

    void hook_FRONTEND_HandleMenu(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_FRONTEND_HandleMenu)
        {
            if (kVa_DO_DEMO != 0u)
                wr32(rdram, kVa_DO_DEMO, 0u);
            if (kVa_PADCAPTURE_uStatus != 0u)
                wr32(rdram, kVa_PADCAPTURE_uStatus + 4u, 0u);
            const uint32_t menuVa = getRegU32(ctx, 4);
            const bool wasGuestLobbyActive = pal_online_guest_lobby_active();
            if (g_feMainMenuVa != 0u && runtime)
                cith::coopPollSessionAttachment(rdram, runtime);

            if (menuVa == g_feLobbyMenuVa || menuVa == g_feResultsMenuVa || menuVa == g_feHostMenuVa)
                updateMultiplayerPanelState(rdram, menuVa);
            g_prevInputMenuVa = menuVa;

            if (g_hostChoice == HostChoice::WaitNew && menuVa == g_feHostMenuVa)
            {
                ctx->pc = getRegU32(ctx, 31);
                return;
            }

            // Guest attached in lobby: show shared Connected Lobby modal until host enters a level or guest disconnects
            if (cith::coopRole() == 2 && pal_lobby_has_session() &&
                (kVa_LEVELEXIT_eExitState == 0u || rd32(rdram, kVa_LEVELEXIT_eExitState) == 0u) &&
                !cith::coopGuestFrontendEntering())
            {
                closeProfileEditor();
                closeAddressEditor();
                if (pal_online_browser_active())
                    pal_online_browser_close();
                if (!pal_online_guest_lobby_active())
                    pal_online_guest_lobby_open();
                syncModalInputFlag();
                float clickX = 0.0f, clickY = 0.0f;
                if (takeMpLeftClick(kMpGuestLobbyScreen, clickX, clickY))
                    pal_online_guest_lobby_click(clickX, clickY);
                if (!pal_online_guest_lobby_tick())
                {
                    if (pal_net_role() == 0)
                        cith::coopLeaveToMenu();
                    syncModalInputFlag();
                }
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            if (pal_online_guest_lobby_active())
            {
                pal_online_guest_lobby_close();
                syncModalInputFlag();
            }
            else if (wasGuestLobbyActive)
            {
                syncModalInputFlag();
            }

            const bool profileAvail = (g_feMainMenuVa != 0u && pal_nickname_available());
            const bool onLobbyField = (profileAvail && menuVa == g_feLobbyMenuVa);
            const bool joinPicker = (profileAvail &&
                                     (menuVa == g_feLobbyMenuVa || menuVa == g_feResultsMenuVa) &&
                                     pal_nickname_join_pending());

            if (g_addressEditorActive && menuVa != g_feLobbyMenuVa)
                closeAddressEditor();
            if (joinPicker && g_addressEditorActive)
                pal_join_address_suspend();

            if (handleFrontendProfileInput(menuVa, joinPicker,
                                           onLobbyField && !g_addressEditorActive &&
                                               !pal_online_browser_active() && !pal_online_host_modal_active()))
            {
                ctx->pc = getRegU32(ctx, 31);
                return;
            }

            if (pal_online_host_modal_active())
            {
                syncModalInputFlag();
                pal_online_host_modal_tick();
                float clickX = 0.0f, clickY = 0.0f;
                if (takeMpLeftClick(kMpHostModalScreen, clickX, clickY))
                    pal_online_host_modal_click(clickX, clickY);
                if (takeMpRightClick(kMpHostModalScreen, clickX, clickY))
                    pal_online_host_modal_right_click(clickX, clickY);
                bool online = false;
                const int res = pal_online_host_modal_take_result(&online);
                if (res != 0)
                {
                    syncModalInputFlag();
                    if (res > 0)
                    {
                        pal_net_set_host_online_enabled(online);
                        g_hostChoice = g_hostModalIsLoad ? HostChoice::WaitLoad : HostChoice::WaitNew;
                        if (pal_net_role() != 1)
                            pal_lobby_action(PAL_LOBBY_HOST, 0);
                        if (runtime)
                            cith::coopPollSessionAttachment(rdram, runtime);
                        if (pal_lobby_has_session() && runtime)
                            onCoopHostReady(rdram, runtime);
                    }
                    else
                    {
                        g_hostChoice = HostChoice::Idle;
                    }
                }
                ctx->pc = getRegU32(ctx, 31);
                return;
            }

            if (pal_online_browser_active())
            {
                syncModalInputFlag();
                float clickX = 0.0f, clickY = 0.0f;
                if (takeMpLeftClick(kMpBrowserScreen, clickX, clickY))
                    pal_online_browser_click(clickX, clickY);
                (void)pal_online_browser_tick();
                syncModalInputFlag();
                ctx->pc = getRegU32(ctx, 31);
                return;
            }

            if (menuVa == g_feHostMenuVa && pal_net_role() == 1)
            {
                float clickX = 0.0f, clickY = 0.0f;
                if (takeMpLeftClick(g_feHostMenuVa, clickX, clickY) &&
                    pal_online_room_bar_click(370.0f, 16.0f, clickX, clickY))
                {
                    ctx->pc = getRegU32(ctx, 31);
                    return;
                }
            }

            if (g_addressEditorActive)
            {
                syncModalInputFlag();
                float clickX = 0.0f, clickY = 0.0f;
                if (takeMpLeftClick(kMpAddressEditorScreen, clickX, clickY))
                    pal_join_address_click(clickX, clickY);
                if (!pal_join_address_tick())
                    closeAddressEditor();
                ctx->pc = getRegU32(ctx, 31);
                return;
            }

            // Click on Co-op Nickname summary card at (420, 366) opens Edit Profile (only when no modal is active)
            if (onLobbyField && !g_addressEditorActive && g_profileMenuVa == 0u && !joinPicker)
            {
                if (takeMpClickIn(menuVa, kLobbyNameX - static_cast<float>(PAL_NICKNAME_WIDTH) * 0.5f,
                                  kLobbyNameY - static_cast<float>(PAL_NICKNAME_HEIGHT) * 0.5f,
                                  kLobbyNameX + static_cast<float>(PAL_NICKNAME_WIDTH) * 0.5f, kLobbyNameY + 38.0f))
                {
                    openProfileEditor(menuVa, false);
                    ctx->pc = getRegU32(ctx, 31);
                    return;
                }
            }

            if (menuVa != 0u)
                handleNativeMenuEnhancements(rdram, runtime, menuVa);
        }
        if (g_orig_FRONTEND_HandleMenu)
            g_orig_FRONTEND_HandleMenu(rdram, ctx, runtime);
    }

    void hook_PAUSEMENU_HandleMenu(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PAUSEMENU_HandleMenu)
        {
            g_saveUpdateFrameSeq.store(0u, std::memory_order_relaxed);
            syncUiContextFlags(rdram);
            const uint32_t menuVa = getRegU32(ctx, 4);

            // Dynamically reveal/hide "Edit Profile" and "Lobby Settings" rows on Pause Root
            if (g_pmEditProfileRowVa != 0u)
            {
                const bool showEdit = cith::coopIsSessionActive() && pal_nickname_available();
                wr32(rdram, g_pmEditProfileRowVa + 0x04u, showEdit ? 0u : kRowHidden);
            }
            if (g_pmLobbySettingsRowVa != 0u)
            {
                wr32(rdram, g_pmLobbySettingsRowVa + 0x04u, pal_net_role() == 1 ? 0u : kRowHidden);
            }
            applyGuestPauseRowHiding(rdram);

            if (g_pauseOwnsProfileEditor && menuVa != g_pmRootMenuVa)
                cancelPauseProfileEditor();
            if (g_pauseOwnsLobbySettings && menuVa != g_pmRootMenuVa)
            {
                pal_online_lobby_settings_close();
                g_pauseOwnsLobbySettings = false;
                syncModalInputFlag();
            }

            // The host's stock pause blocks in LVLLOAD_PauseMenuScreen, so RENDER_MainRender (which ticks the
            // lobby) does not run. Tick it here: a colour saved in Edit Profile is applied and shown at once.
            if (cith::coopIsSessionActive())
                pal_net_lobby_tick();

            if (g_pauseOwnsLobbySettings && menuVa == g_pmRootMenuVa)
            {
                syncModalInputFlag();
                float clickX = 0.0f, clickY = 0.0f;
                if (takeMpLeftClick(kMpLobbySettingsScreen, clickX, clickY))
                    pal_online_lobby_settings_click(clickX, clickY);
                if (takeMpRightClick(kMpLobbySettingsScreen, clickX, clickY))
                    pal_online_lobby_settings_right_click(clickX, clickY);
                if (!pal_online_lobby_settings_tick())
                {
                    g_pauseOwnsLobbySettings = false;
                    syncModalInputFlag();
                }
                ctx->pc = getRegU32(ctx, 31);
                return;
            }

            if (menuVa == g_pmRootMenuVa && !g_pauseOwnsProfileEditor && !g_pauseOwnsLobbySettings && pal_net_role() == 1)
            {
                float clickX = 0.0f, clickY = 0.0f;
                if (takeMpLeftClick(g_pmRootMenuVa, clickX, clickY) &&
                    pal_online_room_bar_click(370.0f, 16.0f, clickX, clickY))
                {
                    ctx->pc = getRegU32(ctx, 31);
                    return;
                }
            }

            if (g_pauseOwnsProfileEditor && menuVa == g_pmRootMenuVa)
            {
                if (pal_nickname_editing())
                {
                    syncModalInputFlag();
                    float clickX = 0.0f, clickY = 0.0f;
                    if (takeMpLeftClick(kMpProfileEditorScreen, clickX, clickY))
                    {
                        pal_nickname_action_click(clickX - static_cast<float>(PAL_PROFILE_X),
                                                  clickY - static_cast<float>(PAL_PROFILE_Y));
                    }
                }
                const bool consumed = pal_nickname_tick();
                if (!pal_nickname_editing())
                    syncModalInputFlag();
                if (consumed)
                {
                    ctx->pc = getRegU32(ctx, 31);
                    return;
                }
                g_pauseOwnsProfileEditor = false;
                syncModalInputFlag();
            }

            if (menuVa != 0u)
                handleNativeMenuEnhancements(rdram, runtime, menuVa);
        }
        if (g_orig_PAUSEMENU_HandleMenu)
            g_orig_PAUSEMENU_HandleMenu(rdram, ctx, runtime);
    }

    void hook_FRONTEND_Render(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_FRONTEND_Render && runtime)
        {
            if (kVa_DO_DEMO != 0u)
                wr32(rdram, kVa_DO_DEMO, 0u);
            if (kVa_PADCAPTURE_uStatus != 0u)
                wr32(rdram, kVa_PADCAPTURE_uStatus + 4u, 0u);
            g_frontendRenderedThisFrame = true;
            cith::bridge().inFmv.store(false, std::memory_order_relaxed);
            cith::bridge().inFrontend.store(true, std::memory_order_relaxed);
            cith::bridge().frontendFrameStamp.fetch_add(1u, std::memory_order_relaxed);
            cith::coopOnFrontendFrame(rdram, runtime, callGuest4);
            cith::stockSyncOnFrontendFrame(rdram);
            const bool modalSuppress =
                (g_profileMenuVa != 0u && g_profileMenuVa != g_feStockLoadMenuVa && pal_nickname_editing()) ||
                g_addressEditorActive || pal_online_browser_active() ||
                pal_online_host_modal_active() || pal_online_guest_lobby_active();
            g_feRenderFrames.push_back(HookFeRenderMenuFrame{getRegU32(ctx, 31), modalSuppress, g_suppressStockMenuStrings});
            if (modalSuppress)
                g_suppressStockMenuStrings = true;
        }
        if (g_orig_FRONTEND_Render)
            g_orig_FRONTEND_Render(rdram, ctx, runtime);
        if (!g_feRenderFrames.empty() && ctx->pc == g_feRenderFrames.back().savedRa)
        {
            const HookFeRenderMenuFrame f = g_feRenderFrames.back();
            g_feRenderFrames.pop_back();
            if (f.suppress)
                g_suppressStockMenuStrings = f.prevSuppress;
        }
    }

    void hook_FRONTEND_StartUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_FRONTEND_StartUpdate)
            cith::bridge().titleFrameStamp.fetch_add(1u, std::memory_order_relaxed);
        if (g_orig_FRONTEND_StartUpdate)
            g_orig_FRONTEND_StartUpdate(rdram, ctx, runtime);
    }

    void hook_SoundInitCommon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                              uint32_t entryVa, PS2Runtime::RecompiledFunction origFn)
    {
        if (ctx->pc == entryVa)
            g_soundInitFrames.push_back(getRegU32(ctx, 31));
        if (origFn)
            origFn(rdram, ctx, runtime);
        if (!g_soundInitFrames.empty() && ctx->pc == g_soundInitFrames.back())
        {
            g_soundInitFrames.pop_back();
            cith::bridge().soundMenuActive.store(true, std::memory_order_relaxed);
            g_suppressVolumeSave = true;
            writeSavedVolumesToGuest(rdram, runtime, false);
            g_suppressVolumeSave = false;
        }
    }

    void hook_SoundExitCommon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                              uint32_t entryVa, PS2Runtime::RecompiledFunction origFn)
    {
        if (ctx->pc == entryVa)
        {
            g_soundExitFrames.push_back(getRegU32(ctx, 31));
            cith::bridge().soundMenuActive.store(false, std::memory_order_relaxed);
            g_menuCore.dragging_master = false;
            g_menuCore.master_slider.visible = false;
        }
        if (origFn)
            origFn(rdram, ctx, runtime);
        if (!g_soundExitFrames.empty() && ctx->pc == g_soundExitFrames.back())
        {
            g_soundExitFrames.pop_back();
            cith::saveSettings();
        }
    }

    void hook_PAUSEMENU_SoundInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hook_SoundInitCommon(rdram, ctx, runtime, kVa_PAUSEMENU_SoundInit, g_orig_PAUSEMENU_SoundInit);
    }
    void hook_PAUSEMENU_SoundExit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hook_SoundExitCommon(rdram, ctx, runtime, kVa_PAUSEMENU_SoundExit, g_orig_PAUSEMENU_SoundExit);
    }
    void hook_FRONTEND_SoundInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hook_SoundInitCommon(rdram, ctx, runtime, kVa_FRONTEND_SoundInit, g_orig_FRONTEND_SoundInit);
    }
    void hook_FRONTEND_SoundExit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hook_SoundExitCommon(rdram, ctx, runtime, kVa_FRONTEND_SoundExit, g_orig_FRONTEND_SoundExit);
    }

    void hook_ScreenAlignInitCommon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                                    uint32_t entryVa, PS2Runtime::RecompiledFunction origFn)
    {
        if (ctx->pc == entryVa)
            g_dispInitFrames.push_back(getRegU32(ctx, 31));
        if (origFn)
            origFn(rdram, ctx, runtime);
        if (!g_dispInitFrames.empty() && ctx->pc == g_dispInitFrames.back())
        {
            g_dispInitFrames.pop_back();
            displaySyncDraft();
            cith::bridge().displayPanelActive.store(true, std::memory_order_release);
        }
    }

    void hook_ScreenAlignExitCommon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                                    uint32_t entryVa, PS2Runtime::RecompiledFunction origFn)
    {
        if (ctx->pc == entryVa)
        {
            g_dispExitFrames.push_back(getRegU32(ctx, 31));
            g_disp.open = false;
            g_disp.wantReturn = false;
            cith::bridge().displayPanelActive.store(false, std::memory_order_release);
        }
        if (origFn)
            origFn(rdram, ctx, runtime);
        if (!g_dispExitFrames.empty() && ctx->pc == g_dispExitFrames.back())
            g_dispExitFrames.pop_back();
    }

    void hook_ScreenAlignHandlerCommon(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime,
                                       uint32_t entryVa, PS2Runtime::RecompiledFunction origFn)
    {
        if (ctx->pc == entryVa)
        {
            const uint32_t menuPtr = getRegU32(ctx, 4);
            if (menuPtr >= 0x00100000u && menuPtr < PS2_RAM_SIZE - 0x40u)
            {
                const uint32_t state = rd32(rdram, menuPtr + 0x14u);
                if (state == 1u || state == 2u)
                {
                    tickDisplayPanelNative();
                    if (g_disp.wantReturn)
                    {
                        g_disp.wantReturn = false;
                        cith::bridge().displayPanelActive.store(false, std::memory_order_release);
                        const uint32_t parentMenu = rd32(rdram, menuPtr + 0x30u);
                        wr32(rdram, menuPtr + 0x14u, 3u);
                        wr32(rdram, menuPtr + 0x18u, 1u);
                        wr32(rdram, menuPtr + 0x2Cu, parentMenu);
                        if (runtime && kVa_PAUSEMENU_PlayCancelSFX != 0u)
                            callGuest4(*runtime, kVa_PAUSEMENU_PlayCancelSFX, 0u);
                    }
                    ctx->pc = getRegU32(ctx, 31);
                    return;
                }
            }
        }
        if (origFn)
            origFn(rdram, ctx, runtime);
    }

    void hook_PAUSEMENU_ScreenAlignInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hook_ScreenAlignInitCommon(rdram, ctx, runtime, kVa_PAUSEMENU_ScreenAlignInit, g_orig_PAUSEMENU_ScreenAlignInit);
    }
    void hook_PAUSEMENU_ScreenAlignExit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hook_ScreenAlignExitCommon(rdram, ctx, runtime, kVa_PAUSEMENU_ScreenAlignExit, g_orig_PAUSEMENU_ScreenAlignExit);
    }
    void hook_PAUSEMENU_ScreenAlignHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hook_ScreenAlignHandlerCommon(rdram, ctx, runtime, kVa_PAUSEMENU_ScreenAlignHandler, g_orig_PAUSEMENU_ScreenAlignHandler);
    }
    void hook_PAUSEMENU_ScreenAlignRender(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_PAUSEMENU_ScreenAlignRender)
        {
            if (runtime && kVa_MENU_RenderFade != 0u)
                callGuest4(*runtime, kVa_MENU_RenderFade, 0u);
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_PAUSEMENU_ScreenAlignRender)
            g_orig_PAUSEMENU_ScreenAlignRender(rdram, ctx, runtime);
    }

    void hook_FRONTEND_ScreenAlignInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hook_ScreenAlignInitCommon(rdram, ctx, runtime, kVa_FRONTEND_ScreenAlignInit, g_orig_FRONTEND_ScreenAlignInit);
    }
    void hook_FRONTEND_ScreenAlignExit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hook_ScreenAlignExitCommon(rdram, ctx, runtime, kVa_FRONTEND_ScreenAlignExit, g_orig_FRONTEND_ScreenAlignExit);
    }
    void hook_FRONTEND_ScreenAlignHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        hook_ScreenAlignHandlerCommon(rdram, ctx, runtime, kVa_FRONTEND_ScreenAlignHandler, g_orig_FRONTEND_ScreenAlignHandler);
    }
    void hook_FRONTEND_ScreenAlignRender(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_FRONTEND_ScreenAlignRender)
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (g_orig_FRONTEND_ScreenAlignRender)
            g_orig_FRONTEND_ScreenAlignRender(rdram, ctx, runtime);
    }

    // Xbox __wrap_sub_00076860: apply the bonus spectator (or object QA) camera right after
    // CAMERA_GenerateMatrix computes this frame's camera inside RENDER_BuildMatrices.
    void hook_CAMERA_GenerateMatrix(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_CAMERA_GenerateMatrix &&
            callerIs(runtime, getRegU32(ctx, 31), kVa_RENDER_BuildMatrices))
        {
            g_cameraGenFrames.push_back(getRegU32(ctx, 31));
        }
        if (g_orig_CAMERA_GenerateMatrix)
            g_orig_CAMERA_GenerateMatrix(rdram, ctx, runtime);
        if (!g_cameraGenFrames.empty() && ctx->pc == g_cameraGenFrames.back())
        {
            g_cameraGenFrames.pop_back();
            cith::coopBeginMainRenderCamera(rdram);
            if (!cith::coopSpectatorCameraActive())
                pal_object_qa_camera_begin();
        }
    }

    void hook_RENDER_MainRender(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_RENDER_MainRender && runtime)
        {
            ++g_mainRenderSeq;
            g_skipAutoSavePrompt = false;
            cith::bridge().inFmv.store(false, std::memory_order_relaxed);
            syncUiContextFlags(rdram);
            if (cith::bridge().pendingVolumeApply.exchange(false, std::memory_order_acq_rel))
            {
                g_suppressVolumeSave = true;
                writeSavedVolumesToGuest(rdram, runtime, true);
                g_suppressVolumeSave = false;
            }
            cith::coopOnMainRender(rdram, runtime, callGuest4);
            cith::stockSyncOnMainRender(rdram, *runtime);
            g_mainRenderFrames.push_back(getRegU32(ctx, 31));
            if (kVa_CAMERA_GenerateMatrix == 0u)
            {
                cith::coopBeginMainRenderCamera(rdram);
                if (!cith::coopSpectatorCameraActive())
                    pal_object_qa_camera_begin();
            }
        }
        if (g_orig_RENDER_MainRender)
            g_orig_RENDER_MainRender(rdram, ctx, runtime);
        if (!g_mainRenderFrames.empty() && ctx->pc == g_mainRenderFrames.back())
        {
            g_mainRenderFrames.pop_back();
            pal_object_qa_camera_end();
            cith::coopEndMainRenderCamera(rdram);
        }
    }

    int g_bootLevelOverride = -1;
    bool g_bootLevelApplied = false;

    void hook_LVLLOAD_Loading(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kVa_LVLLOAD_Loading)
        {
            g_skipAutoSavePrompt = false;
            clearFrontendMenuVas();
            closeProfileEditor();
            closeAddressEditor();
            pal_online_guest_lobby_close();
            cancelPauseProfileEditor();
            if (g_bootLevelOverride >= 0 && !g_bootLevelApplied)
            {
                g_bootLevelApplied = true;
                wr32(rdram, kVa_MAIN_uCurLevel, static_cast<uint32_t>(g_bootLevelOverride));
                std::fprintf(stderr, "[cith] BOOT_LEVEL: set MAIN_uCurLevel=%d before LVLLOAD_Loading\n", g_bootLevelOverride);
                std::fflush(stderr);
            }
            if (kVa_MAIN_uCurLevel != 0u)
                cith::bridge().inFrontend.store(rd32(rdram, kVa_MAIN_uCurLevel) == 0u, std::memory_order_relaxed);
            if (runtime)
                cith::stockSyncPullCampaignBeforeLevelLoad(rdram, *runtime);
        }
        if (g_orig_LVLLOAD_Loading)
            g_orig_LVLLOAD_Loading(rdram, ctx, runtime);
    }

    void hookWrap(PS2Runtime &rt, uint32_t va, PS2Runtime::RecompiledFunction &origOut, PS2Runtime::RecompiledFunction hookFn, uint32_t maxScanBytes = 0x8000u)
    {
        if (va == 0u)
            return;
        origOut = rt.lookupFunction(va);
        if (!origOut)
            return;
        // Replace both entry VA and every sparse JAL resume PC belonging to origOut
        // so eeCheckpointDue() / WaitSema resumes inside the function still run hookFn teardown.
        for (uint32_t pc = va; pc < va + maxScanBytes; pc += 4u)
        {
            if (!rt.hasFunction(pc))
                continue;
            const auto cur = rt.lookupFunction(pc);
            if (cur != origOut && cur != hookFn)
            {
                if (pc > va)
                    break;
                continue;
            }
            rt.replaceFunction(pc, hookFn);
        }
    }

    void applyCithPs2Overrides(PS2Runtime &runtime)
    {
        cith_menu_core_init(&g_menuCore);
        cith::coopInit();
        cith::stockSyncInit(runtime.memory().getRDRAM(), &runtime, callGuest4, callGuest7, callGuestFloat1,
                            callGuestArgsFloatRet, callBossPhaseOrig, callSwapListsOrig);
        cith::objectQaInit(runtime.memory().getRDRAM(), &runtime, callGuest4);
        cith::coopSetHostReadyCallback(onCoopHostReady);
        std::fprintf(stderr, "[cith] Applying binary-neutral overrides (serial=%s)\n", kSerial);
        if (kVa_IOMTM_InitFastload != 0u)
            runtime.replaceFunction(kVa_IOMTM_InitFastload, hook_IOMTM_InitFastload);
        if (kVa_eofread != 0u)
            runtime.replaceFunction(kVa_eofread, hook_eofread);

        // Register native menu callback targets (dispatched via guest JALR)
        runtime.registerFunction(kFnVa_ConfirmExit, cb_ConfirmExit);
        runtime.registerFunction(kFnVa_SoundDefaults, cb_SoundDefaults);
        runtime.registerFunction(kFnVa_MpHostNew, cb_MpHostNew);
        runtime.registerFunction(kFnVa_MpDirectIp, cb_MpDirectIp);
        runtime.registerFunction(kFnVa_MpJoinLan0 + 0x00u, [](uint8_t *r, R5900Context *c, PS2Runtime *rt) { cb_MpJoinLan(r, c, rt, 0u); });
        runtime.registerFunction(kFnVa_MpJoinLan0 + 0x10u, [](uint8_t *r, R5900Context *c, PS2Runtime *rt) { cb_MpJoinLan(r, c, rt, 1u); });
        runtime.registerFunction(kFnVa_MpJoinLan0 + 0x20u, [](uint8_t *r, R5900Context *c, PS2Runtime *rt) { cb_MpJoinLan(r, c, rt, 2u); });
        runtime.registerFunction(kFnVa_PauseEditProfile, cb_PauseEditProfile);
        runtime.registerFunction(kFnVa_FeOpenBrowser, cb_FeOpenBrowser);
        runtime.registerFunction(kFnVa_PauseLobbySettings, cb_PauseLobbySettings);
        runtime.registerFunction(kFnVa_SelectLang0 + 0x00u, [](uint8_t *r, R5900Context *c, PS2Runtime *rt) { cb_SelectLanguage(r, c, rt, 0); });
        runtime.registerFunction(kFnVa_SelectLang0 + 0x10u, [](uint8_t *r, R5900Context *c, PS2Runtime *rt) { cb_SelectLanguage(r, c, rt, 1); });
        runtime.registerFunction(kFnVa_SelectLang0 + 0x20u, [](uint8_t *r, R5900Context *c, PS2Runtime *rt) { cb_SelectLanguage(r, c, rt, 2); });
        runtime.registerFunction(kFnVa_SelectLang0 + 0x30u, [](uint8_t *r, R5900Context *c, PS2Runtime *rt) { cb_SelectLanguage(r, c, rt, 3); });
        runtime.registerFunction(kFnVa_SelectLang0 + 0x40u, [](uint8_t *r, R5900Context *c, PS2Runtime *rt) { cb_SelectLanguage(r, c, rt, 4); });

        const char *skipFmv = std::getenv("CITH_PS2_SKIP_FMV");
        if (skipFmv && skipFmv[0] == '1')
        {
            if (kVa_FMV_PlayFullScreen != 0u)
                runtime.replaceFunction(kVa_FMV_PlayFullScreen, hook_FMV_Skip);
            if (kVa_FMV_PlayFullScreenQuit != 0u)
                runtime.replaceFunction(kVa_FMV_PlayFullScreenQuit, hook_FMV_Skip);
        }
        else
        {
            hookWrap(runtime, kVa_FMV_PlayFullScreen, g_orig_FMV_PlayFullScreen, hook_FMV_AspectWrap);
            hookWrap(runtime, kVa_FMV_PlayFullScreenQuit, g_orig_FMV_PlayFullScreenQuit, hook_FMV_AspectWrap);
            hookWrap(runtime, kVa_FMV_PlayExclusive, g_orig_FMV_PlayExclusive, hook_FMV_PlayExclusive);
            if (cith::fmv::nativeEnabled() && kVa_FMV_State != 0u && kVa_GetDisplayAddress != 0u)
            {
                hookWrap(runtime, kVa_FMV_Play, g_orig_FMV_Play, hook_FMV_Play);
                hookWrap(runtime, kVa_FMV_Render, g_orig_FMV_Render, hook_FMV_Render);
                hookWrap(runtime, kVa_fmv_playpss_close, g_orig_fmv_playpss_close, hook_fmv_playpss_close);
                hookWrap(runtime, kVa_sceMpegIsEnd, g_orig_sceMpegIsEnd, hook_sceMpegIsEnd);
            }
        }

        hookWrap(runtime, kVa_LANGSEL_SelectLanguage, g_orig_LANGSEL_SelectLanguage, hook_LANGSEL_SelectLanguage);
        hookWrap(runtime, kVa_LANGSEL_Exit, g_orig_LANGSEL_Exit, hook_LANGSEL_Exit);
        hookWrap(runtime, kVa_PAD_Update, g_orig_PAD_Update, hook_PAD_Update);
        hookWrap(runtime, kVa_MTRX_C_MakeFrustum, g_orig_MTRX_C_MakeFrustum, hook_MTRX_C_MakeFrustum);
        hookWrap(runtime, kVa_HUD_SetupAnimRenderState, g_orig_HUD_SetupAnimRenderState, hook_HUD_SetupAnimRenderState);
        hookWrap(runtime, kVa_HUD_RenderSprite, g_orig_HUD_RenderSprite, hook_HUD_RenderSprite);
        hookWrap(runtime, kVa_HUD_RenderString, g_orig_HUD_RenderString, hook_HUD_RenderString);
        hookWrap(runtime, kVa_HUDPICKUP_RenderEmitter, g_orig_HUDPICKUP_RenderEmitter, hook_HUDPICKUP_RenderEmitter);
        hookWrap(runtime, kVa_BOSS_RenderBossHealth, g_orig_BOSS_RenderBossHealth, hook_BOSS_RenderBossHealth);
        hookWrap(runtime, kVa_COMMS_Render, g_orig_COMMS_Render, hook_COMMS_Render);
        hookWrap(runtime, kVa_VU1OBJECT_UploadProjectionMatrix, g_orig_VU1OBJECT_UploadProjectionMatrix, hook_VU1OBJECT_UploadProjectionMatrix);
        hookWrap(runtime, kVa_PLAYER_Render, g_orig_PLAYER_Render, hook_PLAYER_Render);
        hookWrap(runtime, kVa_ANIM_Render, g_orig_ANIM_Render, hook_ANIM_Render);
        hookWrap(runtime, kVa_ANIM_RenderListItem, g_orig_ANIM_RenderListItem, hook_ANIM_RenderListItem);
        hookWrap(runtime, kVa_FRACTAL_LIGHTENING_Render, g_orig_FRACTAL_LIGHTENING_Render, hook_FRACTAL_LIGHTENING_Render);
        if (kVa_TIMER_clock != 0u)
            runtime.replaceFunction(kVa_TIMER_clock, hook_TIMER_clock);
        hookWrap(runtime, kVa_AUDIO_Initialise, g_orig_AUDIO_Initialise, hook_AUDIO_Initialise);
        hookWrap(runtime, kVa_AUDIO_SetUserVolume, g_orig_AUDIO_SetUserVolume, hook_AUDIO_SetUserVolume);
        hookWrap(runtime, kVa_LSTRINGS_GetStringWithDefine, g_orig_LSTRINGS_GetStringWithDefine, hook_LSTRINGS_GetStringWithDefine);
        hookWrap(runtime, kVa_LSTRINGS_GetStringFromBlock, g_orig_LSTRINGS_GetStringFromBlock, hook_LSTRINGS_GetStringFromBlock);
        hookWrap(runtime, kVa_STRING_ClearBuffer, g_orig_STRING_ClearBuffer, hook_STRING_ClearBuffer);
        hookWrap(runtime, kVa_STRING_GetStringWidth, g_orig_STRING_GetStringWidth, hook_STRING_GetStringWidth);
        hookWrap(runtime, kVa_STRING_AddStringEx, g_orig_STRING_AddStringEx, hook_STRING_AddStringEx);
        hookWrap(runtime, kVa_STRING_SetupFont, g_orig_STRING_SetupFont, hook_STRING_SetupFont);
        hookWrap(runtime, kVa_STRING_RenderStrings, g_orig_STRING_RenderStrings, hook_STRING_RenderStrings);
        hookWrap(runtime, kVa_STRING_RenderString, g_orig_STRING_RenderString, hook_STRING_RenderString);
        hookWrap(runtime, kVa_RENDER_MainRender, g_orig_RENDER_MainRender, hook_RENDER_MainRender);
        hookWrap(runtime, kVa_EFFECTS_StartFadeToWhite, g_orig_EFFECTS_StartFadeToWhite, hook_EFFECTS_StartFadeToWhite);
        hookWrap(runtime, kVa_AUDIO_FadeDown, g_orig_AUDIO_FadeDown, hook_AUDIO_FadeDown);
        hookWrap(runtime, kVa_AUDIO_ResumeAfterPauseMenu, g_orig_AUDIO_ResumeAfterPauseMenu, hook_AUDIO_ResumeAfterPauseMenu);
        hookWrap(runtime, kVa_UPDATE_MenuUpdate, g_orig_UPDATE_MenuUpdate, hook_UPDATE_MenuUpdate);
        hookWrap(runtime, kVa_LVLLOAD_Loading, g_orig_LVLLOAD_Loading, hook_LVLLOAD_Loading);

        hookWrap(runtime, kVa_UPDATE_WorldUpdateBeforePlayer, g_orig_UPDATE_WorldUpdateBeforePlayer, hook_UPDATE_WorldUpdateBeforePlayer);
        hookWrap(runtime, kVa_PLAYER_Update, g_orig_PLAYER_Update, hook_PLAYER_Update);
        hookWrap(runtime, kVa_CREATION_PlaceObjects, g_orig_CREATION_PlaceObjects, hook_CREATION_PlaceObjects);
        hookWrap(runtime, kVa_PICKUP_Collect, g_orig_PICKUP_Collect, hook_PICKUP_Collect);
        hookWrap(runtime, kVa_PICKUP_Collect_Magic, g_orig_PICKUP_Collect_Magic, hook_PICKUP_Collect_Magic);
        hookWrap(runtime, kVa_PICKUP_Create, g_orig_PICKUP_Create, hook_PICKUP_Create);
        hookWrap(runtime, kVa_PICKUP_Collect_Life, g_orig_PICKUP_Collect_Life, hook_PICKUP_Collect_Life);
        hookWrap(runtime, kVa_PICKUP_Collect_ClapperBoard, g_orig_PICKUP_Collect_ClapperBoard, hook_PICKUP_Collect_ClapperBoard);
        hookWrap(runtime, kVa_PICKUP_Collect_Restart, g_orig_PICKUP_Collect_Restart, hook_PICKUP_Collect_Restart);
        hookWrap(runtime, kVa_CONTAINER_Open, g_orig_CONTAINER_Open, hook_CONTAINER_Open);
        hookWrap(runtime, kVa_CONTAINER_Update, g_orig_CONTAINER_Update, hook_CONTAINER_Update);
        hookWrap(runtime, kVa_PICKUP_Collect_KeyEx, g_orig_PICKUP_Collect_KeyEx, hook_PICKUP_Collect_KeyEx);
        hookWrap(runtime, kVa_KEY_ToDoor, g_orig_KEY_ToDoor, hook_KEY_ToDoor);
        hookWrap(runtime, kVa_SWITCH_Create, g_orig_SWITCH_Create, hook_SWITCH_Create);
        hookWrap(runtime, kVa_SWITCH_TriggerListContents, g_orig_SWITCH_TriggerListContents, hook_SWITCH_TriggerListContents);
        hookWrap(runtime, kVa_SWITCH_TurnOff, g_orig_SWITCH_TurnOff, hook_SWITCH_TurnOff);
        hookWrap(runtime, kVa_LVLLOAD_LoadLevel, g_orig_LVLLOAD_LoadLevel, hook_LVLLOAD_LoadLevel);
        hookWrap(runtime, kVa_LEVEL_InitialiseLevelSection, g_orig_LEVEL_InitialiseLevelSection, hook_LEVEL_InitialiseLevelSection);
        hookWrap(runtime, kVa_PLATFORM_Create, g_orig_PLATFORM_Create, hook_PLATFORM_Create);
        hookWrap(runtime, kVa_PLATFORM_UpdatePlatforms, g_orig_PLATFORM_UpdatePlatforms, hook_PLATFORM_UpdatePlatforms);
        hookWrap(runtime, kVa_PLATFORM_UpdateRotate, g_orig_PLATFORM_UpdateRotate, hook_PLATFORM_UpdateRotate);
        hookWrap(runtime, kVa_PLATFORM_UpdateCrumble, g_orig_PLATFORM_UpdateCrumble, hook_PLATFORM_UpdateCrumble);
        hookWrap(runtime, kVa_PLATFORM_UpdateNormal, g_orig_PLATFORM_UpdateNormal, hook_PLATFORM_UpdateNormal);
        hookWrap(runtime, kVa_PLATFORM_UpdateIntelligent, g_orig_PLATFORM_UpdateIntelligent, hook_PLATFORM_UpdateIntelligent);
        hookWrap(runtime, kVa_OBJECTPATH_UpdatePathFollower, g_orig_OBJECTPATH_UpdatePathFollower, hook_OBJECTPATH_UpdatePathFollower);
        hookWrap(runtime, kVa_OBJINT_Create, g_orig_OBJINT_Create, hook_OBJINT_Create);
        hookWrap(runtime, kVa_OBJEMIT_Create, g_orig_OBJEMIT_Create, hook_OBJEMIT_Create);
        hookWrap(runtime, kVa_OBJGEN_Create, g_orig_OBJGEN_Create, hook_OBJGEN_Create);
        hookWrap(runtime, kVa_OBJSCRIPT_HandleScript, g_orig_OBJSCRIPT_HandleScript, hook_OBJSCRIPT_HandleScript);
        hookWrap(runtime, kVa_ENTITYLINK_SwapBetweenLists, g_orig_ENTITYLINK_SwapBetweenLists, hook_ENTITYLINK_SwapBetweenLists);
        hookWrap(runtime, kVa_UPDATE_Part2, g_orig_UPDATE_Part2, hook_UPDATE_Part2);
        hookWrap(runtime, kVa_ANIM_Update, g_orig_ANIM_Update, hook_ANIM_Update);
        hookWrap(runtime, kVa_BOUNCER_Update, g_orig_BOUNCER_Update, hook_BOUNCER_Update);
        hookWrap(runtime, kVa_ROAMER_Update, g_orig_ROAMER_Update, hook_ROAMER_Update);
        hookWrap(runtime, kVa_ENEMY_RequestAction, g_orig_ENEMY_RequestAction, hook_ENEMY_RequestAction);
        hookWrap(runtime, kVa_THROWER_FireWeapon, g_orig_THROWER_FireWeapon, hook_THROWER_FireWeapon);
        hookWrap(runtime, kVa_SHOOTER_FireWeapon, g_orig_SHOOTER_FireWeapon, hook_SHOOTER_FireWeapon);
        hookWrap(runtime, kVa_ENEMY_KillEnemy, g_orig_ENEMY_KillEnemy, hook_ENEMY_KillEnemy);
        hookWrap(runtime, kVa_SNAIL_CreateWeaponParticleEffect, g_orig_SNAIL_CreateWeaponParticleEffect, hook_SNAIL_CreateWeaponParticleEffect);
        hookWrap(runtime, kVa_WEAPONS_Create, g_orig_WEAPONS_Create, hook_WEAPONS_Create);
        hookWrap(runtime, kVa_AUDIO_PlaySFXPoint, g_orig_AUDIO_PlaySFXPoint, hook_AUDIO_PlaySFXPoint);
        hookWrap(runtime, kVa_LVLWATER_UpdateRiseInfo, g_orig_LVLWATER_UpdateRiseInfo, hook_LVLWATER_UpdateRiseInfo);
        hookWrap(runtime, kVa_OBJGEN_Update, g_orig_OBJGEN_Update, hook_OBJGEN_Update);
        hookWrap(runtime, kVa_OBJEMIT_Update, g_orig_OBJEMIT_Update, hook_OBJEMIT_Update);
        hookWrap(runtime, kVa_ENEMY_CollectEnemy, g_orig_ENEMY_CollectEnemy, hook_ENEMY_CollectEnemy);
        hookWrap(runtime, kVa_PLAYERWEAPON_IsEntityCaptured, g_orig_PLAYERWEAPON_IsEntityCaptured, hook_PLAYERWEAPON_IsEntityCaptured);
        hookWrap(runtime, kVa_OBJINT_HandleWeaponCollision, g_orig_OBJINT_HandleWeaponCollision, hook_OBJINT_HandleWeaponCollision);
        hookWrap(runtime, kVa_PLAYERWEAPON_TriggerPickupFromGooBoomDispenser, g_orig_PLAYERWEAPON_TriggerPickupFromGooBoomDispenser, hook_PLAYERWEAPON_TriggerPickupFromGooBoomDispenser);
        hookWrap(runtime, kVa_PLAYERWEAPON_FireWeapon, g_orig_PLAYERWEAPON_FireWeapon, hook_PLAYERWEAPON_FireWeapon);
        hookWrap(runtime, kVa_PLAYERWEAPON_Update, g_orig_PLAYERWEAPON_Update, hook_PLAYERWEAPON_Update);
        hookWrap(runtime, kVa_PLAYERWEAPON_Render, g_orig_PLAYERWEAPON_Render, hook_PLAYERWEAPON_Render);
        hookWrap(runtime, kVa_PLAYERWEAPON_RenderBubbles, g_orig_PLAYERWEAPON_RenderBubbles, hook_PLAYERWEAPON_RenderBubbles);
        hookWrap(runtime, kVa_SHADOW_Render, g_orig_SHADOW_Render, hook_SHADOW_Render);
        hookWrap(runtime, kVa_SAVEGAME_Update, g_orig_SAVEGAME_Update, hook_SAVEGAME_Update);
        if (kVa_SAVEGAME_SelectSaveSlot != 0u)
            hookWrap(runtime, kVa_SAVEGAME_SelectSaveSlot, SaveUiDrawHook<kVa_SAVEGAME_SelectSaveSlot, SaveUiHit::Slot>::orig,
                     SaveUiDrawHook<kVa_SAVEGAME_SelectSaveSlot, SaveUiHit::Slot>::hook);
        if (kVa_SAVEGAME_RenderContinue != 0u)
            hookWrap(runtime, kVa_SAVEGAME_RenderContinue, SaveUiDrawHook<kVa_SAVEGAME_RenderContinue, SaveUiHit::Confirm>::orig,
                     SaveUiDrawHook<kVa_SAVEGAME_RenderContinue, SaveUiHit::Confirm>::hook);
        if (kVa_SAVEGAME_RenderFormat != 0u)
            hookWrap(runtime, kVa_SAVEGAME_RenderFormat, SaveUiDrawHook<kVa_SAVEGAME_RenderFormat, SaveUiHit::Confirm>::orig,
                     SaveUiDrawHook<kVa_SAVEGAME_RenderFormat, SaveUiHit::Confirm>::hook);
        if (kVa_SAVEGAME_RenderSave != 0u)
            hookWrap(runtime, kVa_SAVEGAME_RenderSave, SaveUiDrawHook<kVa_SAVEGAME_RenderSave, SaveUiHit::Confirm>::orig,
                     SaveUiDrawHook<kVa_SAVEGAME_RenderSave, SaveUiHit::Confirm>::hook);
        if (kVa_SAVEGAME_RenderSelect != 0u)
            hookWrap(runtime, kVa_SAVEGAME_RenderSelect, SaveUiDrawHook<kVa_SAVEGAME_RenderSelect, SaveUiHit::Confirm>::orig,
                     SaveUiDrawHook<kVa_SAVEGAME_RenderSelect, SaveUiHit::Confirm>::hook);
        if (kVa_SAVEGAME_RenderYes != 0u)
            hookWrap(runtime, kVa_SAVEGAME_RenderYes, SaveUiDrawHook<kVa_SAVEGAME_RenderYes, SaveUiHit::Confirm>::orig,
                     SaveUiDrawHook<kVa_SAVEGAME_RenderYes, SaveUiHit::Confirm>::hook);
        if (kVa_SAVEGAME_RenderBack != 0u)
            hookWrap(runtime, kVa_SAVEGAME_RenderBack, SaveUiDrawHook<kVa_SAVEGAME_RenderBack, SaveUiHit::Back>::orig,
                     SaveUiDrawHook<kVa_SAVEGAME_RenderBack, SaveUiHit::Back>::hook);
        if (kVa_SAVEGAME_RenderCancel != 0u)
            hookWrap(runtime, kVa_SAVEGAME_RenderCancel, SaveUiDrawHook<kVa_SAVEGAME_RenderCancel, SaveUiHit::Back>::orig,
                     SaveUiDrawHook<kVa_SAVEGAME_RenderCancel, SaveUiHit::Back>::hook);
        if (kVa_SAVEGAME_RenderNo != 0u)
            hookWrap(runtime, kVa_SAVEGAME_RenderNo, SaveUiDrawHook<kVa_SAVEGAME_RenderNo, SaveUiHit::Back>::orig,
                     SaveUiDrawHook<kVa_SAVEGAME_RenderNo, SaveUiHit::Back>::hook);
        hookWrap(runtime, kVa_PLAYER_HurtPlayer, g_orig_PLAYER_HurtPlayer, hook_PLAYER_HurtPlayer);
        hookWrap(runtime, kVa_PLAYER_HurtPlayer_NO_INVULNERABLE, g_orig_PLAYER_HurtPlayer_NO_INVULNERABLE, hook_PLAYER_HurtPlayer_NO_INVULNERABLE);
        hookWrap(runtime, kVa_PLAYER_KillPlayer, g_orig_PLAYER_KillPlayer, hook_PLAYER_KillPlayer);
        hookWrap(runtime, kVa_PLAYER_KillPlayer_IMMEDIATE, g_orig_PLAYER_KillPlayer_IMMEDIATE, hook_PLAYER_KillPlayer_IMMEDIATE);
        hookWrap(runtime, kVa_DYNAM_PollDeathHeight, g_orig_DYNAM_PollDeathHeight, hook_DYNAM_PollDeathHeight);
        hookWrap(runtime, kVa_DYNAM_Update, g_orig_DYNAM_Update, hook_DYNAM_Update);
        hookWrap(runtime, kVa_HULLCOL_DoPlayerCollision, g_orig_HULLCOL_DoPlayerCollision, hook_HULLCOL_DoPlayerCollision);
        hookWrap(runtime, kVa_HULLCOL_DoSimplePlayerSwitchCollision, g_orig_HULLCOL_DoSimplePlayerSwitchCollision,
                 hook_HULLCOL_DoSimplePlayerSwitchCollision);
        hookWrap(runtime, kVa_GOOBALLOON_TriggerTimer, g_orig_GOOBALLOON_TriggerTimer, hook_GOOBALLOON_TriggerTimer);
        hookWrap(runtime, kVa_MOVEDEVICE_CheckCollision, g_orig_MOVEDEVICE_CheckCollision, hook_MOVEDEVICE_CheckCollision);
        hookWrap(runtime, kVa_ROCKET_CheckCollision, g_orig_ROCKET_CheckCollision, hook_ROCKET_CheckCollision);
        hookWrap(runtime, kVa_HOOKLINE_CheckCollision, g_orig_HOOKLINE_CheckCollision, hook_HOOKLINE_CheckCollision);
        hookWrap(runtime, kVa_TELEPORTER_PollForUseRequest, g_orig_TELEPORTER_PollForUseRequest,
                 hook_TELEPORTER_PollForUseRequest);
        hookWrap(runtime, kVa_SCRIPTS_PlayScriptNamed, g_orig_SCRIPTS_PlayScriptNamed, hook_SCRIPTS_PlayScriptNamed);
        if (cith::stockSyncQaEnabled())
            hookWrap(runtime, kVa_LEVEL_Init, g_orig_LEVEL_Init, hook_LEVEL_Init);
        hookWrap(runtime, kVa_PLAYERPATH_InitialiseAtStartOfPath, g_orig_PLAYERPATH_InitialiseAtStartOfPath,
                 hook_PLAYERPATH_InitialiseAtStartOfPath);
        // Debug log only (F5): switch hits and path tag changes.
        hookWrap(runtime, kVa_COLSWITCH_TriggerByPlayer, g_orig_COLSWITCH_TriggerByPlayer, hook_COLSWITCH_TriggerByPlayer);
        hookWrap(runtime, kVa_LEVEL_SetPathTag, g_orig_LEVEL_SetPathTag, hook_LEVEL_SetPathTag);
        hookWrap(runtime, kVa_SCRIPTS_LevelLeave, g_orig_SCRIPTS_LevelLeave, hook_SCRIPTS_LevelLeave);
        hookWrap(runtime, kVa_LVLEXITDOOR_LoadBonusLevel, g_orig_LVLEXITDOOR_LoadBonusLevel, hook_LVLEXITDOOR_LoadBonusLevel);
        hookWrap(runtime, kVa_LVLEXITDOOR_Update, g_orig_LVLEXITDOOR_Update, hook_LVLEXITDOOR_Update);
        hookWrap(runtime, kVa_PLAYER_HurtInBonusLevel, g_orig_PLAYER_HurtInBonusLevel, hook_PLAYER_HurtInBonusLevel);
        hookWrap(runtime, kVa_PICKUP_Collect_BonusCrystal, g_orig_PICKUP_Collect_BonusCrystal, hook_PICKUP_Collect_BonusCrystal);
        hookWrap(runtime, kVa_PICKUP_Collect_BonusCrystalGhost, g_orig_PICKUP_Collect_BonusCrystalGhost, hook_PICKUP_Collect_BonusCrystalGhost);
        hookWrap(runtime, kVa_PAD_CheckButtonState, g_orig_PAD_CheckButtonState, hook_PAD_CheckButtonState);
        hookWrap(runtime, kVa_PAD_GetAnalogXY, g_orig_PAD_GetAnalogXY, hook_PAD_GetAnalogXY);
        hookWrap(runtime, kVa_SCRIPTS_Update, g_orig_SCRIPTS_Update, hook_SCRIPTS_Update);
        hookWrap(runtime, kVa_COLSWITCH_TriggerCallback, g_orig_COLSWITCH_TriggerCallback, hook_COLSWITCH_TriggerCallback);
        hookWrap(runtime, kVa_SCRIPTS_UpdateCamera, g_orig_SCRIPTS_UpdateCamera, hook_SCRIPTS_UpdateCamera);
        hookWrap(runtime, kVa_SAVEGAME_GiveKeyToCat, g_orig_SAVEGAME_GiveKeyToCat, hook_SAVEGAME_GiveKeyToCat);
        hookWrap(runtime, kVa_SAVEGAME_PutKeyInDoor, g_orig_SAVEGAME_PutKeyInDoor, hook_SAVEGAME_PutKeyInDoor);
        hookWrap(runtime, kVa_LVLEXITDOOR_TransferKeyToDoor, g_orig_LVLEXITDOOR_TransferKeyToDoor, hook_LVLEXITDOOR_TransferKeyToDoor);
        hookWrap(runtime, kVa_THING_Hit, g_orig_THING_Hit, hook_THING_Hit);
        hookWrap(runtime, kVa_THING_Create, g_orig_THING_Create, hook_THING_Create);
        hookWrap(runtime, kVa_QUINN_TriggerCutscene, g_orig_QUINN_TriggerCutscene, hook_QUINN_TriggerCutscene);
        hookWrap(runtime, kVa_QUINN_Update, g_orig_QUINN_Update, hook_QUINN_Update);
        hookWrap(runtime, kVa_PAUSEMENU_QuitHandler, g_orig_PAUSEMENU_QuitHandler, hook_PAUSEMENU_QuitHandler);
        hookWrap(runtime, kVa_LVLEXIT_LevelExitControl, g_orig_LVLEXIT_LevelExitControl, hook_LVLEXIT_LevelExitControl);
        hookWrap(runtime, kVa_PLAYERWEAPON_HandleEnemyPickupCollisions, g_orig_PLAYERWEAPON_HandleEnemyPickupCollisions, hook_PLAYERWEAPON_HandleEnemyPickupCollisions);
        hookWrap(runtime, kVa_SAVEGAME_Init, g_orig_SAVEGAME_Init, hook_SAVEGAME_Init);
        hookWrap(runtime, kVa_SAVEGAME_InitLoadedTree, g_orig_SAVEGAME_InitLoadedTree, hook_SAVEGAME_InitLoadedTree);
        hookWrap(runtime, kVa_SAVEGAME_InitialScreen, g_orig_SAVEGAME_InitialScreen, hook_SAVEGAME_InitialScreen);
        hookWrap(runtime, kVa_SAVEGAME_CalculatePercentageComplete, g_orig_SAVEGAME_CalculatePercentageComplete, hook_SAVEGAME_CalculatePercentageComplete);
        hookWrap(runtime, kVa_CAMERA_GenerateMatrix, g_orig_CAMERA_GenerateMatrix, hook_CAMERA_GenerateMatrix);

        hookWrap(runtime, kVa_sceSifCallRpc, g_orig_sceSifCallRpc, hook_sceSifCallRpc);
        hookWrap(runtime, kVa_BOSS_Init, g_orig_BOSS_Init, hook_BOSS_Init);
        hookWrap(runtime, kVa_COMMS_QueueData, g_orig_COMMS_QueueData, hook_COMMS_QueueData);
        hookWrap(runtime, kVa_COMMS_Update, g_orig_COMMS_Update, hook_COMMS_Update);
        hookWrap(runtime, kVa_BOSS_UpdateEx, g_orig_BOSS_UpdateEx, hook_BOSS_UpdateEx);
        hookWrap(runtime, kVa_BOSS_IncrementTargetAngle, g_orig_BOSS_IncrementTargetAngle, hook_BOSS_IncrementTargetAngle);
        hookWrap(runtime, kVa_BOSS_SetToFaceTargetAngle, g_orig_BOSS_SetToFaceTargetAngle, hook_BOSS_SetToFaceTargetAngle);
        hookWrap(runtime, kVa_BOSS_WEAPON_UpdateLasers, g_orig_BOSS_WEAPON_UpdateLasers, hook_BOSS_WEAPON_UpdateLasers);
        hookWrap(runtime, kVa_BOSS_RequestState, g_orig_BOSS_RequestState, hook_BOSS_RequestState);
        hookWrap(runtime, kVa_BOSS_TV_UpdateStatePhase1Throw, g_orig_BOSS_TV_UpdateStatePhase1Throw, hook_BOSS_TV_UpdateStatePhase1Throw);
        hookWrap(runtime, kVa_BOSS_TOYBOX_UpdateStatePhase1Throw, g_orig_BOSS_TOYBOX_UpdateStatePhase1Throw, hook_BOSS_TOYBOX_UpdateStatePhase1Throw);
        hookWrap(runtime, kVa_BOSS_COOKER_UpdateStatePhase2Fire, g_orig_BOSS_COOKER_UpdateStatePhase2Fire, hook_BOSS_COOKER_UpdateStatePhase2Fire);
        hookWrap(runtime, kVa_BOSS_WEAPON_UpdatePlayerWeapon, g_orig_BOSS_WEAPON_UpdatePlayerWeapon, hook_BOSS_WEAPON_UpdatePlayerWeapon);
        hookWrap(runtime, kVa_BOSS_UpdateHealthContainer, g_orig_BOSS_UpdateHealthContainer, hook_BOSS_UpdateHealthContainer);

        hookWrap(runtime, kVa_PAUSEMENU_BuildMenu, g_orig_PAUSEMENU_BuildMenu, hook_PAUSEMENU_BuildMenu);
        hookWrap(runtime, kVa_PAUSEMENU_HandleMenu, g_orig_PAUSEMENU_HandleMenu, hook_PAUSEMENU_HandleMenu);
        hookWrap(runtime, kVa_PAUSEMENU_Render, g_orig_PAUSEMENU_Render, hook_PAUSEMENU_Render);
        hookWrap(runtime, kVa_PAUSEMENU_SoundInit, g_orig_PAUSEMENU_SoundInit, hook_PAUSEMENU_SoundInit);
        hookWrap(runtime, kVa_PAUSEMENU_SoundExit, g_orig_PAUSEMENU_SoundExit, hook_PAUSEMENU_SoundExit);
        hookWrap(runtime, kVa_PAUSEMENU_ScreenAlignInit, g_orig_PAUSEMENU_ScreenAlignInit, hook_PAUSEMENU_ScreenAlignInit);
        hookWrap(runtime, kVa_PAUSEMENU_ScreenAlignHandler, g_orig_PAUSEMENU_ScreenAlignHandler, hook_PAUSEMENU_ScreenAlignHandler);
        hookWrap(runtime, kVa_PAUSEMENU_ScreenAlignRender, g_orig_PAUSEMENU_ScreenAlignRender, hook_PAUSEMENU_ScreenAlignRender);
        hookWrap(runtime, kVa_PAUSEMENU_ScreenAlignExit, g_orig_PAUSEMENU_ScreenAlignExit, hook_PAUSEMENU_ScreenAlignExit);

        if (const char *bootLvl = std::getenv("CITH_PS2_BOOT_LEVEL"); bootLvl && bootLvl[0] != '\0')
        {
            g_bootLevelOverride = std::atoi(bootLvl);
            g_bootLevelApplied = false;
        }

        ps2_set_vif1_irq_callback([&runtime](uint16_t mark, uint32_t code) {
            handleCithVif1MarkIrq(runtime, mark, code);
        });
#ifdef CITH_PS2_HAS_VU1_AOT
        cith_register_vu1_aot();
#endif
#ifdef CITH_PS2_HAS_OVERLAYS
        cith_register_overlay_frontend(runtime);
        cith_register_overlay_hub(runtime);
#ifdef CITH_PS2_HAS_LEVEL_OVERLAYS
        cith_register_overlay_test(runtime);
        cith_register_overlay_level(runtime);
#endif
        hookWrap(runtime, kVa_IO_LoadFilePermIfTrue, g_orig_IO_LoadFilePermIfTrue, hook_IO_LoadFilePermIfTrue);

        // Wrap FRONTEND overlay menu hooks after overlay functions are registered.
        hookWrap(runtime, kVa_FRONTEND_BuildMenu, g_orig_FRONTEND_BuildMenu, hook_FRONTEND_BuildMenu);
        hookWrap(runtime, kVa_FRONTEND_HandleMenu, g_orig_FRONTEND_HandleMenu, hook_FRONTEND_HandleMenu);
        hookWrap(runtime, kVa_FRONTEND_RenderMenu, g_orig_FRONTEND_RenderMenu, hook_FRONTEND_RenderMenu);
        hookWrap(runtime, kVa_FRONTEND_Render, g_orig_FRONTEND_Render, hook_FRONTEND_Render);
        hookWrap(runtime, kVa_FRONTEND_StartUpdate, g_orig_FRONTEND_StartUpdate, hook_FRONTEND_StartUpdate);
        hookWrap(runtime, kVa_FRONTEND_SoundInit, g_orig_FRONTEND_SoundInit, hook_FRONTEND_SoundInit);
        hookWrap(runtime, kVa_FRONTEND_SoundExit, g_orig_FRONTEND_SoundExit, hook_FRONTEND_SoundExit);
        hookWrap(runtime, kVa_FRONTEND_ScreenAlignInit, g_orig_FRONTEND_ScreenAlignInit, hook_FRONTEND_ScreenAlignInit);
        hookWrap(runtime, kVa_FRONTEND_ScreenAlignHandler, g_orig_FRONTEND_ScreenAlignHandler, hook_FRONTEND_ScreenAlignHandler);
        hookWrap(runtime, kVa_FRONTEND_ScreenAlignRender, g_orig_FRONTEND_ScreenAlignRender, hook_FRONTEND_ScreenAlignRender);
        hookWrap(runtime, kVa_FRONTEND_ScreenAlignExit, g_orig_FRONTEND_ScreenAlignExit, hook_FRONTEND_ScreenAlignExit);
        hookWrap(runtime, kVa_FRONTEND_UpdateLoadState, g_orig_FRONTEND_UpdateLoadState, hook_FRONTEND_UpdateLoadState);
        hookWrap(runtime, kVa_FRONTEND_LoadGameClick, g_orig_FRONTEND_LoadGameClick, hook_FRONTEND_LoadGameClick);
        hookWrap(runtime, kVa_HUB_RenderDisplayData, g_orig_HUB_RenderDisplayData, hook_HUB_RenderDisplayData);
        hookWrap(runtime, kVa_HUB_Init, g_orig_HUB_Init, hook_HUB_Init);
        hookWrap(runtime, kVa_HUB_UpdateStates, g_orig_HUB_UpdateStates, hook_HUB_UpdateStates);
        hookWrap(runtime, kVa_HUB_GalleryHandler, g_orig_HUB_GalleryHandler, hook_HUB_GalleryHandler);
        hookWrap(runtime, kVa_HUB_GalleryRender, g_orig_HUB_GalleryRender, hook_HUB_GalleryRender);
#endif
        std::fflush(stderr);
    }
} // namespace

// ---- extern "C" pal_menu_paint_* bridge for shared coop/pal-nickname.c & coop/pal-join-view.c ----
// Note: pal_menu_paint_rect is linked directly from shared coop/pal-nickname.c!
extern "C" unsigned pal_menu_paint_width(const char *text, unsigned limit)
{
    return measureBmpFontTextWidth(g_paintRdram, text, limit);
}

extern "C" void pal_menu_paint_draw(PalMenuVertex *points, unsigned count)
{
    if (!points || count == 0u)
        return;
    if (g_paintRt && cith_ps2_addrs::kVa_SPDMA_StartDMA != 0u)
        callGuest4(*g_paintRt, cith_ps2_addrs::kVa_SPDMA_StartDMA, 0u);
    const CithPs2TwoDPlacement prev = cithGlGsGetTwoDPlacement();
    cithGlGsSetTwoDPlacement(CithPs2TwoDPlacement::Centre);
    cithGlGsDrawMenuQuads2D(points, count);
    cithGlGsSetTwoDPlacement(prev);
}

extern "C" void pal_menu_paint_text(const char *text, int x, int y, float scale, bool dim)
{
    if (!g_paintRdram || !g_paintRt || !text || !text[0])
        return;
    const uint8_t c = dim ? 184u : 255u;
    queueCustomBmpFontText(g_paintRdram, g_paintRt, text,
                           static_cast<int16_t>(x), static_cast<int16_t>(y),
                           scale, c, c, c, 255u);
}

void cithStopDebugThreads()
{
    g_stopDebugThreads.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(g_debugThreadMutex);
    if (g_hangWatchThread.joinable())
        g_hangWatchThread.join();
    if (g_hitchProfThread.joinable())
        g_hitchProfThread.join();
}

PS2_REGISTER_GAME_OVERRIDE("The Cat in the Hat", cith_ps2_addrs::kSerial, cith_ps2_addrs::kEntryVa, 0u, applyCithPs2Overrides);
