"""Bounded game-file channels shared by the LAN link and native relay."""

from __future__ import annotations

from dataclasses import dataclass
from struct import Struct


@dataclass(frozen=True)
class Channel:
    opcode: int
    owner: int
    filename: str
    limit: int
    timestamp: int | None = None
    lease: float | None = None
    pal_only: bool = False


LOCATION = "location"
LOCATION_LIMIT = 40
PAL_LEGACY_VERSION = 7
PAL_VERSION = 11  # The host publishes Quinn's shared spin and hand-sweep angles.
PAL_CAPACITY = 8
# Optional control frames, not game-file channels.
PAL_COLOR_ROSTER_OPCODE = 6
PAL_COLOR_WANT_OPCODE = 7
PAL_PLAYER_NAME_OPCODE = 8
PAL_SEAT_READY_OPCODE = 9
PAL_PLAYER_NAME_LIMIT = 24
PAL_COLOR_ROSTER = Struct(f"!16s{PAL_CAPACITY}B")
PAL_BONUS_HOST = Struct("<4sII8B")
PAL_BONUS_GUEST = Struct("<4sIII5B3x")
PAL_BONUS_START = Struct("<4sII")
PAL_BONUS_CLOCK = Struct("<4sIII")
PAL_BOSS = Struct("<4sIIHBB")
PAL_BOSS_MOTION = Struct("<4s5I4H7f" + "I4f" * 3)
PAL_BOSS_HITS = Struct("<4sIIIHH")
PAL_BOSS_CRATE = Struct("<4sIIIHBB2f")
PAL_BOSS_REWARD = Struct("<4sIIIHH10f")
PAL_DIALOGUE = Struct("<4sIIHBBH512s2x")
PAL_CAMPAIGN_TAG = b"XCG1"
PAL_CAMPAIGN_LIMIT = 48 * 1024
PAL_PAUSE_STATES = (b"CITHXPAUSE1 0\n", b"CITHXPAUSE1 1\n")
PAL_POSE_SIZE = 240
PAL_POSE_CAMERA_SIZE = PAL_POSE_SIZE + 16 * 4
PAL_POSE_MOUNT_SIZE = PAL_POSE_CAMERA_SIZE + 16 * 4
PAL_POSE_TRAVERSAL_SIZE = PAL_POSE_MOUNT_SIZE + 5 * 4
PAL_POSE_ROCKET_SIZE = PAL_POSE_TRAVERSAL_SIZE + 12
PAL_POSE_SIZES = (PAL_POSE_SIZE, PAL_POSE_CAMERA_SIZE, PAL_POSE_MOUNT_SIZE, PAL_POSE_TRAVERSAL_SIZE,
                  PAL_POSE_ROCKET_SIZE)
PAL_BOX_LIMIT = 12 + 8192 * 2
PAL_CHECKPOINT_SIZE = 16
PAL_FINISH_SIZE = 12
PAL_FINISH_LIMIT = PAL_FINISH_SIZE + 1
PAL_KEY_SIZE = 4 + 2 * 47
PAL_KEY_DROP_SIZE = PAL_KEY_SIZE + 16
PAL_KEY2_SIZE = 4 + 8 + 2 * 47 + 2
PAL_KEY2_DROP_SIZE = PAL_KEY2_SIZE + 16
PAL_PLATFORM = Struct("<4sIII")
PAL_PLATFORM_POSE_CHANNELS = ("xbox.platform.pose", "xbox.platform.pose.guest")
PAL_PLATFORM_POSE_ROW = Struct("<HHIIff")
PAL_PLATFORM_POSE_MAX_ROWS = 120
PAL_PLATFORM_POSE_LIMIT = 20 + PAL_PLATFORM_POSE_ROW.size * PAL_PLATFORM_POSE_MAX_ROWS
PAL_SWITCH_LIMIT = 12 + 4096 * 8
PAL_CRUMBLE_LIMIT = 12 + 128 * 8
PAL_ENEMY_PROJECTILE_ROW = Struct("<IIHHf16f")
PAL_ENEMY_PROJECTILE_MAX_ROWS = 12
PAL_ENEMY_MOVER_DIRECTORY = Struct("<HH")
PAL_ENEMY_MOVER_ROW = Struct("<II12H13f")
PAL_ENEMY_MOVER_MAX_ROWS = 32
PAL_ENEMY_POSE_LIMIT = (20 + 73 * 128 + PAL_ENEMY_MOVER_DIRECTORY.size +
                        PAL_ENEMY_MOVER_ROW.size * PAL_ENEMY_MOVER_MAX_ROWS +
                        PAL_ENEMY_PROJECTILE_ROW.size * PAL_ENEMY_PROJECTILE_MAX_ROWS)
PAL_ENEMY_LIFECYCLE_LIMIT = 20 + 16 * 128
PAL_ENEMY_CAPTURE_TAG = b"XEC3"
PAL_ENEMY_CAPTURE_ROW = Struct("<IIIHHBBBB4f")
PAL_ENEMY_CAPTURE_LIMIT = 20 + PAL_ENEMY_CAPTURE_ROW.size * 128
PAL_BUBBLE_LIMIT = 20 + 20 * 25
PAL_GOO_ROW_SIZE = 20
PAL_GOO_ROSTER_ROW_SIZE = 64
PAL_GOO_MACHINE_LIMIT = 512
PAL_GOO_HOST_ROWS = PAL_GOO_MACHINE_LIMIT + PAL_CAPACITY - 1
PAL_GOO_LIMIT = 20 + PAL_GOO_ROW_SIZE * PAL_GOO_MACHINE_LIMIT
PAL_GOO_ROSTER_LIMIT = 20 + PAL_GOO_ROSTER_ROW_SIZE * PAL_GOO_HOST_ROWS
PAL_TEAM_HOST = Struct("<4sIIIIIHHBBBBII6f")
PAL_TEAM_GUEST = Struct("<4sIIIIHBB3f")
PAL_TEAM_ROSTER_HEADER = Struct("<4sIIHHII")
PAL_TEAM_ROSTER_SEAT = Struct("<IIBB2x3f")
PAL_TEAM_ROSTER_SIZE = PAL_TEAM_ROSTER_HEADER.size + PAL_CAPACITY * PAL_TEAM_ROSTER_SEAT.size
ENEMY_LIMIT = 24 + 512 * 96
WORLD_LIMIT = 12 + 8192 * 44
CHANNELS = {
    # Prefer the saved campaign before the location when both arrive together.
    "xbox.campaign": Channel(60, 1, "xbox.campaign", PAL_CAMPAIGN_LIMIT, pal_only=True),
    LOCATION: Channel(16, 1, "p1.location", LOCATION_LIMIT),
    "hub.pose": Channel(17, 1, "hub.pose", 208),
    "p1.pose": Channel(18, 1, "p1.pose", 216, 8, 3.0),
    "p2.pose": Channel(19, 2, "p2.pose", 216, 8, 3.0),
    "clock.host": Channel(20, 1, "clock.host", WORLD_LIMIT),
    "clock.guest": Channel(21, 2, "clock.guest", WORLD_LIMIT),
    "enemies": Channel(22, 1, "enemies", ENEMY_LIMIT, 16, .5),
    "enemy-report": Channel(23, 2, "enemy-report", ENEMY_LIMIT, 16, .5),
    "p1.bubbles": Channel(24, 1, "p1.bubbles", 256, 8, .5),
    "p2.bubbles": Channel(25, 2, "p2.bubbles", 256, 8, .5),
    "team.host": Channel(26, 1, "team.host", 180, 8),
    "team.guest": Channel(27, 2, "team.guest", 144, 8),
    "finish.guest": Channel(28, 2, "finish.guest", 16),
    "p1.boss": Channel(29, 1, "p1.boss", 236, 28, .5),
    "p1.xboxpose": Channel(30, 1, "p1.xboxpose", PAL_POSE_ROCKET_SIZE, timestamp=232, lease=5.0, pal_only=True),
    "p2.xboxpose": Channel(31, 2, "p2.xboxpose", PAL_POSE_ROCKET_SIZE, timestamp=232, lease=5.0, pal_only=True),
    "xbox.box.host": Channel(32, 1, "xbox.box.host", PAL_BOX_LIMIT, pal_only=True),
    "xbox.box.guest": Channel(33, 2, "xbox.box.guest", PAL_BOX_LIMIT, pal_only=True),
    "xbox.checkpoint.host": Channel(34, 1, "xbox.checkpoint.host", PAL_CHECKPOINT_SIZE, pal_only=True),
    "xbox.checkpoint.guest": Channel(35, 2, "xbox.checkpoint.guest", PAL_CHECKPOINT_SIZE, pal_only=True),
    "xbox.finish.host": Channel(36, 1, "xbox.finish.host", PAL_FINISH_LIMIT, pal_only=True),
    "xbox.finish.guest": Channel(37, 2, "xbox.finish.guest", PAL_FINISH_LIMIT, pal_only=True),
    "xbox.enemy.pose": Channel(38, 1, "xbox.enemy.pose", PAL_ENEMY_POSE_LIMIT, pal_only=True),
    "xbox.team.host": Channel(39, 1, "xbox.team.host", PAL_TEAM_ROSTER_SIZE, pal_only=True),
    "xbox.team.guest": Channel(40, 2, "xbox.team.guest", PAL_TEAM_GUEST.size, pal_only=True),
    "xbox.enemy.pose.guest": Channel(41, 2, "xbox.enemy.pose.guest", PAL_ENEMY_POSE_LIMIT, pal_only=True),
    "xbox.enemy.lifecycle": Channel(42, 1, "xbox.enemy.lifecycle", PAL_ENEMY_LIFECYCLE_LIMIT, pal_only=True),
    "xbox.enemy.lifecycle.guest": Channel(43, 2, "xbox.enemy.lifecycle.guest", PAL_ENEMY_LIFECYCLE_LIMIT, pal_only=True),
    "xbox.enemy.capture": Channel(44, 1, "xbox.enemy.capture", PAL_ENEMY_CAPTURE_LIMIT, pal_only=True),
    "xbox.enemy.capture.guest": Channel(45, 2, "xbox.enemy.capture.guest", PAL_ENEMY_CAPTURE_LIMIT, pal_only=True),
    "xbox.bubbles": Channel(46, 1, "xbox.bubbles", PAL_BUBBLE_LIMIT, pal_only=True),
    "xbox.bubbles.guest": Channel(47, 2, "xbox.bubbles.guest", PAL_BUBBLE_LIMIT, pal_only=True),
    "xbox.goo": Channel(48, 1, "xbox.goo", PAL_GOO_ROSTER_LIMIT, pal_only=True),
    "xbox.goo.guest": Channel(49, 2, "xbox.goo.guest", PAL_GOO_LIMIT, pal_only=True),
    "xbox.platform": Channel(50, 1, "xbox.platform", PAL_PLATFORM.size, pal_only=True),
    "xbox.switch.host": Channel(51, 1, "xbox.switch.host", PAL_SWITCH_LIMIT, pal_only=True),
    "xbox.switch.guest": Channel(52, 2, "xbox.switch.guest", PAL_SWITCH_LIMIT, pal_only=True),
    "xbox.crumble.host": Channel(53, 1, "xbox.crumble.host", PAL_CRUMBLE_LIMIT, pal_only=True),
    "xbox.crumble.guest": Channel(54, 2, "xbox.crumble.guest", PAL_CRUMBLE_LIMIT, pal_only=True),
    "xbox.platform.sim": Channel(55, 1, "xbox.platform.sim", PAL_PLATFORM.size, pal_only=True),
    "xbox.key.host": Channel(56, 1, "xbox.key.host", PAL_KEY2_DROP_SIZE, pal_only=True),
    "xbox.key.guest": Channel(57, 2, "xbox.key.guest", PAL_KEY2_DROP_SIZE, pal_only=True),
    "xbox.bonus.host": Channel(58, 1, "xbox.bonus.host", PAL_BONUS_HOST.size, pal_only=True),
    "xbox.bonus.guest": Channel(59, 2, "xbox.bonus.guest", PAL_BONUS_GUEST.size, pal_only=True),
    "xbox.pause": Channel(61, 1, "xbox.pause", len(PAL_PAUSE_STATES[0]), pal_only=True),
    "xbox.bonus.start": Channel(62, 1, "xbox.bonus.start", PAL_BONUS_START.size, pal_only=True),
    "xbox.bonus.clock": Channel(63, 1, "xbox.bonus.clock", PAL_BONUS_CLOCK.size, pal_only=True),
    "xbox.bonus.ready": Channel(64, 2, "xbox.bonus.ready", PAL_BONUS_START.size, pal_only=True),
    "xbox.platform.pose": Channel(65, 1, "xbox.platform.pose", PAL_PLATFORM_POSE_LIMIT, pal_only=True),
    "xbox.platform.pose.guest": Channel(66, 2, "xbox.platform.pose", PAL_PLATFORM_POSE_LIMIT, pal_only=True),
    "xbox.boss": Channel(67, 1, "xbox.boss", PAL_BOSS.size, pal_only=True),
    "xbox.boss.motion": Channel(68, 1, "xbox.boss.motion", PAL_BOSS_MOTION.size, pal_only=True),
    "xbox.boss.hits": Channel(69, 2, "xbox.boss.hits", PAL_BOSS_HITS.size, pal_only=True),
    "xbox.boss.crate": Channel(70, 1, "xbox.boss.crate", PAL_BOSS_CRATE.size, pal_only=True),
    "xbox.boss.crate.guest": Channel(71, 2, "xbox.boss.crate.guest", PAL_BOSS_CRATE.size, pal_only=True),
    # Optional on PAL 11: older peers discard the unknown opcode and keep the session.
    "xbox.dialogue": Channel(72, 1, "xbox.dialogue", PAL_DIALOGUE.size, pal_only=True),
    "xbox.boss.reward": Channel(73, 1, "xbox.boss.reward", PAL_BOSS_REWARD.size, pal_only=True),
    "xbox.boss.reward.guest": Channel(74, 2, "xbox.boss.reward.guest", PAL_BOSS_REWARD.size, pal_only=True),
}
HOST_CHANNELS = tuple(name for name, entry in CHANNELS.items() if entry.owner == 1)
GUEST_CHANNELS = tuple(name for name, entry in CHANNELS.items() if entry.owner == 2)
# Only these per-sender snapshots are forwarded. Committable gameplay reports end at the host.
PAL_PEER_SNAPSHOTS = frozenset(("p2.xboxpose", "xbox.bubbles.guest", "xbox.enemy.pose.guest",
                                "xbox.enemy.lifecycle.guest", "xbox.platform.pose.guest"))


def channels_for_version(channels, version):
    if version == PAL_VERSION:
        return channels
    if version == PAL_LEGACY_VERSION:
        return tuple(name for name in channels
                     if name not in PAL_PLATFORM_POSE_CHANNELS and name != "xbox.dialogue" and
                     not name.startswith("xbox.boss"))
    return tuple(name for name in channels if not CHANNELS[name].pal_only)
