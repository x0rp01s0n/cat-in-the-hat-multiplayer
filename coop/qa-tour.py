#!/usr/bin/env python3
"""Browse open PAL playtest cases and control the local Window Bridge QA pair."""

import argparse
import fcntl
import importlib
import json
import math
import os
import re
import secrets
import stat
import sys
import tempfile
import time
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path


audit = importlib.import_module("qa-type-diff")
HERE = Path(__file__).resolve().parent
DESCRIPTOR = "qa-tour.json"
SELECTION = "qa-tour-selection.json"
SEATS = (1, 2)
ACTIONS = ("list", "status", "next", "prev", "show", "go", "freeze", "unfreeze", "house", "level", "switch", "exit", "bonus")
SUCCESS = {"show": {"shown", "unloaded"}, "check": {"ready"}, "go": {"arrived"}, "freeze": {"frozen"},
           "unfreeze": {"unfrozen"}, "house": {"returned"}, "level": {"entered"}, "where": {"here", "loading"}}
TIMEOUT = {"show": 5, "check": 5, "go": 35, "freeze": 5, "unfreeze": 5, "house": 45, "level": 40, "where": 5}
RESULT_TEXT = {
    "unloaded": "selected; preview requires the target area to be loaded",
    "needs-house": "use switch or return both seats with house first",
    "no-target": "no safe QA target for this placement",
    "wrong-level": "open the target level first; later archives may require the stock area transition",
    "blocked-frozen": "unfreeze this seat before travel",
    "locked": "unavailable in this save; no progress was unlocked",
    "house-dialogue": "finish the open House dialogue on P1 and run level again",
    "leave-bonus-in-menu": "leave the bonus through P1's native pause menu first",
    "timeout": "no response from this seat",
}
ACK = re.compile(rb"([1-9][0-9]{0,9}) ([a-z][a-z-]{0,31}) ([0-9]{1,3}) ([0-9]{1,3})")


@dataclass(frozen=True)
class Stop:
    world: audit.World
    case: audit.Case
    target: audit.Target
    retest: str = ""

    @property
    def key(self):
        return f"{self.world.id}/{self.case.id}"

    @property
    def reachable(self):
        return self.target.qa_instance is not None

    def describe(self):
        notes = []
        if self.retest:
            notes.append(f"retest: {self.retest}")
        if not self.reachable:
            notes.append("manual only")
        if audit.timer_exclusion(self.case):
            notes.append("outside shared timer; dedicated sync may apply")
        suffix = f" [{'; '.join(notes)}]" if notes else ""
        return f"{self.key} {audit.case_name(self.world, self.case)}: {audit.location(self.target)}{suffix}"

    def command_fields(self):
        return (self.target.pal, self.target.room, self.case.kind, self.case.subtype, self.target.placement)


def open_stops(inventory, review, scope):
    pending = audit.cumulative(inventory, frozenset(review["baseline"]), scope)
    stops = []
    for world, cases, _ in audit.scoped(inventory, scope):
        for case in sorted(cases):
            if case.kind in audit.NON_GAMEPLAY:
                continue
            retest = audit.retest_note(review, case)
            if retest or (case in pending[world.id] and not audit.evidence(review, scope, world, case)
                          and not audit.repeat_note(review, scope, world, case)):
                stops.append(Stop(world, case, audit.anchor(cases[case]), retest))
    return stops


def choose(stops, value):
    if not value:
        raise ValueError("no selection; use list, next, or show TARGET")
    if value.isascii() and value.isdecimal():
        index = int(value) - 1
        if 0 <= index < len(stops):
            return stops[index]
        raise ValueError(f"tour index out of range: {value}")
    exact = [stop for stop in stops if value.casefold() == stop.key.casefold()]
    matches = exact or [stop for stop in stops if value.casefold() in (stop.case.id, stop.case.type_id)]
    if len(matches) == 1:
        return matches[0]
    if matches:
        raise ValueError(f"ambiguous target {value}; use a list number or world/case ID")
    raise ValueError(f"unknown open tour target: {value}")


def walk(stops, current, action, include_manual):
    step = 1 if action == "next" else -1
    index = next((i for i, stop in enumerate(stops) if stop.key == current), -1 if step > 0 else 0)
    for _ in stops:
        index = (index + step) % len(stops)
        if include_manual or stops[index].reachable:
            return stops[index]
    raise ValueError("no reachable stops; list manual targets or use --include-manual")


def level_target(worlds, target, stop, scope):
    if target:
        world = next((world for world in worlds if target.casefold() == world.id or
                      any(str(pal) == target for pal, _ in world.archives)), None)
        if not world:
            raise ValueError(f"unknown House level: {target}")
    elif target:
        raise ValueError(f"unknown House level: {target}")
    elif scope == "house" and stop:
        world = stop.world
    else:
        raise ValueError("give a House level ID (see list); bonus rounds start at their native bonus door")
    pal = next((pal for pal, _ in world.archives if target and str(pal) == target),
               world.archives[0][0])
    return world, pal


def door_target(inventory, places, action):
    levels = {result.pal for result in places.values() if result.code == "here"}
    if len(levels) != 1 or any(result.code != "here" for result in places.values()):
        raise ValueError("requested seats must be ready in the same level archive before going to a door")
    level = levels.pop()
    rooms = {result.room for result in places.values()}
    subtype = int(action == "bonus")
    doors = [(world, target, cases) for world, cases, _ in inventory for case, targets in cases.items()
             if (case.kind, case.subtype) == (3, subtype) for target in targets if target.pal == level]
    if not doors:
        raise ValueError(f"no authored {action} door in PAL {level}; reach the right archive or door by playing normally")
    world, door, cases = min(doors, key=lambda row: (not row[1].tour_door, row[1].room not in rooms,
                                                    row[1].room, row[1].placement))
    if door.tour_door:
        return Stop(world, door.case, door)
    landmarks = [target for targets in cases.values() for target in targets
                 if target.qa_instance is not None and (target.pal, target.room) == (door.pal, door.room)]
    if not landmarks:
        raise ValueError(f"no safe rail landmark in the {action} door area; reach it by playing normally")
    x, y, z = door.position
    target = min(landmarks, key=lambda mark: (mark.position[0] - x)**2 +
                 ((mark.position[1] - y) * 1.65)**2 + (mark.position[2] - z)**2)
    return Stop(world, target.case, target)


def private_directory(path):
    if not path.is_absolute():
        raise ValueError(f"QA session path is not absolute: {path}")
    info = path.lstat()
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
        raise ValueError(f"QA session directory is not private: {path}")
    return path


def bridge_runtime():
    return Path(os.environ.get("XDG_RUNTIME_DIR") or f"/run/user/{os.getuid()}") / "cith-window-bridge"


def small_file(path, limit):
    fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW)
    with os.fdopen(fd, "rb") as file:
        info = os.fstat(file.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid():
            raise ValueError(f"not a regular QA file: {path}")
        data = file.read(limit + 1)
    if len(data) > limit:
        raise ValueError(f"QA file is too large: {path}")
    return data


def json_file(path, default=None):
    try:
        data = json.loads(small_file(path, 8192))
    except FileNotFoundError:
        return default
    if not isinstance(data, dict):
        raise ValueError(f"expected a QA JSON object: {path}")
    return data


def atomic_file(path, data):
    fd, temporary = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as file:
            file.write(data)
        os.replace(temporary, path)
    finally:
        Path(temporary).unlink(missing_ok=True)


def session_paths(explicit=None, *, runtime=None):
    if explicit is not None:
        root = private_directory(explicit.expanduser().absolute())
        return dict.fromkeys(SEATS, root), root
    try:
        runtime = private_directory(runtime if runtime is not None else bridge_runtime())
    except FileNotFoundError as error:
        raise FileNotFoundError("no active Window Bridge QA tour; start playtest-house.py --object-qa") from error
    descriptor = json_file(runtime / DESCRIPTOR)
    if descriptor is None:
        raise FileNotFoundError("no active Window Bridge QA tour; start playtest-house.py --object-qa")
    if any(not isinstance(descriptor.get(str(seat)), str) for seat in SEATS):
        raise ValueError("active Window Bridge QA descriptor is missing a seat directory")
    dirs = {seat: private_directory(Path(descriptor[str(seat)])) for seat in SEATS}
    return dirs, dirs[1] if dirs[1] == dirs[2] else runtime


def selected(state, dirs, scope):
    data = json_file(state / SELECTION, {})
    identity = {str(seat): str(path) for seat, path in dirs.items()}
    return data.get(scope) if data.get("dirs") == identity and isinstance(data.get(scope), str) else None


def select(state, dirs, scope, key):
    data = {name: saved for name in ("house", "bonus") if (saved := selected(state, dirs, name))}
    data.update(dirs={str(seat): str(path) for seat, path in dirs.items()})
    data[scope] = key
    atomic_file(state / SELECTION, json.dumps(data).encode() + b"\n")


@contextmanager
def mailbox_lock(state):
    lock = state / "qa-tour.lock"
    fd = os.open(lock, os.O_WRONLY | os.O_CREAT | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600)
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid():
            raise ValueError(f"not a regular QA lock: {lock}")
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise MailboxBusy("another QA command is still awaiting a response") from error
        yield
    finally:
        os.close(fd)


class MailboxBusy(ValueError):
    pass


@dataclass(frozen=True)
class Result:
    code: str
    pal: int | None = None
    room: int | None = None

    def describe(self):
        spot = f" (PAL {self.pal}, area {self.room + 1})" if self.pal else ""
        explanation = f": {RESULT_TEXT[self.code]}" if self.code in RESULT_TEXT else ""
        return f"{self.code}{spot}{explanation}"


def read_ack(path):
    try:
        line = small_file(path, 256).partition(b"\n")[0].strip()
    except FileNotFoundError:
        return None
    match = ACK.fullmatch(line)
    if not match or int(match[1]) > 0xFFFFFFFF:
        return None
    return int(match[1]), Result(match[2].decode("ascii"), int(match[3]), int(match[4]))


def ack_path(dirs, seat):
    return dirs[seat] / f"qa-tour-{seat}.ack"


def dispatch(dirs, seats, action, fields, timeout):
    # Fill both mailboxes before waiting, so one slow seat cannot delay the other seat's request.
    token = secrets.randbelow(0xFFFFFFFF) + 1
    stale = set()
    for seat in seats:
        try:
            ack = read_ack(ack_path(dirs, seat))
        except (OSError, ValueError):
            continue
        if ack:
            stale.add(ack[0])
    while token in stale:
        token = token % 0xFFFFFFFF + 1
    line = (f"{token} {action} " + " ".join(map(str, fields)) + "\n").encode("ascii")
    sent, results = {}, {}
    for seat in seats:
        path = dirs[seat] / f"qa-tour-{seat}.cmd"
        try:
            atomic_file(path, line)
        except OSError as error:
            results[seat] = Result(f"cannot-write: {error.strerror or error}")
        else:
            sent[seat] = path
    deadline = time.monotonic() + timeout
    try:
        while sent.keys() - results.keys():
            for seat in sent.keys() - results.keys():
                try:
                    ack = read_ack(ack_path(dirs, seat))
                except (OSError, ValueError):
                    results[seat] = Result("invalid-response-file")
                else:
                    if ack and ack[0] == token:
                        results[seat] = ack[1]
            remaining = deadline - time.monotonic()
            if remaining <= 0 or results.keys() >= sent.keys():
                break
            time.sleep(min(0.05, remaining))
    finally:
        for seat, path in sent.items():
            if seat not in results:
                results[seat] = Result("timeout")
            try:
                if small_file(path, 256) == line:
                    path.unlink(missing_ok=True)
            except (OSError, ValueError):
                pass
    return results


def report(results, seats, action, write=print):
    for seat in seats:
        write(f"P{seat}: {results[seat].describe()}")
    return int(any(results[seat].code not in SUCCESS[action] for seat in seats))


def return_to_house(dirs, timeout, write):
    results = dispatch(dirs, SEATS, "check-house", (0,) * 5, timeout or TIMEOUT["check"])
    if any(result.code != "ready" for result in results.values()):
        write("Travel not sent: not all seats can return to the House.")
        return report(results, SEATS, "check", write)
    return report(dispatch(dirs, SEATS, "house", (0,) * 5, timeout or TIMEOUT["house"]), SEATS, "house", write)


def open_level(dirs, pal, timeout, returning, *, force=False):
    action = "level-direct" if force else "level"
    fields = (pal, 0, 0, 0, 0)
    retry_until = time.monotonic() + (min(timeout or 6, 6) if returning else 0)
    while True:
        results = dispatch(dirs, (1,), action, fields, timeout or TIMEOUT["level"])
        remaining = retry_until - time.monotonic()
        # Return can be acknowledged before the House entry animation releases the rail.
        if results[1].code != "house-busy" or remaining <= 0:
            return results
        time.sleep(min(.2, remaining))


def wait_for_level(dirs, level, timeout, write):
    end = time.monotonic() + (timeout or 20)
    while True:
        results = dispatch(dirs, SEATS, "where", (0,) * 5, min(2, max(.01, end - time.monotonic())))
        done = all(result.code == "here" and result.pal == level for result in results.values())
        if done or time.monotonic() >= end:
            if not done:
                write(f"Both seats did not finish loading PAL {level}.")
            report(results, SEATS, "where", write)
            return int(not done)
        time.sleep(.15)


def execute(args, stops, dirs, state, inventory=(), *, write=print):
    action = args.action
    current = selected(state, dirs, args.scope)
    seats = SEATS if args.seat == "both" else (int(args.seat),)
    if action == "status":
        choice = next((stop for stop in stops if stop.key == current), None)
        write(f"Selected: {choice.describe()}" if choice else "No QA tour stop selected.")
        return report(dispatch(dirs, seats, "where", (0,) * 5, args.timeout or TIMEOUT["where"]), seats, "where", write)
    fields = (0,) * 5
    if action == "house":
        return return_to_house(dirs, args.timeout, write)
    if action in ("next", "prev", "show", "go"):
        if action in ("next", "prev"):
            pool = [stop for stop in stops if stop.world.id == args.world] if args.world else stops
            if getattr(args, "here", False):
                places = dispatch(dirs, seats, "where", fields, args.timeout or TIMEOUT["where"])
                levels = {result.pal for result in places.values() if result.code == "here"}
                if len(levels) != 1 or any(result.code != "here" for result in places.values()):
                    report(places, seats, "where", write)
                    raise ValueError("the requested seats must be ready in the same level archive")
                pool = [stop for stop in pool if stop.target.pal in levels]
            stop = walk(pool, current, action, args.include_manual)
        else:
            stop = choose(stops, args.target or current)
        action = "go" if action == "go" or getattr(args, "jump", False) else "show"
        select(state, dirs, args.scope, stop.key)
        write(f"{stops.index(stop) + 1}. {stop.describe()}")
        if args.select_only or not stop.reachable:
            return 0 if args.select_only else 1
        fields = stop.command_fields()
    elif action in ("level", "switch"):
        stop = next((stop for stop in stops if stop.key == current), None)
        world, pal = level_target(audit.WORLDS, args.target, stop, args.scope)
        if action == "switch" and return_to_house(dirs, args.timeout, write):
            return 1
        route = "direct QA" if args.force else "QA"
        write(f"P1 opens {world.name} via {route} (PAL {pal}); P2 follows in-game.")
        results = open_level(dirs, pal, args.timeout, returning=action == "switch", force=args.force)
        result = report(results, (1,), "level", write)
        return result or wait_for_level(dirs, pal, args.timeout, write)
    elif action in ("exit", "bonus"):
        where = dispatch(dirs, seats, "where", fields, args.timeout or TIMEOUT["where"])
        try:
            door = door_target(inventory, where, action)
        except ValueError:
            report(where, seats, "where", write)
            raise
        location = f"PAL {door.target.pal}, A{door.target.room + 1}, #{door.target.placement}"
        if door.target.tour_door:
            write(f"Travel to the {action} door (does not activate it): {location}")
        else:
            write(f"No rail anchor directly at the {action} door. Traveling to a landmark in its area: {location}")
        action, fields = "go", door.command_fields()
    elif action == "freeze" and args.target:
        action = "freeze" if args.target == "on" else "unfreeze"
    if action == "go":
        preflight = dispatch(dirs, seats, "check", fields, args.timeout or TIMEOUT["check"])
        if any(preflight[seat].code not in SUCCESS["check"] for seat in seats):
            write("Travel not sent: not all requested seats are ready.")
            return report(preflight, seats, "check", write)
    results = dispatch(dirs, seats, action, fields, args.timeout or TIMEOUT[action])
    return report(results, seats, action, write)


def load_cases(data, review_path, scope):
    review = json.loads(review_path.read_text(encoding="utf-8"))
    inventory = audit.scan_progression(data)
    return open_stops(inventory, review, scope), audit.scoped(inventory, scope)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=ACTIONS)
    parser.add_argument("target", nargs="?", help="case ID/number; House level ID for level/switch; on/off for freeze")
    parser.add_argument("--session", type=Path, help="explicit private session directory for both seats")
    parser.add_argument("--scope", choices=("house", "bonus"), default="house")
    parser.add_argument("--seat", choices=("1", "2", "both"), default="both")
    parser.add_argument("--world", choices=[world.id for world in audit.WORLDS], help="limit list/next/prev to this level")
    parser.add_argument("--timeout", type=float, help="override wait for seat acknowledgments in seconds")
    parser.add_argument("--include-manual", action="store_true", help="include manual-only stops in next/prev")
    parser.add_argument("--select-only", action="store_true", help="remember selection without changing the game")
    parser.add_argument("--jump", action="store_true", help="travel directly instead of previewing on next/prev")
    parser.add_argument("--here", action="store_true", help="limit next/prev to the seats' current level archive")
    parser.add_argument("--force", action="store_true", help="bypass the House portal gate on level/switch in a scratch QA session")
    parser.add_argument("--data", type=Path, default=HERE.parent / "CatXbox/data")
    parser.add_argument("--review", type=Path, default=HERE / "qa-type-review.json")
    args = parser.parse_args(argv)
    if args.timeout is not None and (not math.isfinite(args.timeout) or args.timeout <= 0):
        parser.error("--timeout must be positive and finite")
    if args.action == "freeze" and args.target not in (None, "on", "off"):
        parser.error("freeze target must be on or off")
    if args.target and args.action not in ("show", "go", "level", "switch", "freeze"):
        parser.error(f"{args.action} does not take a target")
    if args.select_only and args.action not in ("next", "prev", "show", "go"):
        parser.error("--select-only requires next, prev, show, or go")
    if args.jump and (args.action not in ("next", "prev") or args.select_only or args.include_manual):
        parser.error("--jump requires next or prev without --select-only or --include-manual")
    if args.here and args.action not in ("next", "prev"):
        parser.error("--here requires next or prev")
    if args.force and args.action not in ("level", "switch"):
        parser.error("--force requires level or switch")
    if args.seat != "both" and args.action in ("house", "level", "switch"):
        parser.error(f"{args.action} requires both seats")
    try:
        stops = []
        inventory = []
        if args.action in ("list", "status", "next", "prev", "show", "go", "exit", "bonus") or (args.action in ("level", "switch") and not args.target):
            stops, inventory = load_cases(args.data, args.review, args.scope)
        if args.action == "list":
            for index, stop in enumerate(stops, 1):
                if not args.world or args.world == stop.world.id:
                    print(f"{index}. {stop.describe()}")
            return 0
        dirs, state = session_paths(args.session)
        with mailbox_lock(state):
            return execute(args, stops, dirs, state, inventory)
    except (OSError, ValueError, KeyError) as error:
        print(f"QA tour: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
