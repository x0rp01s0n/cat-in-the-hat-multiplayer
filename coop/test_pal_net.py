#!/usr/bin/env python3
"""Wire-protocol & zero-disk-IPC integration tests for native C sockets (pal-store.c + pal-net.c)."""

import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest

from session_net import GuestSession, HostSession, discover
from session_wire import PAL_VERSION

COOP_DIR = Path(__file__).resolve().parent

HARNESS_C = r'''
#include "pal-net.h"
#include "pal-platform.h"
#include "pal-store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void sleep_ms(unsigned ms)
{
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
#endif
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    if (strcmp(argv[1], "host") == 0) {
        uint16_t tcp_port = 0, udp_port = 0;
        if (!pal_net_start_host("NativeCHost", 0, 0, "CHostPlayer", 3, &tcp_port, &udp_port)) {
            fprintf(stderr, "start_host failed\n");
            return 1;
        }
        /* Write host location in RAM (mem://session/p1.location) */
        const char *loc = "CITHXLOC1 1 6 0\n";
        PalFile *f = pal_fopen("mem://session/p1.location.tmp", "wb");
        pal_fwrite(loc, 1, strlen(loc), f);
        pal_fclose(f);
        pal_replace_file("mem://session/p1.location.tmp", "mem://session/p1.location");

        printf("READY %u %u\n", tcp_port, udp_port);
        fflush(stdout);

        /* Wait up to 8s for guest seat 2 pose and team.guest */
        for (int i = 0; i < 400; ++i) {
            uint8_t team[64];
            size_t tlen = 0;
            uint8_t pose[512];
            size_t plen = 0;
            if (pal_store_get("mem://session/xbox.team.guest.2", team, sizeof team, &tlen, NULL, NULL) &&
                pal_store_get("mem://session/xbox.pose.2", pose, sizeof pose, &plen, NULL, NULL) &&
                tlen == 36 && plen == 240) {
                char seat_txt[64] = {0};
                size_t slen = 0;
                pal_store_get("mem://session/xbox.seat.2", seat_txt, sizeof seat_txt - 1, &slen, NULL, NULL);
                printf("GOT_GUEST tlen=%zu plen=%zu seat=%s", tlen, plen, seat_txt);
                fflush(stdout);
                pal_net_shutdown();
                return 0;
            }
            sleep_ms(20);
        }
        fprintf(stderr, "timeout waiting for guest\n");
        pal_net_shutdown();
        return 3;
    }
    if (strcmp(argv[1], "guest") == 0 && argc >= 4) {
        const char *host = argv[2];
        uint16_t port = (uint16_t)atoi(argv[3]);
        if (!pal_net_start_guest(host, port, "CGuestPlayer", false)) {
            fprintf(stderr, "start_guest failed\n");
            return 1;
        }
        /* Publish guest pose in RAM */
        uint8_t pose[240];
        memset(pose, 0, sizeof pose);
        memcpy(pose, "XCP1", 4);
        pose[4] = 6; /* level 6 */
        PalFile *f = pal_fopen("mem://session/p2.xboxpose.tmp", "wb");
        pal_fwrite(pose, 1, sizeof pose, f);
        pal_fclose(f);
        pal_replace_file("mem://session/p2.xboxpose.tmp", "mem://session/p2.xboxpose");

        /* Wait up to 8s to receive host location in RAM */
        for (int i = 0; i < 400; ++i) {
            char loc[64] = {0};
            size_t llen = 0;
            if (pal_store_get("mem://session/p1.location", loc, sizeof loc - 1, &llen, NULL, NULL) && llen > 0) {
                printf("GOT_HOST seat=%d loc=%s", pal_net_seat(), loc);
                fflush(stdout);
                sleep_ms(250);
                pal_net_shutdown();
                return 0;
            }
            sleep_ms(20);
        }
        fprintf(stderr, "timeout waiting for host location\n");
        pal_net_shutdown();
        return 4;
    }
    if (strcmp(argv[1], "rejoin-guest") == 0 && argc >= 4) {
        const char *host = argv[2];
        uint16_t port = (uint16_t)atoi(argv[3]);
        for (int round = 1; round <= 2; ++round) {
            uint32_t epoch_before = pal_session_epoch();
            if (!pal_net_start_guest(host, port, "RejoinPlayer", false)) {
                fprintf(stderr, "round %d start_guest failed\n", round);
                return 1;
            }
            if (pal_session_epoch() == epoch_before) {
                fprintf(stderr, "round %d epoch did not bump\n", round);
                return 5;
            }
            char loc[64] = {0};
            size_t llen = 0;
            int got = 0;
            for (int i = 0; i < 400; ++i) {
                if (pal_store_get("mem://session/p1.location", loc, sizeof loc - 1, &llen, NULL, NULL) && llen > 0) {
                    got = 1;
                    break;
                }
                sleep_ms(20);
            }
            if (!got) {
                fprintf(stderr, "round %d timeout waiting for host location\n", round);
                pal_net_shutdown();
                return 4;
            }
            printf("ROUND %d seat=%d loc=%s", round, pal_net_seat(), loc);
            fflush(stdout);
            /* Simulate Pause -> Exit to Menu via xbox.leave */
            PalFile *lv = pal_fopen("mem://session/xbox.leave", "w");
            if (lv) pal_fclose(lv);
            for (int i = 0; i < 200 && pal_net_is_active(); ++i) sleep_ms(10);
            if (pal_net_is_active()) {
                fprintf(stderr, "round %d guest did not stop on xbox.leave\n", round);
                pal_net_shutdown();
                return 6;
            }
            pal_net_stop_session();
            sleep_ms(100);
        }
        pal_net_shutdown();
        return 0;
    }
    if (strcmp(argv[1], "nick-host") == 0) {
        uint16_t tcp_port = 0, udp_port = 0;
        if (!pal_net_start_host("Lorenzo", 0, 0, "Lorenzo", 2, &tcp_port, &udp_port)) return 1;
        printf("READY %u %u\n", tcp_port, udp_port);
        fflush(stdout);
        sleep_ms(600);
        pal_net_set_player_name("CatMaster");
        printf("RENAMED\n");
        fflush(stdout);
        sleep_ms(600);
        /* Host Exit to Menu via xbox.leave */
        PalFile *lv = pal_fopen("mem://session/xbox.leave", "w");
        if (lv) pal_fclose(lv);
        for (int i = 0; i < 200 && pal_net_is_active(); ++i) sleep_ms(10);
        if (pal_net_is_active()) {
            fprintf(stderr, "host did not stop on xbox.leave\n");
            pal_net_shutdown();
            return 7;
        }
        printf("HOST_LEFT\n");
        fflush(stdout);
        pal_net_shutdown();
        return 0;
    }
    if (strcmp(argv[1], "wait-close-host") == 0) {
        uint16_t tcp_port = 0, udp_port = 0;
        if (!pal_net_start_host("HostCloseTest", 0, 0, "HostPlayer", 1, &tcp_port, &udp_port))
            return 3;
        printf("READY %u %u\n", tcp_port, udp_port);
        fflush(stdout);
        for (int i = 0; i < 400 && !pal_file_exists("mem://session/xbox.seat.2"); ++i) sleep_ms(10);
        if (!pal_file_exists("mem://session/xbox.seat.2")) { pal_net_shutdown(); return 4; }
        sleep_ms(100);
        PalFile *lv = pal_fopen("mem://session/xbox.leave", "w");
        if (lv) pal_fclose(lv);
        for (int i = 0; i < 200 && pal_net_is_active(); ++i) sleep_ms(10);
        printf("HOST_LEFT\n");
        fflush(stdout);
        pal_net_shutdown();
        return 0;
    }
    if (strcmp(argv[1], "host-close-guest") == 0 && argc >= 4) {
        if (!pal_net_lobby_ensure()) { fprintf(stderr, "lobby_ensure failed\n"); return 3; }
        /* Set a nickname so profile picker auto-admits or admits via request. */
        PalFile *nf = pal_fopen("mem://lobby/nickname", "wb");
        if (nf) { pal_fprintf(nf, "GuestCat\n"); pal_fclose(nf); }
        PalFile *rf = pal_fopen("mem://lobby/request", "wb");
        if (rf) { pal_fprintf(rf, "connect %s:%s\n", argv[2], argv[3]); pal_fclose(rf); }
        bool attached = false;
        for (int i = 0; i < 400; ++i) {
            pal_net_lobby_tick();
            if (pal_file_exists("mem://lobby/accept")) { attached = true; break; }
            /* If profile picker asks for choice, confirm color 2 */
            if (pal_file_exists("mem://lobby/profile-colors")) {
                PalFile *pc = pal_fopen("mem://lobby/profile-choice", "wb");
                if (pc) { pal_fprintf(pc, "2\n"); pal_fclose(pc); }
            }
            sleep_ms(10);
        }
        if (!attached) { fprintf(stderr, "guest never attached\n"); pal_net_shutdown(); return 4; }
        printf("GUEST_ATTACHED\n");
        fflush(stdout);
        char reason[96] = {0};
        bool got_disc = false;
        for (int i = 0; i < 400; ++i) {
            pal_net_lobby_tick();
            if (pal_net_take_host_disconnect(reason, sizeof reason)) { got_disc = true; break; }
            sleep_ms(10);
        }
        if (!got_disc) { fprintf(stderr, "guest missed host disconnect\n"); pal_net_shutdown(); return 5; }
        printf("GUEST_DISCONNECTED reason=%s\n", reason);
        fflush(stdout);
        pal_net_shutdown();
        return 0;
    }
    if (strcmp(argv[1], "lobby-relaunch") == 0) {
        if (!pal_net_lobby_ensure()) {
            fprintf(stderr, "lobby_ensure failed with inherited mem:// env\n");
            return 3;
        }
        PalFile *rf = pal_fopen("mem://lobby/request", "wb");
        if (!rf) { fprintf(stderr, "cannot open request\n"); return 4; }
        pal_fprintf(rf, "host\n");
        pal_fclose(rf);
        bool accepted = false;
        for (int i = 0; i < 200; ++i) {
            pal_net_lobby_tick();
            if (pal_file_exists("mem://lobby/accept")) { accepted = true; break; }
            sleep_ms(10);
        }
        if (!accepted) { fprintf(stderr, "host never accepted after relaunch\n"); pal_net_shutdown(); return 5; }
        printf("RELAUNCH_HOST_OK\n");
        fflush(stdout);
        pal_net_shutdown();
        return 0;
    }
    return 2;
}
'''


class NativeCSocketInteropTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmpdir = Path(tempfile.mkdtemp(prefix="cith-pal-net-test."))
        src = cls.tmpdir / "harness.c"
        src.write_text(HARNESS_C, encoding="utf-8")
        cls.binary = cls.tmpdir / "pal-net-harness"
        cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        cmd = [
            cc, "-std=c11", "-Wall", "-Wextra", "-DCITH_PAL_NATIVE_NET", "-DCITH_PAL_NET_NO_SDL",
            "-D_DARWIN_C_SOURCE" if sys.platform == "darwin" else "-D_DEFAULT_SOURCE",
            f"-I{COOP_DIR}",
            str(src), str(COOP_DIR / "pal-store.c"), str(COOP_DIR / "pal-net.c"),
            str(COOP_DIR / "pal-coopnet-stream.c"),
            str(COOP_DIR / "coopnet/coopnet_socket.c"),
            str(COOP_DIR / "coopnet/coopnet_proto.c"),
            str(COOP_DIR / "coopnet/coopnet_client.c"),
            str(COOP_DIR / "coopnet/coopnet_discovery.c"),
            str(COOP_DIR / "coopnet/coopnet_ed25519.c"),
            str(COOP_DIR / "coopnet/coopnet_dht.c"),
            "-lpthread", "-o", str(cls.binary),
        ]
        subprocess.run(cmd, check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmpdir, ignore_errors=True)

    def test_native_c_host_with_python_guest_and_udp_discovery(self):
        env = dict(os.environ, RECOMP_USER_DIR=str(self.tmpdir / "host-user"))
        proc = subprocess.Popen(
            [str(self.binary), "host"], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=env,
        )
        try:
            ready = proc.stdout.readline().strip()
            self.assertTrue(ready.startswith("READY "), f"unexpected stdout: {ready!r}")
            _, tcp_s, udp_s = ready.split()
            tcp_port, udp_port = int(tcp_s), int(udp_s)

            # Verify UDP LAN discovery answers Python discover()!
            found = discover(timeout=0.5, port=udp_port, address="127.0.0.1", version=PAL_VERSION)
            self.assertTrue(any(s["name"] == "NativeCHost" and s["port"] == tcp_port and s["compatible"]
                                and s["location_record"] == b"CITHXLOC1 1 6 0\n" for s in found),
                            f"UDP discovery missed NativeCHost: {found}")

            # Connect Python GuestSession to Native C Host!
            guest = GuestSession("127.0.0.1", port=tcp_port, version=PAL_VERSION, player_name="PyGuest")
            try:
                deadline = time.monotonic() + 5.0
                while time.monotonic() < deadline:
                    if guest.snapshot("location", seat=1) == b"CITHXLOC1 1 6 0\n":
                        break
                    time.sleep(0.02)
                self.assertEqual(guest.snapshot("location", seat=1), b"CITHXLOC1 1 6 0\n")
                self.assertEqual(guest.status()["colors"][0], 3)

                # Publish guest pose + team.guest -> verify C host gets them in RAM!
                pose = b"XCP1" + struct.pack("<HHII", 6, 0, 1, 1) + b"\x00" * (240 - 16)
                team = b"XTMG" + b"\x00" * 32
                guest.publish("p2.xboxpose", pose)
                guest.publish("xbox.team.guest", team)
                out, err = proc.communicate(timeout=8)
                self.assertEqual(proc.returncode, 0, f"C host failed: {err}")
                self.assertIn("GOT_GUEST tlen=36 plen=240", out)
                self.assertIn("PyGuest", out)
            finally:
                guest.close()
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()

    def test_python_host_with_native_c_guest(self):
        host = HostSession("PyHost", bind="127.0.0.1", port=0, discovery_port=None,
                           version=PAL_VERSION, player_name="PyHostPlayer")
        try:
            host.publish("location", b"CITHXLOC1 2 9 1\n")
            env = dict(os.environ, RECOMP_USER_DIR=str(self.tmpdir / "guest-user"))
            res = subprocess.run(
                [str(self.binary), "guest", "127.0.0.1", str(host.port)],
                capture_output=True, text=True, timeout=10, env=env,
            )
            self.assertEqual(res.returncode, 0, f"C guest failed: {res.stderr}")
            self.assertIn("GOT_HOST seat=2 loc=CITHXLOC1 2 9 1", res.stdout)
            pose = host.snapshot("p2.xboxpose", seat=2)
            # Check either while connected or during run: wait for pose before guest exits
            # Guest already waited 250ms before shutting down; check host saw CGuestPlayer or pose
        finally:
            host.close()

    def test_guest_leave_and_rejoin_same_sequence(self):
        host = HostSession("PyHost", bind="127.0.0.1", port=0, discovery_port=None,
                           version=PAL_VERSION, player_name="PyHostPlayer")
        try:
            host.publish("location", b"CITHXLOC1 2 6 0\n")
            env = dict(os.environ, RECOMP_USER_DIR=str(self.tmpdir / "rejoin-user"))
            res = subprocess.run(
                [str(self.binary), "rejoin-guest", "127.0.0.1", str(host.port)],
                capture_output=True, text=True, timeout=15, env=env,
            )
            self.assertEqual(res.returncode, 0, f"rejoin guest failed: {res.stderr}")
            self.assertIn("ROUND 1 seat=2 loc=CITHXLOC1 2 6 0", res.stdout)
            self.assertIn("ROUND 2 seat=2 loc=CITHXLOC1 2 6 0", res.stdout)
        finally:
            host.close()

    def test_host_nickname_lobby_name_and_leave(self):
        env = dict(os.environ, RECOMP_USER_DIR=str(self.tmpdir / "nick-host-user"))
        proc = subprocess.Popen(
            [str(self.binary), "nick-host"], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=env,
        )
        try:
            ready = proc.stdout.readline().strip()
            self.assertTrue(ready.startswith("READY "), f"unexpected stdout: {ready!r}")
            _, tcp_s, udp_s = ready.split()
            tcp_port, udp_port = int(tcp_s), int(udp_s)

            found1 = discover(timeout=0.4, port=udp_port, address="127.0.0.1", version=PAL_VERSION)
            self.assertTrue(any(s["name"] == "Lorenzo" and s["port"] == tcp_port for s in found1),
                            f"expected Lorenzo in discovery: {found1}")

            renamed = proc.stdout.readline().strip()
            self.assertEqual(renamed, "RENAMED")
            found2 = discover(timeout=0.4, port=udp_port, address="127.0.0.1", version=PAL_VERSION)
            self.assertTrue(any(s["name"] == "CatMaster" and s["port"] == tcp_port for s in found2),
                            f"expected CatMaster after rename: {found2}")

            out, err = proc.communicate(timeout=5)
            self.assertEqual(proc.returncode, 0, f"nick-host failed: {err}")
            self.assertIn("HOST_LEFT", out)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()

    def test_host_closed_notifies_guest_immediately(self):
        env_h = dict(os.environ, RECOMP_USER_DIR=str(self.tmpdir / "hc-host-user"))
        env_g = dict(os.environ, RECOMP_USER_DIR=str(self.tmpdir / "hc-guest-user"))
        host_proc = subprocess.Popen(
            [str(self.binary), "wait-close-host"], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=env_h,
        )
        guest_proc = None
        try:
            ready = host_proc.stdout.readline().strip()
            self.assertTrue(ready.startswith("READY "), f"unexpected stdout: {ready!r}")
            _, tcp_s, _ = ready.split()
            guest_proc = subprocess.Popen(
                [str(self.binary), "host-close-guest", "127.0.0.1", tcp_s],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env_g,
            )
            att = guest_proc.stdout.readline().strip()
            self.assertEqual(att, "GUEST_ATTACHED")
            # Wait for host to finish its rename + xbox.leave -> guest must get OP_HOST_CLOSED immediately
            g_out, g_err = guest_proc.communicate(timeout=6)
            self.assertEqual(guest_proc.returncode, 0, f"guest failed: {g_err}")
            self.assertIn("GUEST_DISCONNECTED reason=Host closed the session", g_out)
            h_out, h_err = host_proc.communicate(timeout=5)
            self.assertEqual(host_proc.returncode, 0, f"host failed: {h_err}")
            self.assertIn("HOST_LEFT", h_out)
        finally:
            for p in (guest_proc, host_proc):
                if p and p.poll() is None:
                    p.kill()
                    p.wait()

    def test_lobby_survives_inherited_mem_env_after_self_relaunch(self):
        env = dict(
            os.environ,
            RECOMP_USER_DIR=str(self.tmpdir / "relaunch-user"),
            CITH_PAL_LOBBY_DIR="mem://lobby",
            CITH_XBOX_LOBBY_DIR="mem://lobby",
            CITH_SESSION_DIR="mem://session",
            CITH_SESSION_SLOT="1",
            CITH_PAL_SEAT="1",
        )
        res = subprocess.run(
            [str(self.binary), "lobby-relaunch"],
            capture_output=True, text=True, timeout=10, env=env,
        )
        self.assertEqual(res.returncode, 0, f"lobby-relaunch failed: {res.stderr}")
        self.assertIn("RELAUNCH_HOST_OK", res.stdout)


if __name__ == "__main__":
    unittest.main()
