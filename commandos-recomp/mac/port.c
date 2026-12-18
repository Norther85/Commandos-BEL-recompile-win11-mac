/*
 * Commandos: Behind Enemy Lines, natively on macOS (and Linux): the port's
 * whole host, on pcrecomp's win32hle (runtime/win32hle/apphost.h).
 *
 * C:\ is the game's folder: the CD's COMANDOS folder as it is, or an
 * installed copy. D:\ is the CD (--cd, a folder tools/macport/disc.py made from
 * the .cue/.bin): the game looks for it at the start of a mission (a CD-ROM
 * drive with TBTP.AFP, whose extent reaches the disc's second data track), and
 * takes a movie that will not play (runtime/win32hle/amstream.c) for a missing
 * CD. Its music is streamed from WARGAME.DIR (DATOS\MUSICA) through Miles: the
 * redbook code is there but never opens the CD, so the audio tracks stay
 * unplayed, as on Windows.
 *
 * The registry key the original installer wrote (INSTALL\setup.ins): DirCd and
 * DirIns. Without it the game stops at start-up with "DIRECTX 5 NOT FOUND".
 * Both are the game's folder, as the Windows host has them.
 */
#include "apphost.h"

static const apphost_reg registry[] = {
    { APPHOST_HKLM, "SOFTWARE\\Pyro\\Commandos\\1.0", "DirCd", "$GAME" },
    { APPHOST_HKLM, "SOFTWARE\\Pyro\\Commandos\\1.0", "DirIns", "$GAME" },
    { 0, NULL, NULL, NULL },
};

/* Commandos carries its own copy of Miles' DirectSound mixing and reaches into
 * Miles' sample and driver structures when Miles opens DirectSound. Without
 * DirectSound it asks for waveOut and uses Miles' API alone. */
static void setup(int argc, char **argv) {
    (void)argc, (void)argv;
    hle_mss_waveout_only = 1;
}

static const apphost_game game = {
    .title = "Commandos: Behind Enemy Lines",
    .id = "commandos",
    .exe = "Comandos.exe",
    .registry = registry,
    .setup = setup,
};

int main(int argc, char **argv) { return apphost_main(&game, argc, argv); }
