# Third-party notices

- **[nfs3-psp-recomp](https://github.com/gutster95/nfs3-psp-recomp)** v0.1.1, Copyright (c) 2026 gutster95, MIT licence (see `LICENSE`).
  Its recompiler is used unmodified; `tools/generate.sh` downloads it at a fixed commit. These files in `src/` started from its runtime and
  were changed for the Dreamcast: `core.c`, `io.c`, `bios.c`, `gte.c`, `gte_fast.h`, `gpu.*`, `cdrom.*`, `sio.*`, `card.*`, `cardfs.c`,
  `mdec.*`, `spu.*`, `raster.*`, `main.c`, `nfs3rt.h`, `rt.h`, `savedata.h`.
- **[psx-spx](https://problemkaputt.de/psx-spx.htm)** by Martin Korth: hardware documentation followed by the runtime.
- The idea of recovering sub-pixel vertices and depth from the GTE is **PGXP**'s, as seen in DuckStation. No code from either was copied.
- **[KallistiOS](https://github.com/KallistiOS/KallistiOS)** and **img4dc** (`cdi4dc`) are needed to build. They are not included.

*Need for Speed* is a trademark of Electronic Arts. PlayStation is a trademark of Sony Interactive Entertainment. Dreamcast is a trademark of SEGA.
This project is not affiliated with, endorsed by or sponsored by any of them.
