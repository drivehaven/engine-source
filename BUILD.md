# Building the engine from the published source (for the repository README)

Needs: macFUSE installed from https://macfuse.github.io (provides libfuse and the headers), Xcode command line tools, autoconf/automake/libtool/gettext (Homebrew, https://brew.sh).

```
tar xzf ntfs-3g-2026.9.28-patched-tree-v2.4.tgz
cd ntfs-3g-2026.9.28
./autogen.sh
./configure --with-fuse=external --disable-crypto --disable-shared --disable-ntfsprogs \
  LDFLAGS="-F/Library/Filesystems/macfuse.fs/Contents/Frameworks -framework CoreFoundation"
make
# result: src/ntfs-3g
```
(Recipe from the project's own build notes (PLAN.md). Proven on 2026-12-02 from the clean tree: configure and make succeed and produce `src/ntfs-3g`.) The tarball already contains `configure`, so `autogen.sh` is only needed if you change `configure.ac`.

To see only our changes: apply nothing; compare with the upstream tag 2026.9.28 from the ntfs-3g project, or read the three `.patch` files.

## Privacy sweep before publishing (run on the folder you will publish)
```
sh tools/make-gpl-tree.sh   # does the sweep itself and stops if anything personal is left
```
Anything it lists must be looked at and cleaned.
