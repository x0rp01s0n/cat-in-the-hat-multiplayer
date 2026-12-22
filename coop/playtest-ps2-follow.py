#!/usr/bin/env python3
"""Xbox host driven by the FollowBot, PS2 guest for a person, using the native Direct IP transport.

P1 (Xbox co-op build) hosts from its Multiplayer menu; once it listens, P2 (PS2 build) starts and
joins 127.0.0.1 by itself. The FollowBot then moves the Xbox Cat after the PS2 Cat. F8 in either
window toggles the bot; it also pauses while the Xbox window has keyboard focus.
"""

import argparse
import json
import os
from pathlib import Path
import re
import runpy
import signal
import subprocess
import tempfile
from threading import Event, Thread


COOP = Path(__file__).resolve().parent
BOT = runpy.run_path(str(COOP / "pal-follow-bot.py"))
LISTENING = re.compile(rb"native C host listening on TCP (\d+)")


def launch(slot, binary, log_path, extra_env):
    env = dict(os.environ, CITH_BRIDGE="1", CITH_VIEW_SLOT=str(slot), CITH_FOLLOWBOT_INPUT="1",
               RECOMP_FULLSCREEN="0", **extra_env)
    for name in ("CITH_SESSION_DIR", "CITH_SESSION_SLOT", "CITH_PAL_SEAT", "CITH_PAL_LOBBY_DIR"):
        env.pop(name, None)
    print(f"P{slot} log: {log_path}", flush=True)
    log = log_path.open("wb")
    try:
        return subprocess.Popen(["bash", str(COOP / "native-display.sh"), str(binary)], cwd=binary.parent, env=env,
                                stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                                start_new_session=True)
    finally:
        log.close()


def stop_process(process):
    if process is None or process.poll() is not None:
        return
    # native-display.sh forwards TERM to the game and then closes its private display.
    process.terminate()
    try:
        process.wait(timeout=10)
    except subprocess.TimeoutExpired:
        os.killpg(process.pid, signal.SIGKILL)
        process.wait()


def listening_port(log_path):
    try:
        match = LISTENING.search(log_path.read_bytes())
    except OSError:
        return None
    return int(match.group(1)) if match else None


def publish_qa_tour(root):
    runtime = Path(os.environ.get("XDG_RUNTIME_DIR") or f"/run/user/{os.getuid()}") / "cith-window-bridge"
    runtime.mkdir(mode=0o700, parents=True, exist_ok=True)
    path = runtime / "qa-tour.json"
    contents = (json.dumps({"1": str(root)}) + "\n").encode()
    temporary = path.with_suffix(".tmp")
    temporary.write_bytes(contents)
    temporary.replace(path)
    return path, contents


def required_binary(parser, value, what, variable):
    if not value:
        parser.error(f"{what} binary missing: pass it or set {variable}")
    binary = Path(value).expanduser().resolve()
    if not binary.is_file():
        parser.error(f"{what} binary not found: {binary}")
    return binary


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--xbox", default=os.environ.get("CITH_PLAYTEST_BINARY"),
                        help="Xbox co-op binary with the native Direct IP menu (default: $CITH_PLAYTEST_BINARY)")
    parser.add_argument("--ps2", default=os.environ.get("CITH_PS2_BINARY"),
                        help="PS2 binary cith-ps2 (default: $CITH_PS2_BINARY)")
    parser.add_argument("--manual-join", action="store_true", help="start the PS2 at its menu; join by hand")
    parser.add_argument("--object-qa", action="store_true",
                        help="enable the Xbox object QA keys (F6/F7/F9/F10/F11/F12) in the host window")
    parser.add_argument("--scratch", type=Path, help="directory for logs and the FollowBot exchange files")
    args = parser.parse_args()
    xbox = required_binary(parser, args.xbox, "Xbox", "CITH_PLAYTEST_BINARY")
    ps2 = required_binary(parser, args.ps2, "PS2", "CITH_PS2_BINARY")

    stop = Event()
    signal.signal(signal.SIGTERM, lambda *_: stop.set())
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    scratch = args.scratch.expanduser().resolve() if args.scratch else None
    if scratch:
        scratch.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="cith-ps2-follow.", dir=scratch)).resolve()
    follow_dir = root / "follow"
    follow_dir.mkdir()
    host_log, guest_log = root / "p1-xbox.log", root / "p2-ps2.log"
    host = guest = follow = tour = None
    try:
        host_env = {"CITH_FOLLOWBOT_DIR": str(follow_dir)}
        if args.object_qa:
            host_env.update(CITH_PAL_OBJECT_QA="1", CITH_PAL_QA_TOUR_DIR=str(root))
            tour = publish_qa_tour(root)
        host = launch(1, xbox, host_log, host_env)
        print("P1 (Xbox): Multiplayer > Host, then New Game or Load Game.", flush=True)
        port = None
        while not stop.is_set() and host.poll() is None and port is None:
            port = listening_port(host_log)
            stop.wait(.25)
        if port is None:
            return
        guest_env = {} if args.manual_join else {"CITH_COOP_AUTO_JOIN": f"127.0.0.1:{port}"}
        if args.object_qa:
            guest_env["CITH_PAL_OBJECT_QA"] = "1"
        guest = launch(2, ps2, guest_log, guest_env)
        if args.manual_join:
            print(f"P2 (PS2): join 127.0.0.1:{port} by Direct IP.", flush=True)
        follow = Thread(target=BOT["run_bot"], args=(follow_dir, host_log),
                        kwargs={"stop": stop, "guest_log": guest_log})
        follow.start()
        print("READY: Xbox host follows the PS2 Cat. F8 in either window toggles the FollowBot.", flush=True)
        if args.object_qa:
            print("QA (Xbox window): F6 types/instances, F7 category, F10/F11 browse, F9 teleport, F12 freeze.",
                  flush=True)
            print("QA (PS2 window): F12 freeze.", flush=True)
        while not stop.wait(.1) and host.poll() is None and guest.poll() is None:
            pass
    finally:
        stop.set()
        if follow:
            follow.join()
        if tour:
            path, contents = tour
            try:
                if path.read_bytes() == contents:
                    path.unlink()
            except FileNotFoundError:
                pass
        stop_process(guest)
        stop_process(host)


if __name__ == "__main__":
    main()
