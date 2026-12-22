# DriveHaven NTFS engine: source

**Looking for the app?** DriveHaven is a small Mac menu bar app that lets a Mac read and write Windows (NTFS) drives, ejects drives cleanly and checks drives and cards. NTFS read and write is free. No telemetry, no subscription. Download, install guide and the "NTFS on a Mac" guides: **https://drivehaven.github.io/**. It needs the free [macFUSE](https://macfuse.github.io) component, and is not yet signed with an Apple developer certificate, so macOS warns the first time you open it.

This repository holds the source of the NTFS engine that ships inside [DriveHaven](https://github.com/drivehaven), a Mac menu bar utility for drives. The engine is a modified build of **ntfs-3g 2026.9.28** (Tuxera Inc. and contributors), licensed under the **GNU GPL version 2** (library parts under the **LGPL version 2.1**).

This is the source we are required to publish, and it is what the shipped engine is built from. It is **not** the DriveHaven app itself.

## What is in here
- `ntfs-3g-2026.9.28/`: the full patched source tree, with the licence texts `COPYING` and `COPYING.LIB`.
- `ntfs-3g-rawio.patch`, `ntfs-3g-unix_io-v24.patch`, `ntfs-3g-xattr-colon.patch`: our three changes, as separate patch files so you can see exactly what differs from upstream.
- `BUILD.md`: how to build the engine yourself.
- `NOTICES.md`: the open-source notices that ship with the app.
- `SOURCE-OFFER.md`: the written offer for the source.

## Check that the shipped engine matches this source
`BUILD.md` explains how to build the engine from this tree. A build from this source gives machine code identical to the engine in the installer; only the code signature differs.

## Questions
contact@agentprime.co.uk. DriveHaven is a product of AgentPrime Ltd (England and Wales, company number 17073425). It is not made or endorsed by Tuxera, Apple or Microsoft.
