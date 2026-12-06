# zstd 1.5.6

Zstandard, the compressor for thin spectators' stream (`docs/ONLINE.md` "Thin spectators"): each frame of the server copy's drawing goes
compressed against the frame the client got before it.

- **Source:** `https://github.com/facebook/zstd/releases/download/v1.5.6/zstd-1.5.6.tar.gz`, SHA-256
  `8c29e06cf42aacc1eafc4077ae2ec6c6fcb96a626157e0593d5e82a34fd403c1` (the release's published `.sha256`).
- **What is here:** the release's `lib/zstd.h`, `lib/zstd_errors.h`, `lib/common`, `lib/compress` and `lib/decompress`, unchanged,
  without the x86-64 assembly (`huf_decompress_amd64.S`: the build defines `ZSTD_DISABLE_ASM`), the dictionary builder, the legacy
  formats and the deprecated API. `LICENSE` is the release's BSD license, the one wotlane uses it under (zstd is dual-licensed BSD or
  GPLv2).
- **Built** by `native/net/CMakeLists.txt` as the static library `wotm_zstd`, linked into `wotm_net`, so the server, the native game
  and the browser build all have it, with no system library.
- **To update:** replace the five items above from a newer release, check the tarball against its published SHA-256, and change the
  version and checksum here.
