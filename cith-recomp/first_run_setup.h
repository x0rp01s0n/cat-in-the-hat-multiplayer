#ifndef CITH_FIRST_RUN_SETUP_H
#define CITH_FIRST_RUN_SETUP_H

/*
 * Called on the process main thread when find_game() could not locate default.xbe
 * beside the executable or in RECOMP_GAME_DIR.
 *
 * 1. Checks the OS user-data directory (%LOCALAPPDATA%/The Cat in the Hat,
 *    ~/Library/Application Support/The Cat in the Hat, or
 *    ~/.local/share/The Cat in the Hat) for an already-imported `game/default.xbe`.
 * 2. If missing, opens a native SDL3 First-Run Setup window with drag & drop and
 *    a large "Select Xbox ISO..." button, validates and extracts the user's own
 *    retail PAL (VU-040) ISO natively in C, writes default input bindings, and
 *    auto-installs the OS Start Menu / Applications shortcut.
 * 3. Sets RECOMP_GAME_DIR, RECOMP_HDD_DIR, RECOMP_SAVE_DIR, RECOMP_USER_DIR,
 *    and RECOMP_INPUT_CONFIG so the game boots immediately afterwards.
 *
 * Returns 1 if the game is ready to launch, or 0 if the user closed the setup window.
 */
int cith_first_run_setup(void);

/*
 * Called when find_game() already succeeded (e.g. dev build or RECOMP_GAME_DIR set):
 * ensures default input bindings exist if RECOMP_INPUT_CONFIG is unset and no local
 * input_bindings.json sits in cwd.
 */
void cith_first_run_ensure_runtime_env(void);

#endif
