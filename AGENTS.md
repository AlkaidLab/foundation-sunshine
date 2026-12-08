# AGENTS.md — foundation-sunshine (linux-migration branch)

AlkaidLab/qiin2333 fork of LizardByte/Sunshine (Windows streaming enhancements).
This workspace ports those enhancements to Arch Linux on the `linux-migration` branch.
Remote: `mine` = user's fork (QiE2035, push target), `origin` = AlkaidLab upstream.

**Target environments:** Arch Linux with **KDE Plasma (Wayland)** and **niri** are the
primary desktops; a generic path is preferred over a desktop-specific one whenever both
exist (PipeWire/PulseAudio for audio, wlr-output-management / X11 / niri IPC before
anything KDE-only). Compositor-specific backends must probe for their tool and degrade
gracefully when it is absent — never assume kscreen-doctor exists.

**Read before touching sensitive areas:**
- `LINUX_MIGRATION_REPORT.md` — what was ported, how, with file/line evidence
- `LINUX_PORT_GAPS.md` — remaining gap backlog (partial / feasible / non-portable); **§十三** 是
  2026-11-30 按代码复核后的权威差异清单，**§十四** 记录 P0/P1 已落地项与 P2 排期（A 17 / C 5 / D 6）

## Build / test / package

```bash
sccache --start-server 2>/dev/null || true      # optional but big win on rebuilds
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
  -DSUNSHINE_ASSETS_DIR=share/sunshine -DSUNSHINE_EXECUTABLE_PATH=/usr/bin/sunshine \
  -DSUNSHINE_ENABLE_CUDA=ON -DCMAKE_CUDA_ARCHITECTURES="$(nvidia-smi --query-gpu=compute_cap --format=csv,noheader | head -1 | tr -d .)" \
  -DCMAKE_C_COMPILER_LAUNCHER=sccache -DCMAKE_CXX_COMPILER_LAUNCHER=sccache \
  -DCMAKE_CUDA_COMPILER_LAUNCHER=sccache -DBUILD_TESTS=ON
ninja -C build sunshine
cd build && ctest          # baseline 2026-12-05 (after the 8ed90a9f sync): 119 suites, 118 pass.
                           # Inside test_sunshine the
                           # headless-only failures are NvhttpApps (needs /usr/share/sunshine/assets)
                           # and EncoderVariants' SetUpTestSuite (needs cap_sys_admin); run it without
                           # -j or the shared Logging tests also lose a race.
                           # ConfigHttpRoutes' cover upload writes platf::appdata() — under a
                           # read-only $HOME, set XDG_CONFIG_HOME to a writable dir or it reports 400.
```

Three source prerequisites are not in this repo (upstream CI clones them into sibling dirs):

- **web UI**: `cmake/targets/web_ui.cmake` defaults `FOUNDATION_UI_DIR` to
  `${PROJECT_SOURCE_DIR}/../ds5-ui-m3e`, and the control-panel submodule pins
  `"foundation-ui": "file:../ds5-ui-m3e"` — check out `AlkaidLab/foundation-ui` at
  `scripts/ci/foundation-ui.sha`, `npm ci`, and point `-DFOUNDATION_UI_DIR=` at it.
  Without it `ninja` fails on `'.../ds5-ui-m3e/package.json', needed by 'web-ui.stamp'`.
  The upstream sibling is read-only here, so this checkout lives at `.cache/foundation-ui`
  (ignored by git). Since pin `3eac607c` the web sources import `@material/web/*`, so a
  reused checkout needs a fresh `npm ci` — `ninja` otherwise fails resolving those imports.
  In this sandbox `~/.npm` is read-only: pass `npm ci --cache $PWD/.cache/npm-cache`.
- **`third-party/build-deps`** is a ~1.8 GB pack; a full fetch is reset by TLS every time.
  Use a sparse partial clone: `git fetch --depth=1 --filter=blob:none origin dist`,
  `remote.origin.partialclonefilter=blob:none`,
  `core.sparseCheckout` keeping only `dist/Linux-x86_64/`, then `git checkout <sha>`.
- `third-party/moonlight-common-c` is a single-branch clone (`+refs/heads/master`); the
  gitlink usually points at the `mic` branch: `git fetch origin '+refs/heads/*:refs/remotes/origin/*'`.

CUDA is the default (`SUNSHINE_ENABLE_CUDA` defaults to ON on Linux; a missing
toolkit just skips the CUDA sources). Setting `CMAKE_CUDA_ARCHITECTURES` to the
local GPU keeps CUDA objects to one architecture; the fallback ladder is slow and
architectures the toolkit removed are filtered out automatically. The CUDA build
dlopen()s `libcuda.so.1` (NVIDIA driver) at runtime and links cudart statically —
no CUDA toolkit is needed to run it, and nothing changes for Moonlight clients.

CUDA adds the NVFBC path and removes the NVENC GPU->RAM->GPU round trip; the
ordinary KMS/Wayland/X11 paths stay compiled in. `SUNSHINE_BUILD_DIR=<dir>
makepkg -f` packages another build tree instead of `build/`.

If `/opt/cuda` is missing (it happened once: no `nvcc`, no cuda package, and the cached
`CMAKE_CUDA_COMPILER` makes configure fail), `-DSUNSHINE_ENABLE_CUDA=OFF` is the fallback —
NVFBC and the zero-copy path drop out, NVENC/VAAPI/KMS still work, and the test results are
identical. Keep the ON recipe for shipping builds; locally cuda 13.5 lives in `/opt/cuda` and
`-DCMAKE_CUDA_ARCHITECTURES=86` covers the RTX 3050. Always reconfigure the existing `build/`:
flipping OFF→ON is a ~14 min incremental rebuild, while a new build directory
re-FetchContent's Boost (~824 MB), which is where a from-scratch configure spends its time.

Session-bus features (clipboard host, GNOME display config, the KWin foreground
producer) are genuinely optional: `cmake/compile_definitions/linux.cmake` defines
`SUNSHINE_HAVE_SDBUS` only when libsystemd is found, and those modules degrade to
inert halves instead of breaking the build. Never include `<systemd/sd-bus.h>`
outside such a guard — `src/platform/linux/sdbus_session.h` and
`mutter_display.h` are the patterns to copy. Verify with a fake pkg-config that
hides libsystemd (recipe and results: LINUX_MIGRATION_REPORT.md §6.25).

The store front's WebP art needs libwebp, also optional: `linux.cmake` runs
`pkg_check_modules(LIBWEBP libwebp)` and defines `SUNSHINE_HAVE_LIBWEBP` only when
found, so a tree without it builds and only WebP art fails to decode
(`src/sparxie/platform.cpp`). PNG/JPEG go through the vendored `src/stb_image.h`,
whose implementation lives in `src/sparxie/art.cpp` — include the header, never
define `STB_IMAGE_IMPLEMENTATION` twice. `tests/sparxie/` is a standalone project
that links CURL::libcurl and libwebp itself; build it with
`cmake -S tests/sparxie -B .cache/sparxie-build` when touching that layer.

Packaging (`packaging/arch-local/`, installs prebuilt tree, no compile in makepkg):
`cmake -B build ...` (refreshes the binary version stamp) → `ninja -C build sunshine`
→ `makepkg -f`. The PKGBUILD derives `pkgver` from that stamp itself
(`<YYYY>.<MMDD>.<HHMMSS>.<commit>`, the string the `Sunshine version:` log line
prints), so the package name always names the build it contains; keep `pkgrel` at 1
and bump it only for packaging-only changes. It also re-links automatically when
the stamp and HEAD disagree. Never run makepkg while ninja is still linking. Never
commit `packaging/arch-local/{pkg,src,*.pkg.tar.zst}`.
User installs packages themselves (sudo needs a password).

## Platform rules (Windows CI builds this repo — do not break it)

- `SUNSHINE_TARGET_FILES` (common.cmake) compiles on **Windows too**. New Linux-only
  sources go in `cmake/compile_definitions/linux.cmake` (`PLATFORM_TARGET_FILES`).
- Tests are GLOB'd on all platforms and `build_win` runs `BUILD_TESTS=ON`: a
  Linux-only test file must be excluded under `if (WIN32)` in `tests/CMakeLists.txt`.
- Windows impls stay inside `#if defined(_WIN32)`; Linux impls after `#else`.
  Gotcha: in `vdd_utils.cpp` the entire Windows half sits in `#if defined(_WIN32)`
  from line 1 — Linux-side `#include`s go after the `#else`, not at the top.
- Un-gating a Windows-only feature for Linux (include move, real capability report)
  is fine only if the Windows branch is byte-identical afterwards.
- New shared-code behaviors must be gated or verified as Windows-neutral; audit with
  `git diff <merge-base>..HEAD -- <shared file>` before pushing, or run
  `python3 tools/audit-windows-parity.py [<base>..<head>]`, which lists every changed
  line that lands inside a Windows-only preprocessor region and fails when a
  `src/platform/linux/` source leaks into the shared build files.

## Architecture boundaries

- Cross-platform session logic: `src/display_device/` (session.cpp, settings.cpp).
  Platform backends: `src/platform/linux/display_device.cpp` (kscreen-doctor), Windows in
  `src/platform/windows/display_device/`.
- VDD (virtual display) Linux backend: `src/display_device/vdd_utils.cpp` `#else` half +
  `src/platform/linux/vdd_edid.*`. VDD state is DRM-persistent — `adopt_orphan_vdd_locked()`
  recovers it after restart; never recreate what `live_virtual_display_connector()` can adopt.
- Tray owns a single main-thread event loop on Linux. Any shutdown/restart raised off the
  main thread must wake it via `system_tray::end_tray()` (init_tray installs a shutdown
  watcher — keep it). `tray_update()` from helper threads is the established pattern.
- HDR analyzer feeds `encode_device_t::hdr_luminance_stats`; constants come from
  `video_hdr_metadata.h` (`detail::st2084_*`) — do not re-derive PQ math
  (widespread fractions `c3=2399/...`, `m2=×32` are wrong; 100 nits ⇒ signal 0.5081).
  It handles both transfers: `frame_t::transfer` picks PQ or HLG (ARIB STD-B67 inverse
  OETF + BT.2100 OOTF), but the histogram buckets and every percentile stay in the **PQ
  signal domain** (HLG nits are converted with `nits_to_pq` before binning) — building the
  LUTs from the HLG signal while binning in PQ silently returns the wrong nits (a neutral
  0.75 code read 76 nits instead of 203). `analysis_max_nits` is 10000 for PQ and
  `min(hlg_peak_nits, 10000)` for HLG. Gate analysis with
  `hdr_luminance_transfer_analyzable()`, not `colorspace_is_pq()`.

## Known gotchas

- Sunshine runs with file capabilities ⇒ `AT_SECURE`: `secure_getenv` hides
  `XDG_RUNTIME_DIR`, so `sd_bus_open_user()` fails in-process — use
  `platf::sdbus::open_user_bus()` (`src/platform/linux/sdbus_session.h`).
- `popen` children inherit listening sockets and can hang forever — use the bounded
  `vdd_utils::run_logged()` (fork/exec, closes fds, 10s kill).
- kscreen-doctor needs the session env (`WAYLAND_DISPLAY` + bus); it rejects decimal
  refresh in `mode.WxH@refresh` — fractional rates go by mode id.
- NVIDIA: forcing a connector on through its `status` node emits only a
  **connector-level** uevent, which KWin ignores — kwin 6.8
  `src/backends/drm/drm_backend.cpp:174` monitors `("drm", "drm_minor")` and
  `:190-191` drops every sysname that is not a `cardN` primary node, so the output
  stays invisible to KScreen ("Output with name or uuid DP-2 not found") and the
  session dies later as a 503 on the mode set. Write `change` to
  `/sys/class/drm/<card>/uevent` after forcing the connector
  (`notify_compositor()` in vdd_utils.cpp), and treat "KScreen lists the output" as
  the only proof it is usable — a connector left `enabled` while `disconnected`
  keeps a stale encoder that proves nothing. That activation is one-shot: racing it
  with the pidfd master-steal SETCRTC makes KWin fail its atomic commit and drop
  the output permanently. Compositor first, steal only for compositors that cannot
  be observed (`wait_for_compositor_output` in vdd_utils.cpp). Forced-off still
  reads as plain "disconnected" in sysfs — enumeration must consult
  `vdd_utils::offlined_physical_connectors()`.
- kscreen-doctor exits 0 on failures (`Output ... not found`, `applying config
  failed!`) — verdicts must parse the output text, never the exit code alone.
- `BOOST_LOG` `"...sv"` literals need `using namespace std::string_view_literals`.
- OpenSSL on this box is 4.x, which broke three things at once and will break them again on a
  fresh checkout: `ASN1_BIT_STRING` is opaque (use `ASN1_STRING_get0_data/_length`),
  `X509_get_subject_name()` returns a **const** name (build your own `X509_NAME` instead of
  `X509_NAME_add_entry_by_txt` on it), and the CN fallback for hostname verification is gone
  (`openssl verify -verify_hostname localhost` on a CN-only self-signed cert reports
  `error 62 … hostname mismatch` while a chain-only check passes). `crypto::gen_creds()`
  therefore emits a `subjectAltName` when the CN looks like a host. Build that extension as a
  GeneralNames sequence via `X509V3_EXT_i2d`; handing an IA5 string to
  `X509_EXTENSION_create_by_NID` produces a cert OpenSSL refuses to parse
  (`ossl_x509v3_cache_extensions:invalid certificate`).
- Only one sunshine instance at a time (ports 47984/47989/47990/48010).
- The virtual touchscreen only reaches KWin when its `org.kde.KWin.InputDevice` object gets
  `outputName` + `mapToWorkspace` (`src/platform/linux/kwin_input_device.cpp`); with no output
  KWin drops touch events outright. KWin publishes that object only after libinput reports
  `deviceAdded`, so `sync_our_touch_devices()` resolves it by introspection — the node-named
  path first, then the children of `/org/kde/KWin/InputDevice` matched by their `sysName`
  property — and retries for `kObjectWaitBudget` (2 s, 50 ms steps) before warning. A refused
  write is not retried; do not go back to guessing the path from `/sys/class/input`.
- `kscreen-doctor -o` takes ~23 ms when idle but **seconds** while KWin re-enumerates after a
  uevent — never let one probe timeout decide anything. Use the tri-state compositor probe with
  `kCompositorSurfaceBudget` (15 s) in `vdd_utils.cpp`; `kscreen_backend.h:kProbeTimeout` is
  still 1.5 s and now only costs a retry round (~4 s extra before the display comes up).
- "Client connects but nothing streams" is usually the **UDP data plane**, not our code: RTSP
  all 200, `CLIENT CONNECTED`, mouse deltas flowing, then two
  `Initial Ping Timeout [src/stream.cpp:4553:recv_ping]` after ~10 s. Check with
  `grep "Received ping"` (no hits = not a single datagram arrived, so not a payload/address
  mismatch — matching is keyed by the session id in the payload, and the socket binds the
  wildcard address) plus `endpoint_auto_refresh … probes_received=0`. Compare the successful
  session's `Control peer address` (`sunshine.log.1`) with the failing one: a TCP-only tunnel
  (EasyTier `private_mode`, local proxy rewriting 47984/47989/48010 to the host's own tunnel
  address) carries the control plane while dropping 47998/48001 entirely.
- `test_ds5_tuning.cpp` and `test_ds5_button_map.cpp` are excluded from the aggregate
  `test_sunshine` on non-Windows builds (`tests/CMakeLists.txt`): the tuning suite needs
  `DS5_TUNING_TEST_NATIVE_PATH`, which only its own `ds5_tuning_unit_tests` target defines,
  and the button-map suite needs the vendored ds5 core that only the WIN32 link line adds.
  Both run as their own ctest entries — do not "fix" them by defining the macro globally.
- The native NVENC encoder is wired in on Linux: `src/nvenc/linux/nvenc_cuda.*` (the `nvenc_base`
  subclass talking to the driver) plus `src/nvenc/linux/nvenc_device.*` (`nvenc_device_t`, the
  `platf::nvenc_encode_device_t` that takes **host-memory** frames, converts with swscale to
  NV12/P010/YUV444P/YUV444P16 and uploads planes with `cuMemcpy2D`). `video.cpp`'s Linux
  `encoder_t nvenc` therefore uses `encoder_platform_formats_nvenc(mem_type_e::system, nv12, p010,
  ayuv, yuv444p16)`, not the avcodec `hevc_nvenc` path; every Linux display backend
  (`kmsgrab.cpp` twice, `wlgrab.cpp` twice, `x11grab.cpp`, `portal_display.cpp`) overrides
  `make_nvenc_encode_device()`. `dev_type` must stay `system` until the CUDA texture (`cuda::img_t`
  `tex_t`) path exists — it is also what `reset_display`/`platf::display()` select the capture
  backend with. Probe (`nvenc_encoder_probe`, ctest `nvenc_encoder_integration`) links the sources
  standalone, so it needs the `log_severity_stub.cpp` / `config_globals_stub.cpp` stand-ins,
  `-no-pie` (BOOST_LOG emits PC32 relocations) and the ffmpeg libraries (the HDR10+ metadata code
  calls `av_dynamic_hdr_plus_to_t35`). Colour correctness is checked end-to-end by the probe's
  `NVENC_PROBE_COLOR_DUMP` / `NVENC_PROBE_COLOR_RESIZE_DUMP` hooks plus `tools/test-nvenc-color.sh`
  (ctest `nvenc_color_integration`): a four-quadrant BGRA pattern is encoded and the decoded YUV is
  asserted against BT.709 limited-range maths. The device keeps the negotiated colourspace in
  `staged_colorspace` — use that in `convert()`, never the base class `encode_device_t::colorspace`
  (only `make_encode_device()` fills it; a standalone device otherwise converts as full range).
  Dolby Vision is verified the same way: `NVENC_PROBE_DV_DUMP` splices the shared
  `dolby_vision::rpu_injector_t` into a native NVENC access unit (+152 bytes, one UNSPEC 62 NAL with
  the `0x01 0x19` prefix), which is also why the probe links `src/video_dolby_vision.cpp`; whether a
  Dolby-capable client actually lights up still needs real hardware.
  `use_external_context()` lets a caller own the CUDA context
  (that is how a future CUDA capture backend will share FFmpeg's `AVCUDADeviceContext::cuda_ctx`);
  the owner must keep it alive until the encoder is destructed, because the destructor pushes it
  again to unregister the surface — the probe covers both orders.
- `src/ds5/tuning_runtime.h:native_path_compiled()` is false off Windows by design, so the
  tuning page reports the native keys as UNAVAILABLE on Linux; only the analysis keys
  (`src/haptics/authored_ir.cpp`) have a Linux consumer.
- "API returned 200" proves nothing for Windows-backed features: `/api/hdr-enhanced/config`
  answers `supported:false` with an empty catalog (route registered in
  `src/confighttp/integrations.cpp:98`; there is no `/api/image-enhancement/*` route), `pre_encode_filter` stores and reads but
  `strip_unusable_pre_encode_filter()` (`src/video.cpp:4531-4544`) drops it with a warning at
  stream time, and PyroWave's advertisement/dispatch blocks are compiled out (`#ifdef _WIN32` at
  `src/rtsp.cpp:1374` and `src/video.cpp:3215-3224`), so a client selecting it gets 415.
  `/api/system-load` (src/system_load_stub.cpp), the four empty doctor fields
  (src/doctor/doctor_os.cpp:477-494) and the touch-keyboard settings belong to the same bucket.
  Clipboard file transfer landed upstream in #1385 (`src/file_transfer/`, shared host sources,
  so Linux serves `POST /api/v1/file-transfer/offers` and Range downloads with the service
  user's permissions) but offers are normally registered by the Windows GUI agent when the
  user copies files — on Linux the route exists with no producer, so do not advertise
  "copy files to the client" as a Linux feature.
- Window capture (`capture_target=window` + `window_title`) is an X11-only crop: `misc.cpp` routes it
  to the X11 backend, `x11grab.cpp` resolves the window by EWMH title and returns `reinit` when it
  moves/closes. Wayland still streams whole displays through the ScreenCast portal (libpipewire
  consumer landed; wiring and the source picker are pending) and says so —
  `tools/portal_probe.cpp` reports the session's ScreenCast capabilities (version 6, monitor/window/
  virtual, three cursor modes on this box). The session lifecycle is now proven on this box by
  `tools/portal_session_probe.cpp` (CreateSession code=0, session handle, Session.Close, <100 ms).
  The client half lives in `src/platform/linux/portal_screencast.{h,cpp}` (`screencast_t`:
  open/capabilities/create_session/select_sources/close) and is covered headlessly by
  `tests/portal/stub_portal.cpp` + `tools/test-portal-client.sh` (ctest `portal_client_integration`):
  it starts a private `dbus-daemon` and **must** export `DBUS_SESSION_BUS_ADDRESS` at it, because
  `sd_bus_open_user()` prefers that variable over `XDG_RUNTIME_DIR/bus` and the stub otherwise
  lands on the user's real bus and loses the name with `-EEXIST`. `Start`/`OpenPipeWireRemote` are
  implemented (`screencast_t::start`/`open_pipewire_remote`, the fd dup'd because sd-bus owns the
  message's copy). The frame consumer is `src/platform/linux/portal_capture.{h,cpp}`
  (`pw_context_connect_fd`, `SPA_MEDIA_SUBTYPE_raw` + fixed `SPA_VIDEO_FORMAT_size`, **no**
  framerate property — a framerate or `SPA_POD_CHOICE_RANGE_Rectangle` in that pod makes both ends
  fail with `no more input/output formats`; clamp writes to `spa_data.maxsize` and always
  `pw_thread_loop_stop` before destroying the stream). `tests/portal/pipewire_capture_probe.cpp` +
  `tools/test-pipewire-capture.sh` run it as ctest `pipewire_capture_integration` on a private
  `dbus-daemon` + `pipewire` **and** `wireplumber` (without the session manager the two streams
  never link). The capture backend is `src/platform/linux/portal_display.{h,cpp}`: on a Wayland
  session `misc.cpp`'s `display()` tries it first for `capture_target=window` (source type follows
  `capture_target`, cursor mode `embedded`, `mem_type` must be `system`, `is_hdr()` is false because
  the portal does not forward the output's HDR state) and falls back to whole-display capture with a
  warning. `Start` shows the portal's own picker unless the session can be restored: the client passes
  the token from the last `Start` back through `SelectSources` (`persist_mode = 2`), and
  `src/platform/linux/portal_token.{h,cpp}` keeps it in `<appdata>/portal_restore_token_monitor` /
  `_window` — file names come only from our own `[a-z0-9_-]` keys, tokens are validated (≤ 4096 bytes,
  no control characters) and written atomically. `screencast_t::start_session()` owns the whole
  create/select/start sequence and retries once without the token when the portal refuses it
  (`used_token` reports which one was accepted, so the caller can forget a stale file); the stub
  models that with `STUB_PORTAL_REJECT_TOKEN`, and the probe runs a second scenario for it.
  A session that dies (closed window, revoked source, portal exit) announces itself with the
  session's `Closed` signal: the client subscribes in `create_session()`, `session_closed()` pumps
  the bus non-blockingly, and `portal_display`'s capture loop ends the stream on it — without that
  check a dead PipeWire node simply stops delivering frames and the client freezes with no log.
  The stub models it with `STUB_PORTAL_CLOSE_AFTER_START` and the probe runs a third scenario. A portal may still pop the picker; which monitor or
  window is streamed is always the user's click, not something code can choose — never claim portal
  capture is end-to-end verified without a real session. Frame copying is `copy_frame_rows()` in `portal_capture.h` (padding trimmed,
  truncated rows zero-filled) with `portal_frame_copy_unit_tests`.
  The one trap that cost three portal crashes: build `a{sv}` entries in a single
  `sd_bus_message_append (m, "{sv}", key, "s", value)`; splitting it into `append("s")` +
  `append("v","s")` fails with -ENXIO, sends an empty dict, and the portal then aborts at
  `xdp-session.c:296` because it has no `session_handle_token`. Pass both tokens, and remember
  `Request.Response` is **unicast** to the caller, so only the calling connection sees it.
  The lookup itself lives in `src/platform/linux/x11_window_lookup.{h,cpp}` and is verified headlessly
  by `tools/test-x11-window-capture.sh` (Xvfb + xmessage + `tools/x11_lookup_probe.cpp`); ctest
  registers it as `x11_window_lookup_integration` on machines that have Xvfb and xmessage, so run
  the full suite after touching the lookup. Streaming the crop still needs a real session.
- `is_hdr()` is implemented by kmsgrab and by `drm_hdr_probe` for wlgrab/x11grab (output name →
  DRM connector → `HDR_OUTPUT_METADATA`). "Default whole-screen" X11 sessions resolve the RandR
  output whose CRTC covers the root origin (`src/platform/linux/x11_output_lookup.{h,cpp}`), so
  they have a name to probe too. The remaining hole is the **X11 HDR switch**
  (`display_device.cpp:1819-1836` refuses; XRandR has no HDR property to write) — never claim
  the Linux side can turn HDR on for X11.
- Physical-screen privacy modes (`physicalScreenMode=off|artwork`, `vdd_privacy_screen`) are Windows-only:
  `read_physical_screen_mode()` turns anything but `follow_host` into a 400 on Linux, and
  `creencast`-unrelated `FoundationPhysicalScreenModes` is only advertised under `#ifdef _WIN32`
  (`src/nvhttp.cpp`). `warn_unsupported_platform_options()` warns when the config keys are set —
  implement the Linux "turn physical outputs off" path only with a proven recovery path, a crash
  must not leave the user's screen dark. `src/remote_connect/` (EasyTier) compiles on Linux and its
  routes exist, but `runtime_t::start()` returns `installation_required_error` because the bundled
  core is a Windows package; `remote_connect_enabled` defaults to `bundled_runtime_available`
  (false here), so never claim remote-connect works on Linux.
- Capture loops pace with `frame_pacing::pacer_t` (`src/platform/linux/frame_pacing.h`): the group
  is anchored to the first frame's `frame_timestamp`, keeps the absolute phase `start + n*period`,
  and is dropped on a missed slot. Do not reintroduce `next_frame = now + delay` re-anchoring.
- Upstream #1498's first-DV-RPU gate covers all three sessions now: nvenc/amf in their
  `encode_frame`, avcodec in `encode_avcodec()` before `dolby_vision_.stage()` (hold drops the
  frame, idr/timed_out forces an I frame, a missing RPU disables DV for the session).
- Away Mode (`/sleep` with `sleep_mode=away`) is real on Linux now: `src/platform/linux/away_mode.cpp`
  holds a logind `Inhibit("idle")` fd for the whole time and switches the display with
  `kscreen-doctor --dpms off/on` — KDE Wayland only, because X11 would need `xset` (not installed)
  and niri has no helper. Sessions without either keep the system awake and log what they skipped;
  `/sleep` still answers 200, so check the "Away Mode: …" line for what actually happened.
- Default-sink ownership is ownership-aware (`src/platform/linux/audio.cpp`): restore only when
  the controller still owns the default sink; a user's mid-stream choice wins.
- `/api/runtime/system` is real on Linux (`src/platform/linux/system_load_linux.cpp`); GPU fields
  are empty when NVML is absent. `tools/audit-windows-inventory.py` lists Windows sources with no
  Linux account — run it after every upstream sync.
- `src/remote_usb/virtual_touchscreen_device.*` is in no cmake list (dead files); the live
  touch device is inputtino's uinput touchscreen (`src/platform/linux/input/inputtino.cpp`) —
  do not wire the dead files up.

## Windows parity conventions (enforced — the user audits these)

- **Canonical identifiers live in shared headers; never re-hardcode them.**
  `ZAKO_NAME`/`VDD_NAME` (globals.h), ST2084 constants (`video_hdr_metadata.h`
  `detail::st2084_*`; the fractions "c3=2399/4096×32" and "m2=×32" found in the wild
  are wrong), per-client physical-size classes, VDD state strings
  (`classify_vdd_state`), clipboard wire constants. If a Linux file spells one of
  these as a literal, that is a bug.
- **Port semantics, not just the happy path.** When mirroring a Windows behavior,
  diff the Windows implementation's acceptance bounds, defaults, and tolerances and
  reproduce them (e.g. `parse_vdd_resolution` accepts any positive WxH with an
  x/X separator — do not invent extra clamps). Feasibility filtering belongs where
  the Windows side has it (driver / EDID generator).
- **User-visible naming must match Windows.** The virtual display's EDID name is
  `ZAKO_NAME` ("Zako HDR"); anything Linux renames differently is a divergence.
  Note KDE prepends the PnP vendor letters ("UQD") decoded from the EDID
  manufacturer ID — inherent to EDID, not a naming mismatch.
- After porting, grep the touched Linux files for literals duplicating shared
  constants and for leftover divergences; the user spot-checks names and numbers.

## Conventions

- Commit per logical step; tag each feature milestone (`v0.1-linux-base` …
  `v0.9.3-linux-upstream-sync` ladder — continue it). User reads Chinese.
- Commit messages: English, conventional-commit style (`feat(linux): …`).
- Do not delete or "clean up" the two MD docs above; update them when landing work.
