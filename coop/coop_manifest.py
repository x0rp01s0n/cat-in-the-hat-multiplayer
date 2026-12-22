#!/usr/bin/env python3
"""Shared manifest of PAL Co-op sources, HLE hook addresses, and shader header generation."""

import argparse
import json
from pathlib import Path

COOP_DIR = Path(__file__).resolve().parent

ADDONS = (
    "pal-store", "pal-net",
    "pal-session", "pal-campaign", "pal-house-route", "pal-latejoin", "pal-pickup-trace", "pal-magic-stock",
    "pal-magic-sync", "pal-menu", "pal-nickname", "pal-lobby", "pal-join-address", "pal-join-view",
    "pal-player", "pal-player-stock", "pal-avatar-fade",
    "pal-player-tint", "pal-gpu-tint", "pal-profile-preview", "pal-box", "pal-checkpoint",
    "pal-key",
    "pal-platform-trace", "pal-crumble", "pal-rider", "pal-switch", "pal-hazard",
    "pal-enemy-trace", "pal-enemy-pose", "pal-enemy-stock", "pal-enemy-projectile",
    "pal-enemy-lifecycle", "pal-enemy-lifecycle-stock", "pal-enemy-capture",
    "pal-enemy-capture-stock", "pal-goo", "pal-goo-stock", "pal-finish",
    "pal-damage-trace", "pal-bonus-stock", "pal-pause-nickname", "pal-bonus-chase", "pal-bonus-sync",
    "pal-bonus-session", "pal-team", "pal-team-stock", "pal-team-shell", "pal-spectator-hint",
    "pal-boss", "pal-boss-supply", "pal-dialogue",
    "pal-sprite", "pal-world-text", "pal-bubble-visual", "pal-bubble-visual-stock", "pal-object-qa",
    "pal-object-qa-core",
)

STOCK_HOOK_FILENAMES = (
    "pal-team-stock.c", "pal-bonus-stock.c", "pal-bonus-chase.c", "pal-session.c",
    "pal-enemy-stock.c", "pal-enemy-capture-stock.c", "pal-enemy-projectile.c",
    "pal-platform-trace.c", "pal-pickup-trace.c", "pal-switch.c", "pal-box.c",
    "pal-latejoin.c", "pal-key.c", "pal-finish.c", "pal-object-qa.c",
    "pal-boss.c", "pal-boss-supply.c",
)

SESSION_HOOKS = {
    "CITH_CatApplyDamage": 0x43810, "CITH_CatSpendLife": 0x43750,
    "CITH_CatRequestAction": 0x7E340,
    "CITH_LevelDoorStep": 0x9E6A0, "CITH_RailTeleporterUse": 0x4C440,
    "CITH_CatCheckFloatingBubblePickup": 0xC5750, "CITH_PlatformRotate": 0xC0BE0,
    "CITH_CollectibleContact": 0xBC590, "CITH_PlatformCrumble": 0xC0C80,
    "CITH_CollectibleBoxRetire": 0x8D370, "CITH_PlatformRider": 0xC0280,
    "CITH_StockSplineMove": 0xAC730, "CITH_PlatformRiderSteer": 0xC0590,
    "CITH_PlatformSwitchUpdate": 0xD6950, "CITH_PlatformSwitchActivate": 0xD7230,
    "CITH_PlatformSwitchDeactivate": 0xD7370,
    "CITH_BonusDoorAccepted": 0x9EF60, "CITH_BonusFailed": 0x43670,
    "CITH_BonusCrystal": 0xBDE50, "CITH_BonusEmptyExit": 0xBDF60,
    "CITH_BonusPauseInit": 0xB7530, "CITH_PauseMenuActivate": 0xB7D80,
    "CITH_PauseMenuTick": 0xD9870, "CITH_GameFrame": 0xD9F00,
    "CITH_WorldStep": 0xD9AD0, "CITH_WorldPostStep": 0xD98C0, "CITH_WorldCameraStep": 0x756F0,
    "CITH_WorldScriptStep": 0x5AE10, "CITH_ScriptCameraUpdate": 0xD0950,
    "CITH_TriggerActionSwitch": 0x78830,
    "CITH_BonusWaterRise": 0xA30F0, "CITH_WorldGeneratedMotion": 0xB1B80, "CITH_WorldEmitterMotion": 0xAF0C0,
    "CITH_PalLoadRoom": 0x9B540, "CITH_PalLoadCatalog": 0x9F970,
    "CITH_PalObjectQASpawn": 0xCB580,
    "CITH_ThingDropKey": 0x22240, "CITH_ThingInit": 0x21EF0,
    "CITH_QuinnAdvanceStory": 0x22C30, "CITH_CommitLevelExit": 0x9D540,
    "CITH_PauseQuitConfirm": 0xB9180,
    "CITH_EnemyApplyAction": 0x24310, "CITH_BouncerBeforeMove": 0x1CE70,
    "CITH_EnemyModelAdvance": 0x52A30,
    "CITH_EnemyProjectileFire": 0x20130,
    "CITH_EnemyProjectileLaunch": 0xDCFE0, "CITH_EnemyMuzzleBurst": 0x20050,
    "CITH_BossInit": 0x60560, "CITH_BossStep": 0x61BF0, "CITH_BossCommsEnqueue": 0x79DA0,
    "CITH_BossSupplyTick": 0x61270,
    "CITH_BossPhase": 0x631F0, "CITH_BossProjectileContact": 0x72B90,
    "CITH_Boss1PalmWindup": 0x6DAA0, "CITH_Boss3PalmWindup": 0x6A6C0, "CITH_Boss2BarrageStep": 0x681F0,
    "CITH_BossSpinAdvance": 0x63C70, "CITH_BossSpinMatrix": 0x63DF0,
    "CITH_BossSweepUpdate": 0x73390,
}

DIRECT_SUB_ADDRESSES = (
    0x0001A270, 0x0001AF90, 0x0001BFB0, 0x0002C520, 0x0002D6D0, 0x0002D9F0,
    0x00038FA0, 0x0003A740, 0x00042710, 0x000429A0, 0x00042BA0, 0x00043960,
    0x00046070, 0x00047F80, 0x000481C0, 0x00048380, 0x00048DB0, 0x00048E10,
    0x00048E80, 0x00055B40, 0x00058960, 0x00058F30, 0x00076860, 0x000792E0,
    0x0007B4D0, 0x0007C250, 0x0007E810, 0x0008AC30, 0x00091830, 0x0009D210,
    0x000A80A0, 0x000AE480, 0x000B0DE0, 0x000B2DD0, 0x000B4730, 0x000B99E0,
    0x000BB7E0, 0x000C10D0, 0x000C1C40, 0x000C51A0, 0x000C7520, 0x000C7EB0,
    0x000C85A0, 0x000CFA80, 0x000D6610, 0x000E5440, 0x000EE9B0, 0x0011EE30,
    0x00123890, 0x00123F50, 0x00131400, 0x00147AB0, 0x00151120, 0x00157320,
)

DIRECT_SUB_HOOKS = {f"CITH_Coop_sub_{address:08X}": address for address in DIRECT_SUB_ADDRESSES}


def direct_hle_impl_paths():
    return tuple(COOP_DIR / name for name in (*STOCK_HOOK_FILENAMES, "pal-coop-hle.c"))


def extra_symbols(existing_names, addr_overrides=None):
    """Return extra_symbols.json entries for integrated direct-hook Co-op builds.

    `addr_overrides` optionally maps canonical hook name -> target VA (e.g. from
    `cith-recomp/targets/symbols_xbox_ntsc.json`) so NTSC builds bind every hook
    automatically without duplicating the manifest.
    """
    hooks = SESSION_HOOKS.copy()
    if "CITH_PauseMenuInit" in existing_names:
        hooks.pop("CITH_BonusPauseInit", None)
    hooks.update(DIRECT_SUB_HOOKS)
    overrides = addr_overrides or {}
    out = []
    for name, address in hooks.items():
        if name in existing_names:
            continue
        va = overrides.get(name, address)
        if va is None:
            raise KeyError(f"Missing target VA override for Co-op hook {name}")
        out.append({"name": name, "address": int(va), "library": "CITH", "kind": "function", "stack_bytes": 0})
    return out


def write_material_header(destination):
    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    source = (COOP_DIR / "pal-player-material.hlsl").read_text(encoding="ascii")
    rendered = "\n".join(json.dumps(line) for line in source.splitlines(keepends=True)) + "\n"
    if destination.is_file() and destination.read_text(encoding="ascii") == rendered:
        return
    destination.write_text(rendered, encoding="ascii")


def translate_hlsl_material_to_glsl(source: str) -> str:
    import re
    glsl = source.replace("static const float ", "const float ")
    glsl = re.sub(r"\[(loop|branch)\]\s*", "", glsl)
    glsl = re.sub(r"\(float([234])\)\s*\(", r"vec\1(", glsl)
    glsl = re.sub(r"\(float([234])\)\s*([A-Za-z0-9_.]+)", r"vec\1(\2)", glsl)
    glsl = glsl.replace("pow(color,1.0/2.2)", "pow(color, vec3(1.0/2.2))")
    preamble = (
        "#define float2 vec2\n"
        "#define float3 vec3\n"
        "#define float4 vec4\n"
        "#define lerp mix\n"
        "#define frac fract\n"
        "#define saturate(x) clamp((x), 0.0, 1.0)\n"
        "#define ddx dFdx\n"
        "#define ddy dFdy\n"
    )
    epilogue = (
        "\n#undef float2\n"
        "#undef float3\n"
        "#undef float4\n"
        "#undef lerp\n"
        "#undef frac\n"
        "#undef saturate\n"
        "#undef ddx\n"
        "#undef ddy\n"
    )
    return preamble + glsl + epilogue


def write_glsl_material_header(destination):
    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    source = (COOP_DIR / "pal-player-material.hlsl").read_text(encoding="ascii")
    glsl = translate_hlsl_material_to_glsl(source)
    rendered = "\n".join(json.dumps(line) for line in glsl.splitlines(keepends=True)) + "\n"
    if destination.is_file() and destination.read_text(encoding="ascii") == rendered:
        return
    destination.write_text(rendered, encoding="ascii")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--material-inc", type=Path, help="Output path for pal-player-material.inc (HLSL)")
    parser.add_argument("--glsl-material-inc", type=Path, help="Output path for pal-player-material-glsl.inc (GLSL 3.30)")
    args = parser.parse_args()
    if not args.material_inc and not args.glsl_material_inc:
        parser.error("at least one of --material-inc or --glsl-material-inc is required")
    if args.material_inc:
        write_material_header(args.material_inc)
    if args.glsl_material_inc:
        write_glsl_material_header(args.glsl_material_inc)


if __name__ == "__main__":
    main()
