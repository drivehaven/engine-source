# Source code for the DriveHaven fast NTFS engine

DriveHaven reads and writes NTFS drives with a modified copy of **ntfs-3g 2026.9.28**, a free program released under the GNU General Public License version 2 (library parts: LGPL version 2.1). You are entitled to the source code of that program, including our changes, and you can have it for free.

**Where to get it:** https://github.com/drivehaven/engine-source

For at least three years after we last distribute this version, AgentPrime Ltd offers any third party a complete machine-readable copy of the corresponding source code, for no more than our cost of physically supplying it. This offer does not depend on the web address above still working. To ask, write to contact@agentprime.co.uk with the version number shown in DriveHaven > About [REGISTERED OFFICE ADDRESS for postal requests: see the note in the launch checklist].

## What we changed (so you can see it without comparing files)
All changes are on the Mac side of the program. Each changed file carries a notice saying that it was changed, by whom and when. The on-disk NTFS format is unchanged; the only difference in what is written is how Mac label names are stored (item 2).

1. **Faster disk access on macOS** (`ntfs-3g-rawio.patch`, `ntfs-3g-unix_io-v24.patch`; changes `libntfs-3g/unix_io.c`). Reads in larger blocks with read-ahead, direct disk access that bypasses an extra layer, one lock so the cache and the direct path always agree, optional counters for tuning (switched on only by an environment variable), a one-second cache for file information, and a switch for how often data is flushed (default unchanged).
2. **Mac file labels on NTFS** (`ntfs-3g-xattr-colon.patch`; changes `src/ntfs-3g.c`). macOS stores labels such as Finder tags in names that contain a colon, which NTFS does not allow. The colon is stored as the character U+F022, the same convention Windows Services for Macintosh and Samba use, and turned back when listed.

## Your rights, in short
You may run the program for any purpose, study and change it, share it, and share your changed version, provided you pass on the same rights and the source. The full licence is in the files `COPYING` and `COPYING.LIB` in the source tree and in DriveHaven > About.

## What this offer does not cover
The DriveHaven app and its other helper programs are separate programs by AgentPrime Ltd and are not covered by this offer. macFUSE, which DriveHaven uses to connect the engine to macOS, is a separate product with its own licence and is not part of what we distribute.

ntfs-3g comes with ABSOLUTELY NO WARRANTY, to the extent permitted by law; see the licence in `COPYING`.

[DRAFT: reviewed by an AI reviewer acting as a solicitor, not by a solicitor.]
