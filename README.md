# Need for Speed III: Hot Pursuit for Sega Dreamcast

Unofficial Dreamcast port of the PlayStation game (USA, SLUS-00620).

It is not an emulator core dropped on a disc: the game's MIPS program is translated ahead of time to C by
[nfs3-psp-recomp](https://github.com/gutster95/nfs3-psp-recomp) and compiled for the SH-4 with
[KallistiOS](https://github.com/KallistiOS/KallistiOS). The polygons are drawn by the PowerVR2 and the sound effects and race music are played by
the AICA's own channels.

> **No game data is included.** There is no disc image, music, artwork or generated code here, and none will be provided.
> You need your own disc. The files generated from it must not be published either.

> This port was made with heavy help from AI assistants, directed and tested by a human on real hardware.

Notas técnicas em português: [docs/NOTAS.md](docs/NOTAS.md).

## Status

| Item | State |
| --- | --- |
| Races | Playable on a real Dreamcast: about four races in a row with no freezes (beta 6) |
| Speed | Not locked. Roughly 25-45 fps in races and 15-20 fps in four-car split screen, in Flycast with the CPU limited to 120 MHz to imitate the console. Not measured on hardware |
| Picture | 640x480, with the PS1's vertex wobble and texture warping corrected. Both can be switched off |
| Movies | Native decoder, through the PowerVR's YUV converter |
| Sound | PS1 voices on AICA channels |
| Saves | The PS1 memory card, compressed to about 3 blocks of a VMU |
| Rumble | Puru Puru, derived from sudden losses of speed |
| Two players | Split screen, second controller on port B |

## Building

You need WSL or Linux with KallistiOS 2.3 in `/opt/toolchains/dc/kos`, `genisoimage`, `rsync`, Python 3 and
[`cdi4dc`](https://github.com/Kazade/img4dc) in `~/cdi4dc` (or point `CDI4DC` to it), plus your disc as `.cue` + `.bin`.

```bash
tools/generate.sh /path/to/NFS3.cue      # extracts, packs and translates your disc into work/
tools/wsl_build.sh nfs3                  # test/nfs3.cdi
CD_MB=700 tools/wsl_build.sh nfs3        # same, filling the disc so the game sits on its faster outer edge
```

The VMU screen, save icon and OpenMenu cover come from the game, so they are not here: without them the VMU stays blank. `tools/arte.py`,
`tools/make_vmu_art.py` and `tools/gdtex.sh` make them from your copy.

## Controls

| Dreamcast | Action |
| --- | --- |
| R / L, or A / X | Accelerate / brake |
| B | Handbrake |
| Y | Camera |
| D-pad up / down | Horn / look back |
| Down + Y | Put the car back on the track |
| Start | Pause |
| A+B+X+Y+Start | Back to the console's menu |

A menu before the game offers: everything unlocked, gear shifting on the triggers, unfiltered textures, uncorrected geometry, and
"MOSTRAR TRAVADAS (TESTE)", which shows on screen what caused any frame longer than 100 ms. That menu is in Portuguese.

## Layout

| Path | Content |
| --- | --- |
| `src/` | PS1 hardware on top of KallistiOS: renderer (`pvr.c`), geometry (`gte.c`, `pgxp.*`), sound (`aica.c`), disc, saves |
| `src/host/` | The same runtime on a PC, for diagnosis |
| `tools/` | Code generation, build, artwork and Flycast test scripts |
| `docs/` | Technical notes in Portuguese and input scripts for tests |

## Licence and credits

[MIT](LICENSE), like the project it is based on. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

*Need for Speed* is a trademark of Electronic Arts. This project is not affiliated with, endorsed by or sponsored by EA, Sony or SEGA.
