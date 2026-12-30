# MP4 Splitter (WebAssembly)

Browser-based, lossless WebAssembly port of **MP4Splitter** from **MP4Tools 3.8** (downloaded from [SourceForge `mp4joiner`](https://sourceforge.net/projects/mp4joiner/)), built specifically to run fast and lightweight on **Android browsers**.

## Why it is fast on Android

Instead of compiling all of FFmpeg (~25–30 MB WASM download), this project replaces `MP4Splitter`'s `ffmpeg -c:v copy -c:a copy` backend with a standalone, zero-dependency **C → WebAssembly** ISO BMFF splitter (**47 KB** `mp4split.wasm`, zero imports):

- **Zero-copy media handling:** Only top-level MP4 box headers and the `moov` metadata box are loaded into WASM memory. Video/audio payload bytes (`mdat`) remain in the original `File`/`Blob` and are assembled via `Blob.slice(...)`.
- **Lossless, no re-encoding:** Copies original encoded packets and codec configuration (`avcC`, `hvcC`, `esds`, `vpcC`, `av1C`, `dOps`, etc.) untouched.
- **Accurate A/V sync & orientation:** Rebuilds `stts`, `ctts` (v0 & v1 negative offsets), `stss`, `sdtp`, `stsc`, `stsz`, `stco`/`co64`, and `elst` edit lists (including open-GOP HEVC leading frames and Android portrait rotation matrices).
- **Faststart output:** Places `moov` before `mdat` so clips start playing immediately in mobile browsers and messaging apps.
- **No special server headers:** Requires no `SharedArrayBuffer` / COOP / COEP headers.

## Features (matching MP4Splitter + mobile modes)

- **Split Points mode** (MP4Splitter workflow): Scrub with keyframe ticks, time entry (`HH:MM:SS.mmm`), `±1s` / `±1f` / Prev & Next Keyframe controls, add split points, check/uncheck individual segments, remove individual points or clear all.
- **Time Range mode**: Trim a single clip with Start/End inputs or `Use Current`, live resolved lossless range preview, optional snap-end-to-keyframe, and range preview playback.
- **Equal Parts mode**: Split by **number of parts** (2–100) or by **duration** (15s, 30s, 1m, 3m, 5m, or custom seconds).
- **Direct MP4 URL mode (HTTP Range):** Paste any CORS-enabled direct `.mp4` link to read only box headers/`moov` and fetch only the cut byte ranges (no full-file download; falls back to full download if the server allows CORS without Range support).
- **Copyable `yt-dlp` helper:** Pasting a YouTube link displays a safely shell-quoted `yt-dlp` command (e.g. for Termux on Android or desktop) to save a compatible H.264/AAC MP4 and open it here — since pure static GitHub Pages cannot fetch YouTube directly due to CORS and player/bot restrictions.
- **Export**: Preview each clip inline, **Download**, **Download All**, or Android **Share** (when Web Share Level 2 file sharing is supported).

## Project Layout

- `src/mp4split.h`, `src/mp4split.c`, `src/wasm_mem.h` — Standalone C ISO BMFF parser & lossless segment builder (zero libc dependencies on `wasm32`)
- `src/cli_test.c` — Optional native CLI harness for host testing
- `web/mp4split.wasm` — Compiled WebAssembly engine (~47 KB, zero imports)
- `web/mp4split-wasm.js` — Zero-copy `File`/`Blob` wrapper around the WASM exports
- `web/remote-mp4.js` — Direct CORS-enabled MP4 URL loader (HTTP Range) & safe `yt-dlp` command builder
- `web/index.html`, `web/styles.css`, `web/app.js` — Mobile-first browser UI
- `build.sh` — Rebuilds `web/mp4split.wasm` using `clang --target=wasm32` + `wasm-ld` (no Emscripten required)
- `tests/test_wasm.js` — End-to-end Node.js test suite verified with `ffprobe` & `ffmpeg`
- `upstream/MP4Tools-3.8/` — Optional local reference (original MP4Tools 3.8 source from SourceForge, ignored by git)

## Deploy & Run Straight from GitHub Pages (Zero Python / Zero Server)

There is **no Python or backend dependency** at runtime — [web/](web/) is 100% static HTML, CSS, JavaScript, and the prebuilt `47 KB` `mp4split.wasm` binary.

1. Push this repository to GitHub (default branch `main`).
2. In your GitHub repo go to **Settings → Pages → Build and deployment**:
   - **Recommended:** Select **Source: GitHub Actions**. The included [`.github/workflows/pages.yml`](.github/workflows/pages.yml) publishes `./web` directly to `https://<username>.github.io/<repo>/` (no build step, ~117 KB total).
   - **Alternative (no Actions):** Select **Deploy from a branch → `main` → `/ (root)`**. Root `index.html` redirects straight to `./web/`.
3. Open your GitHub Pages URL directly in Chrome, Firefox, or Samsung Internet on Android and pick any local MP4 file — splitting runs 100% in the browser on your device.

You can also host the contents of `web/` directly in any existing GitHub Pages repository (e.g., as a subfolder like `https://<username>.github.io/mp4splitter/`) — all asset URLs are relative and `mp4split.wasm` resolves via `import.meta.url`.

## Standalone Android APK (with `yt-dlp`, No Browser CORS Limit)

Because browsers enforce CORS on YouTube, a separate native Android app lives in [android/](android/) (leaving `web/` and GitHub Pages unchanged). It embeds `youtubedl-android` (`0.18.1`, with `yt-dlp` + `ffmpeg`) and reuses [src/mp4split.c](src/mp4split.c) natively via NDK/JNI.

- Built automatically via [`.github/workflows/android-apk.yml`](.github/workflows/android-apk.yml) (`arm64-v8a`) and signed with a persistent release PKCS12 keystore stored in GitHub Secrets so future APK versions upgrade cleanly in place.
- Responsive single-column phone UI and two-column tablet workspace (`layout-sw600dp`) with safe cutout/gesture-bar insets.
- Supports downloading either **Video (MP4)** or **Audio (MP3)**, sharing YouTube/video URLs or local `.mp4` files from any Android app directly into **MP4 Splitter**, updating `yt-dlp` in-app, and saving outputs straight to `Movies/MP4Splitter/` (or `Music/MP4Splitter/`).

## Build & Test (Optional — Only When Modifying C Source)

```bash
# Build web/mp4split.wasm (use `bash` if filesystem is mounted noexec)
bash build.sh

# Run automated WASM test suite (requires node, ffmpeg, ffprobe)
node tests/test_wasm.js
```

To compile the optional native CLI test harness on systems where `/mnt/sdcard` is `noexec`:

```bash
clang -O1 -g -Wall -Wextra -Werror -fsanitize=undefined src/mp4split.c src/cli_test.c -o /tmp/mp4split_cli
/tmp/mp4split_cli info input.mp4
/tmp/mp4split_cli split input.mp4 out.mp4 0 5000 0 1
```

## Limitations

- **Keyframe-aligned starts:** Lossless splitting without re-encoding always starts on a keyframe (`<=` requested start in Time Range mode, nearest keyframe for split points).
- **Non-fragmented MP4 only:** Standard `ftyp`/`moov`/`mdat` MP4, M4A, M4V, and MOV files are supported (faststart or `moov`-at-EOF). Fragmented MP4s (`moof`/`mvex`, e.g., raw DASH segments) are detected and rejected cleanly.
- **Browser preview codecs:** Some codecs (e.g., HEVC on older devices) may not preview in `<video>`, though lossless splitting still works.
