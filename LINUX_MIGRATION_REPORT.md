# Foundation Sunshine Linux（Arch Linux）迁移报告

- **基线**：`linux-migration` 分支（包版本跟随二进制版本戳，如
  `2026.1022.161750.430c3c02-1`；同步链为 `ed415026`（上一个同步点，tag
  `v0.9.3-linux-upstream-sync` 指向 `0e2a6a11`）→ `7a0995e2`（2026-10-22，33 个提交）→
  `c211d711`（测试清理）→ `0219abe2`（2026-10-23，#1175），当前与 `origin/master` 差距 0）
- **对象仓库**：`foundation-sunshine`（LizardByte/Sunshine 的 AlkaidLab 增强分支）
- **目标环境**：Arch Linux / CachyOS（x86_64_v3，KDE Plasma + Wayland 与 niri 双目标，PipeWire，
  NVIDIA RTX 3050 Mobile / Ampere sm_86）
- **用途**：本文档记录**当前状态**——Linux 侧已具备什么、证据在哪、边界在哪。
  待办与未完成项见 `LINUX_PORT_GAPS.md`；构建/测试/约定的操作说明见 `AGENTS.md`。

---

## 一、总体结论

**迁移已完成，核心功能面与 Windows 增强分支对齐；但"待办为 0"的旧结论在 2026-11-30 复核中被推翻。**
核心串流能力（KMS/Wayland/X11 捕获、NVENC/VAAPI/Vulkan/软件编码、evdev 输入注入、WebUI）是上游
成熟代码；fork 的 Windows 增强（虚拟显示器、物理显示器 display_device、HDR 动态元数据三件套、
剪贴板主机同步、远程麦克风、ABR 前台检测、托盘）已逐项移植。

已移植项的清单与证据见 §六。**2026-11-30 的 P0/P1 收束**（§6.38）修掉了 G22，并把 9 处静默失效
中的 5 处改成诚实应答或真值：`/api/system-load` 现在读 `/proc` + NVML；图像增强 API 返回
`supported=false`；doctor 的 usbip 真探测、音频端点带理由；Windows-only 配置项启动时一次性点名。
仍是待办的：**P2 结构性缺口 17 项**（窗口级采集、VDD 驱动直供、RTX HDR/DLSS NR、nvprefs、
DS5 原生 HID + 耳机、MAT、minidump 等），**5 处静默/收窄配置**（pre_encode_filter、mat_live、
usb_wired/pin_prompt、nvidia_vsync、触屏键盘、DS5 原生键），以及 **P1 未收束的 3 条**（触控笔
barrelRoll 需 inputtino 暴露 twist 轴、ICC 归合成器、X11 缺 HDR 开关）。逐条证据、Linux 对应物与
判定见 `LINUX_PORT_GAPS.md` §三、§十三、§十四。

**上游同步状态**：2026-11-30 并入 `origin/master` `132befce`（13 个提交 / 77 文件，
merge `59dd6ac5`，tag `v0.9.19-linux-upstream-sync`，§6.45）；上一次是 2026-11-29 的
`ceef0a27`（80 个提交 / 468 文件，merge `4993c5d1`，tag `v0.9.6-linux-upstream-sync`）。此前同步点：2026-10-22 `7a0995e2`
（§6.34 起记录了 `6d41627e`、`d4508310`、`9e5dcb8f` 三次后续同步）。`src/platform/linux/`
在这 80 个提交里零改动，合并只处理 1 处语义冲突与 1 处测试链接断点（§6.37）。

**已知总边界**：CI 目前只有 Windows 构建 job（`.github/workflows/main.yml` 的
`setup_release` / `vdd_smoke` / `build_win`），Linux 编译与测试依赖本机手工验证。

---

## 二、平台支持现状速览

| 层面 | 现状 |
|---|---|
| Linux 平台代码 | `src/platform/linux/` 文件齐全（kmsgrab / wlgrab / x11grab / vaapi / cuda / wayland / graphics / audio / input），为上游成熟代码；另有若干显式 no-op（虚拟鼠标、text_context 观察者、触屏键盘；`system_load_linux` 已取代 stub），见 `LINUX_PORT_GAPS.md` §十三 |
| FFmpeg 依赖 | 用子模块 `third-party/build-deps/dist/Linux-x86_64` 的静态库（avcodec/avutil/swscale + x264/x265/SVT-AV1/hdr10plus/cbs） |
| Boost | 要求**精确 1.92.0**；Arch 当前即 1.92.0。版本不匹配时 CMake 自动 FetchContent 联网下载（`cmake/dependencies/Boost_Sunshine.cmake`）；系统包路径下 `Boost::format` 可能未定义，已补指向 `Boost::headers` 的 INTERFACE 目标 |
| WebUI | Vue/Vite，`npm run build` 交叉生成静态资产，跨平台 |
| 托盘图标 | 需要 `libayatana-appindicator` + `libnotify`；`SUNSHINE_REQUIRE_TRAY` **默认 ON**，缺失时直接 FATAL |
| CUDA | **默认 ON**（`cmake/prep/options.cmake:60`）；cuda 13.5 / sm_86 实测编译+链接通过（构建戳 `2026.1130.101333.d76c7e37`）。若 `/opt/cuda` 缺失而 cache 里还留着 `CMAKE_CUDA_COMPILER`，configure 会直接失败——用 `-DSUNSHINE_ENABLE_CUDA=OFF` 降级，正式包用 ON |
| CI | 仅 Windows（`setup_release` / `vdd_smoke` / `build_win`），无 Linux job |
| 打包 | `packaging/arch-local/`（本机调试包，装已构建树到 `/usr`）+ `packaging/aur/sunshine-foundation-git/`（AUR 从源码构建）。上游旧布局的 `packaging/linux/` 模板（desktop/appdata/service）已恢复 |

---

## 三、构建与打包

### 构建

```bash
sccache --start-server 2>/dev/null || true
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
  -DSUNSHINE_ASSETS_DIR=share/sunshine -DSUNSHINE_EXECUTABLE_PATH=/usr/bin/sunshine \
  -DSUNSHINE_ENABLE_CUDA=ON \
  -DCMAKE_CUDA_ARCHITECTURES="$(nvidia-smi --query-gpu=compute_cap --format=csv,noheader | head -1 | tr -d .)" \
  -DCMAKE_C_COMPILER_LAUNCHER=sccache -DCMAKE_CXX_COMPILER_LAUNCHER=sccache \
  -DCMAKE_CUDA_COMPILER_LAUNCHER=sccache -DBUILD_TESTS=ON
ninja -C build sunshine
cd build && ctest
```

- `SUNSHINE_ENABLE_CUDA` 在 Linux 默认 ON；缺失 CUDA 只是跳过 CUDA 源。
- 显式指定 `CMAKE_CUDA_ARCHITECTURES` 只编本机架构；未指定时走兼容阶梯，阶梯会自动剔除
  工具链已删除的架构（CUDA 13 不接受 Turing 以下）。
- 链接期 `libcuda.so.1`（NVIDIA 驱动）是 `dlopen()`，cudart 静态链接——**运行时不需要 CUDA 工具包**。
- **源码前置（不在本仓，从零构建必撞）**：①`cmake/targets/web_ui.cmake` 把 `FOUNDATION_UI_DIR`
  默认指向 `../ds5-ui-m3e`，control-panel 子模块的 `package.json` 又钉死
  `"foundation-ui": "file:../ds5-ui-m3e"`，需按 `scripts/ci/foundation-ui.sha` 检出
  `AlkaidLab/foundation-ui` 到同级目录并 `npm ci`（或用 `-DFOUNDATION_UI_DIR=` 指过去），
  否则 `ninja` 直接报 `'.../ds5-ui-m3e/package.json', needed by 'web-ui.stamp', missing`；
  ②`third-party/build-deps` 是 ~1.8 GB 的二进制库仓，完整 fetch 会被 TLS 反复重置，用
  `git fetch --depth=1 --filter=blob:none origin dist` + 只保留 `dist/Linux-x86_64/` 的
  sparse-checkout，再 `git checkout <sha>`。
- `third-party/moonlight-common-c` 是单分支克隆（`+refs/heads/master`），gitlink 常指向 `mic`
  分支里的提交，需要 `git fetch origin '+refs/heads/*:refs/remotes/origin/*'` 才拿得到。

### 打包

`packaging/arch-local/`（本地调试包，不在 makepkg 内编译）流程：`cmake -B build ...` →
`ninja -C build sunshine` → `makepkg -f`。**包版本由 PKGBUILD 自己从二进制版本戳读出**
（`<YYYY>.<MMDD>.<HHMMSS>.<commit>`，与 `Sunshine version:` 日志行同一个串），所以包名永远
指向它实际包含的那次构建，`pkgrel` 保持 1、只在纯打包改动时才 bump；没有构建树时回退到
「提交时间 + 提交」的同形版本。`prepare()` 还会在版本戳与 HEAD 不一致时自动 `cmake` + `ninja`
重链，脏工作树打出的戳带 `杂鱼`，包名里转成 `.dirty`。
`SUNSHINE_BUILD_DIR=<dir> makepkg -f` 可打包别的构建树。**不要**在 ninja 仍在链接时跑 makepkg；
**不要**提交 `packaging/arch-local/{pkg,src,*.pkg.tar.zst}`。

托盘状态图（2026-11-19 调整）：上游删掉了 256 px 的 `sunshine-{playing,pausing,locked}.png`，
只剩同名 SVG 与 `-16.png`，因此 `cmake/packaging/linux.cmake` 改为装 3 个 SVG 到
`icons/hicolor/scalable/status`、3 个 `-16.png` 到 `16x16/status`。安装期若报
`sunshine-playing.png: No such file or directory`，说明打包脚本还在引用上游已删的素材。

`packaging/aur/sunshine-foundation-git/` 从源码构建，每个构建需要的子模块都是固定提交的
`source` 条目（makepkg 不检出 gitlink 且 `build()` 无网络），`prepare()` 把源码树还原到 gitlink
路径，并对 `third-party/AMF`（Windows-only，仅保留头）与 `third-party/build-deps`（只留本机
`dist/Linux-<arch>` 切片）做 sparse-checkout。默认 `_use_cuda=false`（`cuda` 是 AUR 包，不进基础依赖）。

---

## 四、Arch Linux 依赖清单

### 构建依赖（pacman 包名）

| 包 | 用途 |
|---|---|
| `base-devel` | 编译工具链 |
| `cmake` (≥3.25) / `ninja` / `git` | 构建系统与子模块 |
| `boost` 1.92.0 | 精确版本要求 |
| `openssl` / `curl` / `miniupnpc` / `opus` | 网络与音频编解码 |
| `libdrm` + `libcap` | KMS 捕获与文件能力 |
| `libva` | VAAPI 编码 |
| `wayland` + `wayland-protocols` | Wayland 捕获（protocols 默认用子模块） |
| `libx11` + xcb/xrandr/xtst/xfixes/xi/xinerama | X11 捕获 |
| `libpulse` | 音频捕获/播放（PipeWire 的 pulse 兼容层） |
| `libsecret`（可选） | AI API Key 存 keyring（gnome-keyring / KWallet 的 secret-service 兼容层）；缺省退回 `SUNSHINE_LLM_API_KEY` |
| `libevdev` | 输入注入（inputtino） |
| `numactl` | 链接静态 FFmpeg 需要 libnuma |
| `libayatana-appindicator` + `libnotify` | 托盘（`SUNSHINE_REQUIRE_TRAY` 默认 ON） |
| `node` ≥26.7 且 `<27`、`npm` ≥11.19 且 `<12` | WebUI 构建（`package.json` engines 约束） |
| `cuda`（可选） | NvFBC/CUDA 捕获路径（NVENC 不需要它） |
| `qt6-base` + `qt6-svg` | 托盘 Qt6 实现 |
| `sccache`（可选） | 编译缓存，重建提速显著 |

```bash
sudo pacman -S --needed cmake ninja boost numactl \
  libayatana-appindicator libnotify qt6-base qt6-svg \
  libdrm libcap libva wayland libx11 libxcb libxrandr libxtst libxfixes libxi libxinerama \
  libpulse libevdev miniupnpc opus curl openssl libsecret
```

### 运行时依赖

上表库的运行时包 + `nvidia-utils`（NVENC 无需额外 SDK）+ `pipewire`（经 pulse API 供音频）。
安装后按 §五做 `setcap`/udev 配置。

---

## 五、运行时配置

1. **KMS 捕获权限**（Wayland 下的主要整屏捕获路径）：
   ```bash
   sudo setcap cap_sys_admin,cap_dac_read_search,cap_dac_override,cap_sys_ptrace+p \
     $(readlink -f $(which sunshine))
   ```
   虚拟显示器后端还需要 `cap_dac_read_search`/`cap_dac_override`（debugfs/sysfs 写入）与
   `cap_sys_ptrace`（向合成器借 DRM master）；进程内用 libcap RAII 把 permitted 提升为 effective。
   包 post-install hook 会自动执行这一步。
2. **输入设备权限**：`60-sunshine.rules` 给 `/dev/uinput`、`/dev/uhid` 打 `uaccess` 标签。
3. **systemd 用户服务**：`systemctl --user enable --now sunshine`。
4. **捕获方式现实（KWin Wayland）**：KWin 不支持 wlr-export-dmabuf/wlr-screencopy，故 `wlgrab` 在
   Plasma Wayland 上不可用；`x11grab` 只能抓 XWayland 窗口；实际可行的是 `kmsgrab`（需第 1 步
   的 setcap）。niri 下 VDD 输出由 DRM 层点亮。
5. **NVIDIA**：确认 `nvidia-drm.modeset=1`。NVENC 由 FFmpeg 运行时加载驱动。
6. **端口**：TCP 47984–47990、48010；UDP 47998–48000。Arch 默认无防火墙。
7. **音频**：PipeWire 经 `pipewire-pulse` 兼容 libpulse。

---

## 六、已移植的 Windows 增强

> 每项给出当前实现位置与关键证据行号。历史演进细节不再保留在本文档。

### 6.1 虚拟显示器（ZakoVDD → 原生 Linux 后端）

**形态**：in-process 原生后端（不使用外部守护进程或 helper 二进制）。个性化 EDID + 连接器状态
强制 + pidfd 借 DRM master 做 CRTC 指派 + 独占模式物理屏还原。

- **EDID 生成**：`src/platform/linux/vdd_edid.{h,cpp}`（340 行）。证据：
  `vdd_edid.h:24` 像素时钟上限 `kMaxDtdPixelClockHz = 655350000.0`（DTD 16 位 ×10 kHz）；
  `:49` `edid_options.extra_modes`；`:66` `mode_fits_pixel_clock_limit()`；
  `vdd_edid.cpp:55` `dtd_pixel_clock_hz()` 单一来源、`:103-104` 可行性过滤、`:178` 饱和保护、
  `:221` 附加模式布局。显示名为共享常量 `ZAKO_NAME`（"Zako HDR"），KDE 前缀的 "UQD" 是 EDID
  厂商 ID 字节的固有解码，非命名分歧。
- **完整模式表（链式 CTA 块）**：块 1 = 数据块 + 首选时序副本 + 4 个附加模式，后续 DTD-only 块各 6 个
  （逐块校验和与 DTD 起始指针），通告**配置分辨率 × 刷新率的全部可行组合**，与 Windows SETMODES
  的"全组合"语义等价。阶梯仅保留防病态配置的 40 项上限（`src/display_device/vdd_utils.cpp:1990-1991`）。
  Range Limits 描述符覆盖全部通告刷新率。
- **连接器与 CRTC**：`src/display_device/vdd_utils.cpp` Linux 段——
  `:2315` `set_vdd_session_mode()`、`:1501` `force_crtc_assignment()`（pidfd 借 master + dumb buffer +
  `drmModeSetCrtc`）、`:1424` `wait_for_compositor_output()`、`:2070` `run_logged()`（有界 fork/exec，
  关闭继承 fd，10 s 上限）、`:1196` `restore_offlined_physicals()`、`:2064` `offlined_physical_connectors()`。
- **组合器先行、抢 master 兜底**：status 强制上电触发的 uevent 会让 KWin 自己探测并点亮连接器，但该
  激活是一次性的——抢 master 若与之相撞，KWin 的 atomic commit 失败后丢弃该输出且永不重试。因此
  创建与模式切换路径先轮询 kscreen 等组合器点亮（`:2235`），只有组合器忽略 status-forced 连接器时才
  走 `:2237` 的兜底，并在兜底后对可观察组合器做一次 status off→on 循环给组合器新的激活机会。
- **残留 adopt**：EDID override 与强制连接器状态是 DRM 持久的（进程内簿记随进程消失）。
  `adopt_orphan_vdd_locked()`（`:1871`）扫描带 VHD 签名 EDID 的连接器并恢复跟踪，
  `live_virtual_display_connector()`（`:2044`）是其入口——**不要**重建它能 adopt 的虚拟屏。
- **模式发布校验**：`is_mode_advertised()`（`:2161`）查询合成器真实模式表而非"VDD 活着即通过"；
  `wait_for_mode_publication()`（`:2185`）按 `kModePublicationTimeout` 轮询，失败时打印实际发布的
  模式列表并返回 `modes_fail`；查询不可用（niri/wlroots/X11）视为"未知"。
- **prep 模式**：`device_prep_e` 的 5 个取值（`src/display_device/parsed_config.h:27-33`）映射到
  `vdd_prep_e`（`:126-131`）。`23172`/`ZAKO_NAME` 设备 id 特判 `explicit_vdd`。

### 6.2 物理显示器 display_device（kscreen + niri 后端）

`src/platform/linux/display_device.cpp` 以合成器为中介读写模式/HDR/主屏/拓扑，JSON 持久化 +
apply/revert 编排对齐 Windows `settings.cpp`。后端有**五个**生产者，由 `query_outputs()` 按会话
分派、`compositor_is_*()` 按能力缺失逐级降级：kscreen-doctor（Plasma，§6.2/§6.19）、niri IPC
（§6.16）、GNOME Mutter 的 DisplayConfig D-Bus（§6.18）、wlroots 的 `wlr-randr`（§6.26）、
裸 X11 的 RandR（§6.27）。判定顺序本身抽成了纯函数 `src/platform/linux/display_backend.h`，
有单测覆盖。

- `:143` `query_outputs()`、`:706` `set_display_modes()`、`:913` `set_hdr_states()`、
  `:1035` `set_topology()`、`:360` `wait_for_topology()`、`:383` `wait_for_display_stability()`。
- 模式匹配用 Windows 的 1 Hz 模糊比较 + 取最近候选；失败时按三段式回滚而非留下半套模式。
- 空 device_id（Display: Auto）解析为主屏（kscreen priority 1），模式/HDR 不再作用于所有输出。
- 拓扑校验与 setter 一致地拒绝多设备组（复制组当前不可表达，见 `LINUX_PORT_GAPS.md`）。
- kscreen 不可用的环境退化为既有的 no-op 行为并打 **warning**（明确"显示设置未被应用"），
  但保留 success 结果——这是 Linux 上会话的持久属性，返回失败会让所有非 KDE 会话进入无法修复的
  deferred-retry。niri 会话不进入这条降级：模式与拓扑开关由 §6.16 的 IPC 后端接管，只有 HDR 与
  主屏两项因 niri 没有对应接口而跳过（记录 warning，同样不返回失败）。

### 6.3 HDR 动态元数据三件套（avcodec 路径）

静态透传本就跨平台：`src/platform/linux/kmsgrab.cpp:864` 读 DRM `HDR_OUTPUT_METADATA` blob、
`:930` 解析，`src/video.cpp:3443` 挂 mastering display side data、`:3462` 挂 content light。

动态部分由 CPU 亮度分析器供给统计：

- **分析器**：`src/video_hdr_analyzer.h` 的 `video::hdr_analyzer::analyze()`——**逐像素
  max(R,G,B)** 的 PQ 直方图（与 Windows 计算着色器同一个量，见 §6.20）；`src/video.cpp` 只把
  `AVFrame` 填成 `frame_t` 再调用（`analyze_pq_frame()`），软件设备路径与硬件设备采样下载路径各
  一处。平面 10-bit 格式按格式掩码解包（P010/YUV444P16 为 MSB，YUV420P10LE/YUV444P10LE 为 LSB）。
- **节奏与上限**：共享常量 `hdr_analysis_interval = 4`（`src/video_hdr_metadata.h:330`，对齐 Windows
  的 1/4 帧采样）、`hdr_analysis_max_width/height = 1920/1080`（`:337-338`）、
  `st2084_peak_nits = 10000.0f`（`:344`）。
- **HDR10+**：`src/video.cpp:2581` `update_hdr_dynamic_metadata()`；side data 懒挂载——第一帧有效
  统计到来才创建，消除占位 SEI。
- **DV P8.1 RPU**：`src/video.cpp:2808` `dolby_vision_.stage()`（avcodec 路径），NVENC/AMF 直连路径
  为 `:1257`/`:1386`；按提交帧序 stage L1、输出包按 pts 回程 splice RPU NAL。
- **HDR Vivid**：FFmpeg 只有 CUVA 解析器、无序列化器，故在 `encode_avcodec()`（`:2724`）内用共享
  `serialize_vivid_t35()`（`:2784`）构建 T.35，经 `hdr_bitstream::append_t35_unit()`（`:2785`）按 pts
  拼到首个 VCL NAL 之前。**仅 Linux 编译**——Windows 的 avcodec 家族显式标记不能承载 Vivid。
- **ST2084 常量唯一来源**：`src/video_hdr_metadata.h:26-30`（`st2084_m1/m2/c1/c2/c3`）；
  `:366` `pq_to_nits()`。**不要重新推导 PQ 数学**。

### 6.4 剪贴板主机同步（klipper D-Bus，KDE 上的文本通道）

`src/clipboard_host.cpp`（457 行）经 sd-bus 对话 KDE klipper
（`org.kde.klipper` set/getClipboardContents），与客户端双向同步，复用 GUI agent 的线协议。

- **线协议**：`src/clipboard_wire.h`（185 行）编解码、`src/clipboard_echo.h`（123 行）16 项
  `(kind, payload-hash)` + TTL 的回声环形。常量收敛在 `src/clipboard_bridge.h`
  （`:81` `inbound_sink_fn`、`:94` `set_inbound_sink`、`:98` `add_inbound_listener`）。
- **AT_SECURE 下的用户总线**：Sunshine 带文件能力运行 ⇒ `secure_getenv` 隐藏 `XDG_RUNTIME_DIR`，
  `sd_bus_open_user()` 失败。用 `platf::sdbus::open_user_bus()`
  （`src/platform/linux/sdbus_session.h:18`）——它必须调 `sd_bus_set_bus_client(bus, 1)`（`:35`），
  否则 socket 连上但从不发 `Hello()`，dbus-broker 对第一条方法调用直接断开。
- **不阻塞控制线程**：客户端→主机的写入是有界队列（8 条，溢出丢最旧），由 provider poll 线程执行；
  等待用条件变量。klipper 变更信号 `clipboardHistoryUpdated` 事件驱动 + 1 s 兜底读。
- **边界对齐 agent**：出站过滤空读取；入站丢弃空串与含 NUL 文本。klipper 只有字符串，图片由
  §6.14 的 data-control 模块承担，两者共用同一套帧；大文本与大图都走 blob store 的 `kKindRef`
  描述符帧（`kInlineThresholdBytes = 60'000`）。`clipboard_image` 能力按 §6.14 的实际可用性通告。
- **只在有 klipper 时才走 klipper**：启动时 `klipper_present()`（一次 `klipper_get` 探针）判定；
  桌面没有 klipper（niri / sway / Hyprland / plain weston）且 data-control 可用时，`ext_text` 置位，
  **文本改由 §6.14 的合成器通道承载**（`poll_loop` 此时只负责刷 `notify_gui_alive()` 存活戳）。
  在此之前，非 KDE 桌面上的文本剪贴板双向都不工作——klipper 是当时的唯一文本源。

### 6.5 远程麦克风写主机

`src/platform/linux/audio.cpp`：命名 null-sink `sink-sunshine-virtual-mic`（`:216`），monitor 源即
虚拟麦克风；`:647` `write_mic_pcm()`、`:676` `init_mic_redirect_device()`。

- **背压契约**：`:227-237` 有界队列 + writer 线程（`src/platform/linux/mic_queue.h`，116 行，
  容量 5 帧 = 100 ms）。`write_mic_pcm()` 只入队、永不阻塞共享混音线程；队列满返回 0（约定的背压丢帧）；
  阻塞写与错误码映射（-2 设备丢失 / -1 一般错误）在 writer 线程完成并在下一次调用上报。
- **默认录音设备切换**：`:536` `set_default_source_name()`——读当前默认源 → 指向 null-sink monitor →
  释放时还原；对 PulseAudio/PipeWire 通用。
- **状态上报（2026-11-30 补）**：Windows 的 `mic_redirect_status()` 有 VB-Cable/USB/IP 会话状态可读，
  Linux 此前对 `/api/microphone/status` 回 `state:"unsupported"`。现在 `mic_status_store`
  （`src/platform/linux/audio.cpp` 匿名命名空间）由设备初始化/写路径/释放路径更新，
  `platf::linux_mic_redirect_status()`（`src/platform/linux/mic_status.h`）给请求线程一份加锁快照：
  `state` 取 `disabled / active / error / absent`，带 `active_backend="pulse_null_sink"`、
  `input_frames`、`dropped_frames`、`buffered_frames/capacity`、`input_active_ms`（≤2 s 视为
  `host_streaming`）。`getMicrophoneStatus` 与 doctor 的音频组在 Linux 上改用这份数据，面板不再看到
  "unsupported"。字段是 Windows 结构的子集（没有 USB 代数/端点对象，故 `generation=0`、
  `underruns/submit_errors` 恒 0、`input_peak` 不可得填 0）。
- **无头实测（2026-11-30）**：临时配置 + `--creds` 起一个 49000 段实例（避开用户正在跑的 47984–48010），
  `GET /api/microphone/status` 返回 `{"state":"absent","configured_backend":"auto","success":true,...}`
  （沙箱里 PulseAudio 不可达，absent 是正确答案，不是旧的 unsupported）；同实例
  `GET /api/runtime/system` 返回 `{"supported":true,"gpu_name":"NVIDIA GeForce RTX 3050 Laptop GPU",
  "memory_total":25033801728,...}`（首次采样的 `cpu_percent` 为 null 属预期）；`GET /api/hdr-enhanced/config`
  返回 `{"status":true,"supported":false,...}`——真实路由是 `/api/hdr-enhanced/*`。

### 6.40 NVENC 直连可行性 spike（2026-11-30）

`tools/nvenc_probe.cpp`（不进构建，手工编译：见文件头注释）dlopen `libnvidia-encode.so.1` +
`libcuda.so.1`，用 `cuDevicePrimaryCtxRetain` 的主上下文以 `NV_ENC_DEVICE_TYPE_CUDA` 开会话，再按
codec 查 `nvEncGetEncodeCaps`。本机（RTX 3050, driver API 13.1）结果：

| codec | presets | profiles | YUV 4:4:4 | lookahead | multi-ref | 10bit |
|---|---|---|---|---|---|---|
| h264 | 7 | 6 | 1 | 1 | 1 | 0 |
| hevc | 7 | 4 | 1 | 1 | 1 | 1 |
| av1  | 无 preset（Ampere 无编码器） | | | | | |

这说明 §2.8 的移植在 API 层面没有隐藏门槛：会话建立、caps 查询、4:4:4 与 10bit 都由驱动直接回答，
真正的工作量仍是 RFI/异步 teardown/码控接线（1–2 周），不再是可行性未知。

### 6.41 portal ScreenCast 会话生命周期实测（2026-11-30）

`tools/portal_session_probe.cpp`（不进构建，见文件头注释的编译命令）走完会话建立这一半：
监听 `org.freedesktop.portal.Request.Response` → `CreateSession`（`handle_token` 与
`session_handle_token` 都给）→ 等响应 → 打印 `session_handle` → `Session.Close`。本机
（xdg-desktop-portal 1.22.1-2.1）实测：

```
request=/org/freedesktop/portal/desktop/request/1_539/sunshine_portal_probe
response=received code=0 session=/org/freedesktop/portal/desktop/session/1_539/sunshine_portal_probe_session
close=ok
```

往返 <100 ms，portal 保持 active。**上一版文档里"portal 对本机非沙箱客户端不即时响应"的结论是错的**，
根因是我们自己的 marshalling：把 `a{sv}` 拆成 `append("s", key)` + `append("v", "s", value)`
两步时第二步返回 `-ENXIO`，字典变空，portal 在 `xdp-session.c:296` 因找不到 `session_handle_token`
直接 abort。用 `dbus-daemon` 起独立总线、再挂一个桩服务接收 `CreateSession` 即可离线复现/验证
参数编码（桩会打印收到的 key 与 variant 类型），不必拿真 portal 试错。

Request 路径规则也抽成了纯函数：`src/platform/linux/portal_paths.h` 的 `escaped_sender()` /
`request_path()` / `session_path()`（`:1.545` + `sunshine_portal_probe` →
`/org/freedesktop/portal/desktop/request/1_545/sunshine_portal_probe`），配
`tests/unit/test_portal_paths.cpp` 7 例。探测工具现在**先**按规则算出 Request 路径、只订阅该路径，
再拿 portal 的返回值核对——实测 `predicted=… matches=yes`。这一步是必须的：`Response` 是单播，
portal 可能在 `CreateSession` 的回复被读走之前就发出信号，晚订阅就会漏。

客户端这一半已收进产品代码：`src/platform/linux/portal_screencast.{h,cpp}` 的
`platf::linux_portal::screencast_t` 把 `open → capabilities → create_session → select_sources →
close` 封进一个 RAII 对象（每个调用用独立的 `handle_token`，先按规则算出 Request 路径并只订阅它，
等 `Response` 时带 10 s 超时；`SUNSHINE_HAVE_SDBUS` 缺失时整类退化为"built without libsystemd"）。
本机真 portal 实测（`CreateSession` + `Session.Close`，不触发 `Start`，因此不弹选择器）：

```
caps version=6 sources=7 cursors=7
session=/org/freedesktop/portal/desktop/session/1_574/sunshine_session1
closed=1
```

`SelectSources` 用 `tests/portal/stub_portal.cpp`（私有 `dbus-daemon` 上的桩 portal，实现
`version`/`AvailableSourceTypes`/`AvailableCursorModes` 属性、`CreateSession`、`SelectSources`、
`Session.Close`，并按调用者 sender 计算路径回 `Response`）无头验证：
`tools/test-portal-client.sh` 起私有总线 → 桩 → `tests/portal/portal_client_probe.cpp`，
ctest 里注册为 `portal_client_integration`，实测 0.12 s 通过、输出
`ok capabilities version=6 sources=3 cursors=7` / `ok create_session …/sunshine_session1` /
`ok select_sources` / `ok close`。桩的坑：`sd_bus_open_user()` 优先读 `DBUS_SESSION_BUS_ADDRESS`，
脚本必须把它指向私有总线，否则桩会去抢真 portal 的名字（`-EEXIST`）。

`Start` / `OpenPipeWireRemote` 与 PipeWire 帧消费在 §6.42 补齐；剩下的是把消费者接进捕获后端
并在 UI 里让用户选源。

### 6.42 portal 取流链路的最后一段：Start、OpenPipeWireRemote 与 PipeWire 帧消费（2026-11-30）

`screencast_t` 增加了 `start(multiple, error) -> optional<vector<stream_info_t>>`（每个 stream 带
`pipewire_node`/`source_type`/`width`/`height`，从 `a(ua{sv})` 里解 `size` 与 `source_type`）和
`open_pipewire_remote(error) -> int`（`OpenPipeWireRemote` 拿到的 fd 立即 `fcntl(F_DUPFD_CLOEXEC)`
dup 一份，因为 sd-bus 把 fds 挂在 message 上、response 对象活得比会话久）。

`src/platform/linux/portal_capture.{h,cpp}` 是同一条链路的消费端：`capture_t::open(node_id,
remote_fd, width, height)` 用 `pw_context_connect_fd` 复用 portal 给的 fd（`remote_fd < 0` 时退回
`pw_context_connect`），`SPA_PARAM_EnumFormat` 只声明 `SPA_MEDIA_SUBTYPE_raw` + `SPA_VIDEO_FORMAT_BGRA`
+ 固定 `SPA_FORMAT_VIDEO_size`，连到合成器给的节点后由后台线程把每一帧按 `chunk->stride` 拷成紧凑
BGRA（队列上限 2 帧，慢消费者拿最新帧）。整块由 `SUNSHINE_HAVE_PIPEWIRE` 保护，缺 libpipewire
时退化为 `built without libpipewire`，构建与其它后端都不受影响。

协商阶段踩到的坑（都在 `tests/portal/pipewire_capture_probe.cpp` 里复现过，改实现时别退回去）：

- 捕获流的 EnumFormat 里**不能带 `SPA_FORMAT_VIDEO_framerate`**（即使 `0/1`），尺寸也不能用
  `SPA_POD_CHOICE_RANGE_Rectangle`：合成端与消费端都会以 `no more input formats` /
  `no more output formats` 失败（`res:-32 Broken pipe`），去掉这两项、尺寸给固定值后就正常协商。
- 自己当 driver（`PW_STREAM_FLAG_DRIVER`）会立刻撞上同一个错误；消费端只声明自己想要的格式即可。
- 探针里自建 producer 时，`on_process` 必须用 `spa_data.maxsize` 夹紧写入长度，否则 `memset`
  越界直接 SIGSEGV（这也是移植到 `capture_t` 之外任何写帧代码时的规则）。
- 两条流要在私有 daemon 里真正连上，必须有 session manager：只起 `pipewire` 没有 `wireplumber` 时
  双方都停在协商态。

无头集成测试：`tests/portal/pipewire_capture_probe.cpp`（同一进程自建 driver 流，再用
`capture_t` 消费自己的节点）+ `tools/test-pipewire-capture.sh`（临时 `XDG_RUNTIME_DIR`、私有
`dbus-daemon`、`pipewire`、`wireplumber`）。ctest 里注册为 `pipewire_capture_integration`，
实测 1.33 s 通过：

```
ok producer node=0 320x240
ok node id=59
ok consumer open
ok frame 320x6 stride=1280 bytes=7680 first=0x11
```

帧只有 6 行是合成 producer 的缓冲上限（`maxsize`）决定的，断言只校验 `0 < height <= 请求高度`；
真实合成器会按格式给出全帧。portal 侧的 `Start`/`OpenPipeWireRemote` 由
`tests/portal/stub_portal.cpp` 无头验证（节点 42、1920×1080、fd 用管道读端、写入一个标记字节再
交给调用者），probe 输出 `ok start node=42 1920x1080` / `ok open_pipewire_remote fd=6`。

后端接线（同轮完成）：`src/platform/linux/portal_display.{h,cpp}` 把上面前三步拼成一个
`platf::display_t`——`capture_target=window` 且当前是 Wayland 会话时，`misc.cpp` 的
`display()` 先走 `portal_display()`，成功就用 portal 串流（源类型按 `capture_target` 选
`window`/`monitor`，光标模式 `embedded`，失败则 warning 后回落到整屏）。`Start` 会弹 portal 自己的
源选择框，所以选哪块屏/哪个窗口由用户在那里决定，代码不猜；`is_hdr()` 返回 `false`（portal 不转发
输出 HDR 状态，声明 HDR 会让 PQ 帧被打上错误的标记），`mem_type` 只接受 `system`（帧在系统内存）。
帧的搬运规则抽成 `portal_capture.h` 的 `copy_frame_rows()`（纯函数，`inline`）：源行有 padding 时只
拷有效字节、帧被截断时按行补零、源 stride 缺省时按目标行宽当稠密行处理；配
`tests/unit/test_portal_frame_copy.cpp` 6 例（`portal_frame_copy_unit_tests`）。

**状态**：链路各段都有无头证据（portal 会话、Start/fd 桩、PipeWire 取帧、帧搬运纯函数、工厂接线
编译通过），但**没有在真实 KWin/niri 会话上端到端跑过**——`Start` 的选择框无法自动化，需要用户手动
点一次；这一步写进 §七 的矩阵里作为"待实机确认"。

### 6.43 原生 NVENC 编码器骨架落地（2026-11-30）

Windows 版的原生 NVENC（`src/nvenc/win/`）走两条路：`nvenc_d3d11_native` 直接吃 D3D11 纹理，
`nvenc_d3d11_on_cuda` 用 D3D11↔CUDA 互操作，且只支持 `NV_ENC_BUFFER_FORMAT_YUV444_10BIT`
（`cuMemAllocPitch(width*2, height*3, 16)` + 注册 `NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR`）。
Linux 上没有 D3D11，捕获帧要么是 CUDA 设备内存（NvFBC / `src/platform/linux/cuda.cu` 的转换核），
要么是系统内存，所以互操作层整体换成"注册一块线性 CUDA 输入面，由平台设备负责拷贝"。

本轮入库：

- `src/nvenc/linux/nvenc_cuda.{h,cpp}`：`class nvenc_cuda final : public nvenc_base`。`init_library()`
  dlopen `libnvidia-encode.so.1`（再退 `libnvidia-encode.so`），用 `NvEncodeAPIGetMaxSupportedVersion`
  拦下 API 版本低于头文件的驱动，`NvEncodeAPICreateInstance` 建函数表；再 dlopen
  `libcuda.so.1`，`cuInit` → `cuDeviceGet(&device, 0)` → `cuCtxCreate(&context, 0, device)` 建独立
  CUDA 上下文（`device` 就是 `NV_ENC_DEVICE_TYPE_CUDA` 会话的句柄）。整个编码器不链接 CUDA 工具链
  也不链接 NVENC SDK，缺驱动时只是 `create_encoder()` 返回 false。
- `create_and_register_input_buffer()` 按 `encoder_params.buffer_format` 算 (行宽, 行数, 格式)：
  NV12→(w, h·1.5)、YUV420_10BIT→(w·2, h·1.5)、YUV444→(w, h·3)、YUV444_10BIT→(w·2, h·3)，一次
  `cuMemAllocPitch` 分配后注册成 `CUDADEVICEPTR`（`width`/`height` 仍是逻辑宽高，`pitch` 是分配
  行距，NVENC 自己按平面切）。`input_surface()`/`input_pitch()`/`input_rows()`/`input_row_bytes()`
  给平台 device 描述拷贝目标，`with_context(body)` 负责进/出 CUDA 上下文。
- 共享骨架 `src/nvenc/common_impl/nvenc_base.{h,cpp}` + `nvenc_utils.{h,cpp}` 以前只在 Windows 编
  译，本轮加进 `cmake/compile_definitions/linux.cmake`。为跨平台改了两处：`CloseHandle(async_event_handle)`
  包在 `#ifdef _WIN32`（Linux 侧本就没人创建 async event），`encodeGUID == NV_ENC_CODEC_HEVC_GUID`
  改用文件内已有的 `equal_guids()`（Linux 的 `GUID` 没有 `operator==`）。两处都不在 Windows-only
  预处理器区域里，`tools/audit-windows-parity.py` 复核干净。

验证：`tools/nvenc_encoder_probe.cpp` 走生产类——`create_encoder()`（H.264、640×480、NV12、P4、
two-pass、RFI、spatial-aq）、往注册面里 memset 出渐变亮度帧、`encode_frame()` 四帧、`set_bitrate(2000)`、
再试 `invalidate_ref_frames(1,2)`。实测输出：

```
NvEnc: created encoder v1300 H.264 P4 cbr two-pass rfi spatial-aq
nvenc probe: surface pitch=1024 rows=720
nvenc probe: frame 0 -> 2740 bytes
nvenc probe: frame 1 -> 434 bytes
nvenc probe: frame 2 -> 429 bytes
nvenc probe: frame 3 -> 429 bytes
nvenc probe: bitrate changed to 2000 kbps
nvenc probe: RFI range refused, recovering with a forced IDR
nvenc probe: forced IDR -> 350 bytes
```

RFI 对超出驱动保留范围的区间返回 false 是契约内行为（`nvenc_base` 日志 `rfi request too large,
generating IDR`），调用方按文档强制一帧 IDR 即可，probe 因此覆盖了这条恢复路径。该 probe 注册为
ctest `nvenc_encoder_integration`（源码还需 `frame_budget.cpp`、`stat_trackers.cpp`、
`video_hdr_bitstream.cpp`、`video_hdr_metadata.cpp`、`tests/nvenc/log_severity_stub.cpp`（六个
severity logger 全局）、`tests/nvenc/config_globals_stub.cpp`（`config::sunshine`），链接 Boost
log/format/process 与 `${FFMPEG_LIBRARIES}`；必须 `-no-pie`，否则 `BOOST_LOG` 的 PC32 重定位在
PIE 链接时报 `recompile with -fPIE`）。

**状态（2026-11-30 晚更新）**：编码器本体、平台 encode device 与 `video.cpp` 接线均已完成并入库。

- **平台 encode device**：`src/nvenc/linux/nvenc_device.{h,cpp}` 的 `nvenc_device_t`（`platf::nvenc_encode_device_t`
  子类）把捕获帧当**主机内存**处理——按 `img.pixel_pitch` 判定 BGRA/BGR24，用 swscale 转成编码器的 staging
  格式（NV12 / P010 / YUV444P / YUV444P16），`sws_setColorspaceDetails` 按 `colorspace.colorspace`
  选 BT.601/709/2020 矩阵与 range，再在 `nvenc_cuda::with_context` 内按平面 `cuMemcpy2D` 上传到注册面
  （NV12/P010 两平面、444 三平面，chroma 偏移 `pitch*height`）。`init_encoder()` 复用 `nvenc_cuda::create_encoder`。
- **`video.cpp` 接线**：Linux 的 `encoder_t nvenc` 平台格式从 `encoder_platform_formats_avcodec(...)` 改为
  `encoder_platform_formats_nvenc(platf::mem_type_e::system, nv12, p010, ayuv, yuv444p16)`，于是
  `make_encode_device()` 走 `make_nvenc_encode_device()`，`make_encode_session()` 走 `nvenc_encode_session_t`
  而不是 avcodec；flags 保持 `PARALLEL_ENCODING | YUV444_SUPPORT`。`dev_type` 选 `system` 是有意的：设备
  只接受主机内存帧，采集后端因此留在普通 system-memory 显示（kmsgrab/wlgrab/x11grab/portal），不绑定
  CUDA/EGL 构建；`encoder_platform_formats->dev_type` 同时决定 `reset_display`/`platf::display()` 的采集后端。
- **显示后端**：`kmsgrab.cpp`（`display_t`、`display_vram_t`）、`wlgrab.cpp`（两个）、`x11grab.cpp`、
  `portal_display.cpp` 都 override `make_nvenc_encode_device()` 返回 `nvenc::make_nvenc_device(pix_fmt)`。
- **实测**：扩展后的 `nvenc_encoder_probe` 用 `nvenc_device_t` 真转换并编码——NV12/H.264 帧 7515/5275 字节、
  P010/HEVC 帧 6489/1307 字节（RTX 3050 的 H.264 不支持 10-bit 4:2:0，所以 10-bit 用例走 HEVC），
  `platform device ok=1`；ctest `nvenc_encoder_integration` 通过。
- **仍缺**：CUDA 纹理帧（`cuda::img_t` 的 `tex_t`）的零拷贝路径需 `SUNSHINE_ENABLE_CUDA=ON` 的构建与
  真实 CUDA 采集复验；颜色/HDR 参数仍需与 Windows 逐项比对。

**接线尝试与发现**：按 Windows `nvenc_d3d11_on_cuda` 的思路，平台设备应复用捕获帧所在的 CUDA
上下文——ffmpeg 的 CUDA hwframes 在 `AVCUDADeviceContext::cuda_ctx` 里，设备指针不能跨上下文共享。
给编码器加 `use_external_context()` 后实测：**上下文由调用方持有（并比编码器活得久）时可用**，
包括直接建在 ffmpeg hwframe 池的上下文上——`tools/nvenc_encoder_probe.cpp` 用它建会话、分配注册面
与编码，退出干净。最初的三次"`corrupted size vs. prev_size`"是实验代码的生命周期错误：上下文
（或 hwframe 池）在编码器析构之前就被释放，而析构会再次 push 该上下文来释放注册面；把 encoder
放进内层作用域、上下文放外层后不再复现。本机 `SUNSHINE_ENABLE_CUDA=OFF`，所以验证走的是
ffmpeg 自建上下文 + 系统内存帧，真实 CUDA 捕获路径仍需 CUDA 构建复验。

### 6.44 HDR 亮度分析支持 HLG（2026-11-30）

Windows 侧的分析器同时服务 HDR10（PQ）与 HLG（HDR Vivid、DV P8.4）；Linux 移植早期把它写成
PQ-only（`src/video.cpp:2883` 的旧注释），于是 HLG 会话既没有 Vivid 预热也没有 DV P8.4 动态元数据。
本节补上 HLG 分支。

- **`src/video_hdr_analyzer.h`**：`frame_t` 增加 `transfer`（`transfer_e::{ pq, hlg }`）与
  `hlg_peak_nits`（默认 1000）。`detail` 新增 `hlg_inverse_oetf()`（ARIB STD-B67：`s<=0.5 ? s²/3 :
  (exp((s-0.55991073)/0.17883277)+0.28466892)/12`）、`hlg_scene_luma()`（BT.2020 系数
  0.2627/0.6780/0.0593）与 `hlg_display_nits()`（BT.2100 OOTF：`Ld = peak · Ys^(γ-1) · Es`，
  γ = `video::hlg_system_gamma(peak)`）。
- **直方图键空间仍是 PQ**：HLG 逐像素先算 nits 再 `nits_to_pq()` 入桶，因此 `signal_lut`/`nits_lut`
  两种传递函数下完全一致（`signal_lut[code]=code/1023`、`nits_lut[code]=pq_to_nits(...)`）。这一点
  踩过一次：首版把 LUT 按 HLG 信号建、直方图键却是 PQ 信号，中性 0.75 的码值读出 76.4 nits
  （正确值 203.15），单测 `HlgNeutralCodeMapsThroughTheOotf` 抓住了它。
- **`analysis_max_nits`**：PQ 恒 `st2084_peak_nits`（10000）；HLG 取 `min(peak, 10000)`，因为 HLG
  的亮度上限就是显示峰值，不能按 PQ 的 10000 报。
- **`src/video.cpp`**：`analyze_pq_frame()` 改名 `analyze_luminance_frame(AVFrame*, colorspace,
  peak_nits, stats, sequence)` 并按 `colorspace.transfer_function()` 选 PQ/HLG；软件设备
  （`avcodec_software_encode_device_t`）记录 `luminance_analysis_peak_nits`（创建时来自
  `dynamic_metadata_target_peak_nits`）；门控从 `colorspace_is_pq(...)` 改为
  `hdr_luminance_transfer_analyzable(...)`（PQ 或 HLG），覆盖软件设备的 enabled/available 与硬件
  路径的 `hw_download_analysis`；avcodec 会话的 DV 门控改成"8.1+PQ 或 8.4+HLG"，与 nvenc/amf 两处
  一致。
- **实测/测试**：`tests/unit/test_video_hdr_analyzer.cpp` 新增 3 例——中性码走 OOTF（0.75 码值
  ⇒ 203.15 nits）、`analysis_max_nits` 跟显示峰值（600 ⇒ 600，20000 ⇒ 截到 10000，PQ ⇒ 10000）、
  饱和原色在 HLG 下比同码值中性更暗（OOTF 按 scene luma 缩放，与 PQ 域相反）；`VideoHdrAnalyzer.*`
  共 13 例全过，全量 ctest 117 套件 / 116 通过（`test_sunshine` 内仍是两个已知环境项：
  `NvhttpApps` 缺 `/usr/share/sunshine/assets`、`EncoderVariants` 需 `cap_sys_admin`）。
- **边界**：硬件路径（FFmpeg CUDA/VAAPI 的 hwframe 回读、D3D11）本次只改了门控，没有同样加 HLG
  分支，HLG 会话在那些路径上仍只拿 base layer；X11 的 HDR 开关依旧不存在（HLG 桌面要先由合成器
  打开 HDR），所以本项是"分析器不再拒绝 HLG"，不是"HLG 会话端到端可用"。

### 6.45 2026-11-30 上游同步（`ceef0a27..132befce`，13 个提交）

`git fetch origin master`（子模块 `sunshine-control-panel` 的 fetch 因远端未提供该对象失败，
不影响主仓库）后差集：77 个文件、+9060/−4247，其中大部分是 WebUI/i18n/安装器与面板构建号。
合并 `59dd6ac5`，**零冲突**，tag `v0.9.19-linux-upstream-sync`。

- **文件传输（新共享模块）**：`src/file_transfer/*`（#1385，含 #1488 的单文件兼容协议）进
  `cmake/sources/host.cmake` 的共享宿主源，因此 Linux 也编译：`POST /api/v1/file-transfer/offers`
  登记宿主文件，客户端经配对通道 `GET /api/v1/file-transfer/<id>/<index>` 拉取（支持 Range），
  `inbound` 路由供客户端反向推送。Windows 专属部分（SYSTEM 服务替交互用户打开文件/解析映射盘）
  全在 `#ifdef _WIN32` 里；Linux 走普通 `std::ifstream`，权限就是运行用户的权限。
- **文件映射 WSS**（#1533、#1550）：WSS 启停改读共享配置，解绑/禁用时关闭已建立的映射会话；
  两端都是共享代码，Linux 的 `file_mapping` 模块原本就在构建里。
- **音频**（#1530）：默认扬声器恢复失败时保留状态并事件驱动重试——Windows 的
  `src/platform/windows/audio.cpp` 改动，共享 `audio_sink_switch.h` 只加状态字段，Linux 的
  `audio.cpp` 与行为不变。
- **会话撤销/配对策略**：新增 `src/client_session_revocation.h`，`nvhttp`/`pairing` 改动与
  `tests/unit/test_pairing_policy.cpp` 一起进共享层，Linux 自动获得（撤销逻辑不依赖平台）。
- **WebUI/面板**：`src_assets/common/sunshine-control-panel` 的上游 pin 连跳三次（#1529/#1541/#1551），已跟进到
  `32f829dd`（子模块单独 `git fetch` 后可用；foundation-ui 钉值未变）。面板只进 Windows 安装包，
  `ninja sunshine` 不依赖它，所以这次没有重跑 `npm ci`。WebUI 的改动（建号走会话认证、捕获目标标记实验性、添加应用入口）由共享静态资源
  承载，Linux 端无需改代码。
- **验证**：`ninja sunshine` 无 error；全量 ctest **117 套件 / 116 通过**，唯一失败仍是
  `test_sunshine` 里的两个已知环境项（`NvhttpApps` 缺 `/usr/share/sunshine/assets`、
  `EncoderVariants` 需 `cap_sys_admin`）；`tools/audit-windows-parity.py` 37 个 Linux-only 源
  0 未登记 0 泄漏；`tools/audit-windows-inventory.py` 报告"Windows 专属目录之外没有缺 Linux 账户的源"。
- **一次假的回归**：合并后第一次 `ctest` 报 `ConfigHttpRoutes.PreservesThePreSplitRouteInventory`
  失败，根因是 `ninja sunshine` 不重建 `test_sunshine`——旧二进制注册旧路由，磁盘上的
  `tests/fixtures/confighttp_routes.json` 已含新路由。重建后通过，不是代码问题。

### 6.46 ScreenCast 会话恢复令牌（picker 不再每次弹出）

Wayland 窗口采集每次 `Start` 都会让门户弹选择器，用户每次串流都要再点一次。ScreenCast 协议为此提供
`persist_mode`（`SelectSources`）与 `restore_token`（`Start` 的结果）：把令牌在下次 `SelectSources` 里交回，
门户就能静默恢复同一路源。

- **客户端**：`screencast_t::select_sources()` 增加 `restore_token` 与 `persist_mode` 参数（令牌非空才发
  `restore_token`，`persist_mode != 0` 才发 `persist_mode`）；`start()` 返回值从 `vector<stream_info_t>`
  改成 `start_result_t { streams, restore_token }`，`multiple` 从 `Start` 挪到它该在的 `SelectSources`
  （`Start` 的 options 按规范应为空）。响应解析新增 `restore_token` 分支。
- **持久化**：`src/platform/linux/portal_token.{h,cpp}`——令牌按源类型存成
  `<appdata>/portal_restore_token_monitor` / `_window`；文件名只由我们的键（`[a-z0-9_-]`）拼出，门户给的
  字符串只进文件内容；写临时文件再 `rename`、`chmod 0600`，读回时校验长度 ≤ 4096 且无控制字符。
- **后端**：`portal_display.cpp` 的 `init()` 先读令牌、以 `persist_mode = 2` 交给 `SelectSources`，Start
  回来的新令牌与旧的不同才写盘（避免每次会话都改文件）。
- **测试**：`tests/portal/stub_portal.cpp` 的 SelectSources 解析 `restore_token`/`persist_mode` 并把收到的
  令牌回显进 Start 的结果，`portal_client_probe` 传 `probe-restore-token` 并断言拿回同一个值——两个方向都
  被覆盖；`tests/unit/test_portal_token.cpp` 覆盖令牌校验（空/超长/控制字符/`\0`/DEL 拒绝）与键的路径
  逃逸（`../etc/passwd`、`monitor/../../x`、大写、尾随空格全部拒绝）。
- **令牌失效的回退**：令牌跨重启存活，因此可能比它命名的源活得更久（门户重启、显示器被删）。原先
  `SelectSources`/`Start` 一旦失败就直接放弃，用户只剩"手动删令牌文件"这一条路。新增
  `screencast_t::start_session()`：失败且带着令牌时 `close()` 掉半成品会话、重新 `create_session()`
  并**不带令牌**再试一次（门户重新弹选择器），通过 `used_token` 告诉调用方实际用的是哪个令牌；
  `portal_display.cpp` 看到"给了令牌却用了空令牌"就 `clear_restore_token()` 并打一条 warning。
- **测试**：stub 增加 `STUB_PORTAL_REJECT_TOKEN`（带着令牌的 `SelectSources` 回 `code=2`），脚本在同一
  套 d-bus/pipewire 环境里用第二次 stub 跑 `PORTAL_PROBE_TOKEN_FALLBACK=1` 的探针，断言回退成功且
  `used_token` 为空——`ok token fallback node=42`。
- **限制**：门户仍可自行重新弹框（例如选择器被策略禁止静默），令牌只是"尽量恢复"；令牌按 monitor/window
  分槽，同一类源之间不区分具体哪个显示器/窗口；真实桌面上的选择器静默恢复没有无头复现手段，实测需真机会话。
- **会话被门户关闭**：窗口关掉、源被撤销、门户退出时，门户发 `Session.Closed`。客户端在
  `create_session()` 成功后订阅该信号（路径绑定到会话对象），`session_closed()` 以非阻塞方式泵总线并返回
  标志；`portal_display.cpp` 的捕获循环每帧检查一次，命中就记 warning 并以 `capture_e::error` 结束串流。
  没有这一步时 PipeWire 节点只是安静地不再出帧，客户端会看到永久冻结的画面而服务端毫无日志。
- **测试**：stub 增加 `STUB_PORTAL_CLOSE_AFTER_START`（Start 响应之后立刻发 `Closed`），脚本第三场景跑
  `PORTAL_PROBE_SESSION_CLOSED=1` 的探针，断言 3 秒内观察到关闭——`ok session closed`。
- **真机验证步骤**（本机 Wayland 会话，`capture_target = window`）：启动 sunshine → 客户端连上后
  `grep "Streaming the portal" sunshine.log` 应看到 `window` 或 `monitor`；首次串流门户弹一次选择器，
  之后重启 Sunshine 再连应**不再弹**（令牌恢复）；`rm ~/.config/sunshine/portal_restore_token_window`
  或换一个已关闭的窗口后再连，应看到 `Stored a new portal restore token` 或
  `stored portal restore token was refused` 的 warning，并按提示回退到整屏而不是卡住。

### 6.47 NVENC 颜色往返验证与 swscale 重建分支修复（2026-12-05）

Windows 的 NVENC 设备在 D3D11 里完成颜色转换，矩阵/range 直接进 NVENC 的 VUI；Linux 版本换成 swscale
（BGRA → NV12/P010/YUV444P/YUV444P16）再 `cuMemcpy2D` 上传，所以"转换是否正确"必须实测量化。

- **验证方法**：`tools/nvenc_encoder_probe.cpp` 新增 `NVENC_PROBE_COLOR_DUMP` / `NVENC_PROBE_COLOR_RESIZE_DUMP`
  两个钩子——前者把 640×480 的四象限色块（白/红/绿/蓝）经生产设备类编码成 Annex B 写盘，后者把
  1280×720 的同色块喂给 640×480 的编码器，从而走到 `convert()` 里的重建分支。`tools/test-nvenc-color.sh`
  用 ffmpeg 解码成 `yuv420p`，按 BT.709 limited 公式算期望 YUV 并断言（容差 ±6），ctest 名为
  `nvenc_color_integration`（只在有 ffmpeg 的机器注册）。
- **实测**：两条路径的四点全部命中公式值，无偏差——白 `(235,128,128)`、红 `(63,102,240)`、
  绿 `(173,42,26)`、蓝 `(32,240,118)`。这同时证明了 swscale 的矩阵/range 设置与 NVENC 写入流的 VUI 一致。
- **发现并修复的真 bug**：`convert()` 的"图像尺寸与编码尺寸不一致"分支原先硬编码 `SWS_CS_ITU709`，且
  读的是基类 `encode_device_t::colorspace`——生产路径由 `make_encode_device()` 赋值所以看不出来，但设备类
  单独使用（探针、未来的 CUDA 采集后端）时该成员未初始化，实测 `full_range` 读出 160，转换退化成
  **全范围 YUV**（白 255、红 54/98/255）。修复：`prepare_conversion()` 把协商好的
  `sunshine_colorspace_t` 存进设备的 `staged_colorspace`，两个分支都用它选矩阵与 range。修后重建分支
  输出与直接分支完全相同（脚本里 `resized` 组从 4 个 BAD 变为全 ok）。
- **HDR 信令**：同一脚本的另一半——`NVENC_PROBE_HDR_DUMP` / `NVENC_PROBE_HLG_DUMP` 让设备类编出一帧
  P010/HEVC（bt2020 与 bt2020hlg 各一次），ffprobe 断言 VUI 必须是 `color_primaries=bt2020`、
  `color_transfer=smpte2084`（HLG 为 `arib-std-b67`）、`color_space=bt2020nc`、`color_range=tv`、
  `pix_fmt=yuv420p10le`，再把 10-bit 帧解成 `yuv420p10le` 断言亮度全部落在 limited 范围 `[64,940]`
  （实测 180..180）。VUI 来自共享的 `nvenc_base`，所以这同时证明了"客户端色彩空间 → `colorspace_t`
  → VUI"这条链没有在 Linux 上断掉。
- **矩阵/范围表的另一半**：`NVENC_PROBE_COLOR_601_DUMP` 用 `{rec601, full_range=true, 8}` 再编一次同一
  四象限图，脚本断言 VUI 是 `smpte170m` + `pc`，解码四点命中 BT.601 **full-range** 公式（白 255/128/128、
  红 76/85/255、绿 150/43/21、蓝 29/255/107）。这一组与上面的 709 limited 一起，把
  `staged_colorspace` 的矩阵选择与 `videoFullRangeFlag` 两侧都钉住了——之前那两个 bug 都只会在其中一侧
  暴露。
- **4:4:4 10-bit**：`NVENC_PROBE_COLOR_444_DUMP` 走 `yuv444p16` 设备 + HEVC `chromaSamplingType=3`，
  脚本断言 `profile=Rext`、`yuv444p10le`、`bt709`、`tv`，四点与 8-bit limited 值的 10-bit 等价
  （940/512/512、252/408/960、692/168/104、128/960/472，容差 ±6，实测 250/409/960 等偏差来自
  swscale 舍入）。**一个硬件限制顺带被确认**：本机（RTX 3050，NVENC 13.0）H.264 **10-bit 编码不可用**
  （`gpu doesn't support 10-bit encode, format: 1048576`），所以 4:4:4 10-bit 只能走 HEVC——与
  `encoder_platform_formats_nvenc()` 暴露的 `ayuv`/`yuv444p16` 仅在 HEVC 下有效一致。
- **Dolby Vision Profile 8.1**：`NVENC_PROBE_DV_DUMP` 在原生 NVENC 产出的 HEVC 访问单元上调用共享
  `dolby_vision::rpu_injector_t`（与 `video.cpp:3110` 的 nvenc 会话同一条路径）：`configure()` → `stage()` →
  `inject()`，实测 `RPU +152 bytes`。脚本断言文件里恰有一个 UNSPEC 62 NAL（`(byte>>1)==62`）、其 RPU 以
  `0x01 0x19` 前缀开头，且 ffmpeg 仍按普通 HDR10 解码（RPU 是可忽略 NAL，VUI 仍是 `smpte2084`）。这样
  "DV 在 Linux 可用"就不再只靠 Windows 代码路径推断——写入器/注入器的独立解析器单测
  （`DolbyVisionRpu.*` / `DolbyVisionInjector.*`）本来就在 `test_sunshine` 里跑，本项补的是"它确实能拼进
  Linux 原生编码器吐出的 Annex B 码流"。真实杜比客户端能否点亮 DV 仍需硬件，归为外部条件。
- **动态元数据**：`NVENC_PROBE_DYN_HDR_DUMP` 让设备带上一份完整 `nvenc_hdr_metadata`（BT.2020 三原色、
  1000/0.005 nit mastering、目标 400 nit）和一份 `valid` 的 `hdr_frame_luminance_stats_t`（0/900/120 nit、
  九个 maxRGB 分位、`avg_maxrgb_pq` 等），再编一帧 P010/HEVC。脚本按 Annex B 拆 NAL、解析 prefix SEI，
  断言既有 `payloadType 137`（mastering display）又有两条 `payloadType 4` 的 ITU-T T.35：一条
  `b5 00 3c …`（HDR10+）与一条 `26 00 04 …`（HDR Vivid）。实测 355 字节的 IDR 帧里四条 SEI 齐全，
  说明共享的 `dynamic_metadata.build()`（`video_hdr_bitstream.cpp`）与 `nvenc_base` 的 SEI 挂载在 Linux
  上同样生效。
- 仍缺：Dolby Vision RPU 的端到端断言（依赖 RPU 来源，本机无法生成）、CUDA 纹理零拷贝、真机会话。Windows 的 `d3d_nvenc_device_t` 与这里的 `nvenc_device_t` 在"谁来转换/上传"上不同，其余
  VUI 与编码参数走共享的 `nvenc_base`。

### 6.6 ABR 前台应用检测

`src/platform/linux/foreground_app.cpp`（463 行）。

- **KDE**：`:134` `install_kwin_script()` 经 D-Bus 加载 KWin 脚本（静默自动重装），活动窗口变化推送
  到进程内 `org.sunshine.Abr` 服务；`detect()` 返回缓存。
- **niri**：轮询 `niri msg --json focused-window`（2 s，走有界执行），JSON 逐字段类型检查地映射到
  `info_t`；`null`（无焦点窗口）不更新缓存。
- **后端选择**：启动时先探测 `org.kde.KWin` 是否在会话总线上；KDE 保持 KWin 路径，无 KWin 且 niri
  查询可用才启用 niri；两者都无则保持空结果降级。
- **缓存失效**：`:86` `clear_cache()`——生产者已死（脚本重载失败 / niri 查询失败）时清空，ABR 退回
  基于启动器的分类。

### 6.7 合成器输出启用（桌面分发）

`src/platform/linux/compositor_output.{h,cpp}`：`:28` `enable_command()` 是**纯函数**（桌面串 →
命令字符串），`:12` `niri_session()`、`:18` `tool_available()` 提供探针。KDE → kscreen-doctor、
niri → `niri msg output <c> on`、其他 Wayland → `wlr-randr`（wlr-output-management）、X11 → `xrandr`。

> **该设计是事故驱动的**：早期版本把 KDE 分支误写成调用自己，导致 Plasma 下创建/切换 VDD 必崩
> （自递归栈溢出）。现在映射是纯函数并被单元测试逐分支锁死命令字符串。**不要**把 dispatcher 的分支
> 改回可递归的调用。

### 6.8 非 Plasma 会话不再被 kscreen-doctor 阻塞

`src/platform/linux/kscreen_backend.{h,cpp}` + `kscreen_modes.h`。

- **会话判定**：`session_supports_kscreen()` 先看 `NIRI_SOCKET`（niri 无 KScreen），否则要求 desktop
  串含 Plasma/KDE；**每次重新判定不缓存**，所以先于桌面启动的服务在用户登录后仍能接上。不支持则
  **根本不 spawn**。
- **短探测 + 冷却**：查询用 1.5 s 超时，失败/超时武装 20 s 冷却，成功即清除；变更命令仍 10 s 且只在
  探测成功后发出。
- 实测（`advertised_modes("eDP-1")`）：KDE ~699 ms 不变 / niri 0 ms（不再 spawn）/ 无桌面 0 ms /
  声称 KDE 但合成器不应答首次 807 ms 后续 0 ms。

### 6.9 托盘

`src/tray/system_tray.cpp`：VDD 子菜单（显示名 "Zako HDR"）、每 2 s 轮询 `is_vdd_active()` 并变化即
刷新、首次查询时 adopt 残留虚拟屏、危险操作走 Qt `QMessageBox` 确认（Windows 为 `MessageBoxW`，
整体在 `#ifndef _WIN32` 内）、Advanced Settings 子菜单两平台布局一致（导入/导出/重置/清理缓存/
重置显示器），退出文案为 Linux 专用键。Qt 托盘需 `checkbox=1` 才渲染勾选态（Windows 仅凭 `checked`
画 `MFS_CHECKED`，该字段在 Windows 被忽略）。

### 6.10 NVENC YUV 4:4:4

`src/video.cpp`：`:713` `YUV444_SUPPORT` 旗标、`:1520` nvenc 条目 flags、`:1536` 444 格式填
`AV_PIX_FMT_YUV444P`（8-bit）+ `AV_PIX_FMT_YUV444P16`（10-bit 16-bit 移位容器）、
`:1615` h264 sdr444 补 `AV_PROFILE_H264_HIGH_444_PREDICTIVE`。支持与否由真实试编码探测决定。
CUDA=ON 的 kms-egl 路径为三平面渲染（`egl::create_target()`/`sws_t` 的 `is_planar_yuv444()` 判定）。
**边界**：CUDA=ON 的 ram 回退路径（wlgrab/nvfbc，`cuda::sws_t` 的 `RGBA_to_NV12` CUDA 核）仍
NV12-only；VAAPI 444 未开（见 `LINUX_PORT_GAPS.md` §2.11）。

### 6.11 AI API Key 存进 keyring

`src/ai/credential_store.cpp`：`SUNSHINE_BUILD_LIBSECRET`（CMake 可选探测 `libsecret-1`）下用 Secret
Service 替代 Windows 的 DPAPI blob。schema `org.lizardbyte.sunshine.LlmApiKey`，属性
`application=sunshine` / `purpose=llm-api-key`，每用户一条，写入默认 collection；label
`Sunshine LLM API key`。读取优先 keyring、`SUNSHINE_LLM_API_KEY` 仅作引导兜底（与 Windows 一致：
持久化值优先）。清空密钥走同一入口传空串；条目不存在时视作成功（幂等）——libsecret 对"无匹配"返回
FALSE 且不带 `GError`，这点是实测出来的，别按返回值判错。若 env 里仍留着 `SUNSHINE_LLM_API_KEY`，
擦除会明确报错提示先清理 service 环境，否则 key 仍在生效。没装 `libsecret` 时行为与之前完全一致。
验收用例：`tests/unit/test_credential_store.cpp` 的 `RoundTripsThroughTheKeyring`（无 Secret
Service 或本用户已有 key 时 `GTEST_SKIP`，绝不覆盖真实凭据）。

### 6.13 非 KDE 合成器的前台窗口检测

ABR 的前台应用分类原先只覆盖 KDE（KWin 脚本 + 私有 D-Bus 服务）与 niri（`niri msg --json
focused-window`）。`src/platform/linux/foreground_app.cpp` 现在按能力探测四级 producer，任一级缺席
就落到下一级：

1. KWin（唯一带 pid 的 Wayland 源，`org.kde.KWin` 占着总线名即用）；
2. `wlr-foreign-toplevel-management-unstable-v1`——sway / river / wayfire 等 wlroots 系合成器，
   `state` 事件里的 `ACTIVATED` 直接给出前台窗口，每次 `done` 扫描活动项。协议不带 pid，
   靠 exe 名比对识别切换。协议 XML 复用仓库里已有的 `third-party/wlr-protocols/unstable/`
   （`wlgrab` 用的 export-dmabuf 就在同目录），只加了一行 `GEN_WAYLAND`，没有新依赖；
3. niri 的 IPC（原有路径，探针即那条查询本身）；
4. X11 的 `_NET_ACTIVE_WINDOW`（`PropertyNotify` + 2s 定时重读），字段取 `_NET_WM_PID`、
   `WM_CLASS` 第二段（对齐 KWin 的 resourceClass）、`_NET_WM_NAME`（缺失退 `WM_NAME`）。
   整块在 `SUNSHINE_BUILD_X11` 内，因此不改变未启用 X11 的构建。

没有采用 wayland-protocols 的 `ext-foreign-toplevel-list`：它枚举 toplevel 却不带激活状态，回答不了
“谁在前台”。X11 读取逻辑用自建窗口做过端到端验证（pid / class / 含中文标题三项均匹配，测后还原了
根窗口属性）；wlroots 分支在本机无法运行时验证（只有 Plasma 与 niri，niri 不支持该协议），
只验证到符号级。Hyprland 走自己的 hyprctl，仍需单独路径（见 `LINUX_PORT_GAPS.md` §2.5）。

### 6.12 管线帧率的源更新段（KMS）

`src/platform/linux/kmsgrab.cpp` 的 `display_t` override 了
`frame_rate_source()`（`src/platform/common.h:685`），生产
`perf::capture_source_kind_e::drm_fb_flips`：`refresh()` 每次读到 `plane->fb_id` 后调用
`observe_scanout(fb_id)`，只有**扫描出的帧缓冲变了**才记一帧，语义对齐 Windows 的 DXGI present /
WGC arrival（静态桌面记 0）。这填补了上游戏后"源更新帧率"恒为 `unavailable` 的空白——kmsgrab
的捕获循环按串流帧率定速，屏幕冻住时捕获段照样报 60 fps，源段才能暴露"上游没出新帧"。

驱动的 vblank 计数器在本机（NVIDIA）上不可用：`drmCrtcGetSequence` 与 `drmWaitVBlank` 都返回
`EOPNOTSUPP`（实测），所以没有把绝对刷新率当源速率。`wlgrab`（`wlr-export-dmabuf` 一帧一请求，
源速率与捕获速率恒等）与 `x11grab`（定时轮询、未接 XDamage）没有独立信号源，保持
`unavailable`——理由写在 `LINUX_PORT_GAPS.md` §7.1。

### 6.14 剪贴板 data-control 通道（图片 + 非 KDE 文本）

`src/platform/linux/clipboard_data.{h,cpp}`（`SUNSHINE_BUILD_WAYLAND` 下编译）。klipper 只承载
字符串，图片只能走合成器自己的剪贴板，因此这一半用标准化的 `ext_data_control_v1`（Plasma 6 实现；
wlroots 仍只导出 wlr 拼写，那里会保持 text-only）在**独立 Wayland 连接 + 独立线程**上双向同步 PNG，
并同时承载**文本**（§6.4 的 `ext_text` 模式，供没有 klipper 的桌面使用）。

- **双向语义**：`selection` 事件给出带 `image/png` 的 offer 时 `receive()` 到管道读回字节 →
  `clipboard_host` 的回声环/会话检查后发布；反向由客户端帧驱动，建 data source 宣告 `image/png` 并
  `set_selection()`，粘贴时合成器通过 `send()` 取字节，直到别的客户端接走选择（`cancelled`）。
- **回调里绝不阻塞**：`send()` 不直接写管道（大图不装进管道缓冲会死锁事件循环，而事件循环正是
  必须把水排掉的那一方），改为登记 `out_transfers`；读取侧同样以 `recv_fd` + 非阻塞 fd 挂进
  `poll()`，统一带 10 s 截止时间。首版就是踩了这个坑：自发布回读时阻塞读与 `send()` 互锁，
  表现为 `transfer timed out after 0 bytes`、外部 `wl-paste` 也拿不到数据。
- **实测**（Plasma 6，`wl-copy`/`wl-paste` 对照）：594 B、45 KB、3.4 MB 三种尺寸，`us → desktop`
  由 `wl-paste` 取回、`desktop → us` 由 harness 收回，md5 全部一致；自发布回读亦正确。
- **文本风味协商**：`src/platform/linux/clipboard_mime.h`（纯 header，无 Wayland 依赖）决定向 offer
  要哪一种表示——`image/png` 优先；文本按 `text/plain;charset=utf-8` → `UTF8_STRING` →
  `text/plain` → 其它 `text/*` 排序；带非 UTF-8 字符集的表示**拒收**（照原样当 UTF-8 会变乱码），
  不可承载的 offer（`application/*`、`image/svg+xml`、X11 的 `STRING`/`COMPOUND_TEXT`）则一个也不
  请求，宁可不动客户端剪贴板也不清空它。发布文本时同时宣告三种 UTF-8 拼写，`send()` 接受其中任意
  一种。策略由 `tests/unit/test_clipboard_mime.cpp` 10 例固定。
- **文本实测**（Plasma 6，与 klipper 并存）：`set_text("sunshine-ext-text-probe-42")` 后
  `wl-paste --no-newline` 逐字取回同一字符串；外部 `wl-copy` 写入后 sink 收到 `from-wl-copy-77`，
  自发布回读同样会进 sink——这正是 `clipboard_host` 用 `last_text` + 回声环双重去重的原因。
- **能力通告**：`src/rtsp.cpp` 的 `clipboard_image` 不再被 `#ifdef _WIN32` 挡死，改问
  `clipboard_host::image_available()`——协议缺失时仍不通告，客户端不会发出无处落地的帧。
- **未做**：file-offer（`kKindFileOffer`）仍只属于 Windows GUI agent；Linux 侧要支持需接
  xdg-desktop-portal 的文件选择器，记为 `LINUX_PORT_GAPS.md` §2.1b。

### 6.15 远程 USB 的 usbip-utils 主机后端

`src/remote_usb/remote_usb_host_controller.cpp` 新增 `usbip_host_backend::usbip_linux` 方言，
`automatic` 在 Linux 解析到它（Windows 仍是 `usbip_win2`）。生命周期、并发上限、取消、stop 时的
补偿 detach 全部沿用原有跨平台实现，只有两处平台差异：

- **argv**：attach 用 `usbip --tcp-port PORT attach -r HOST -b BUSID`（`--tcp-port` 是全局选项，
  必须写在子命令前），detach 用 `usbip detach -p PORT`；win2 的 `--once/--terse` 在 usbip-utils
  上不存在。
- **端口来源**：usbip-utils 成功时不打印任何内容，端口从内核 vhci 的
  `/sys/devices/platform/vhci_hcd.0/status` 反推——attach 前快照、attach 后取差集，50 ms × 20 次
  有界轮询（内核探针滞后于工具返回）；窗口用文件级互斥串行化，避免并发 attach 认领同一端口。拿不到
  新端口即 `attach_failed`，不留无法 detach 的绑定。vhci 端口是 0 基，绑定沿用 win2 的 1 基表示
  （内部 `port + 1`）。

`backend_supported()` 现在要求 `usbip` 可执行文件存在且 vhci 状态文件可读，任一缺失即回到
`unsupported` 并让 reverse tunnel 保持关闭。部署上仍有一道硬门槛：vhci 的 `attach`/`detach` 属性
只有 root 可写，而本仓 service 以用户身份运行，所以端到端启用需要 root 运行或给 `usbip` 配 sudoers
包装；权限被拒时 detail 会显式指出这一点。单测覆盖 argv 约定、差集推导、0 基端口、无新端口失败与
状态缺失降级。

### 6.16 niri 输出后端（IPC）

`src/platform/linux/niri_ipc.{h,cpp}` + `src/platform/linux/display_device.cpp`。niri 不实现
KScreen 也不实现 `wlr-output-management`（实测 registry 无 `zwlr_output_manager_v1`），但自带
`niri msg` CLI + Unix socket（`NIRI_SOCKET`）与 JSON 输出，因此作为第二个 display_device 生产者。

- **会话判定**：`session_supports_niri()`——`NIRI_SOCKET` 存在即真（niri 会导给所有子进程，即使
  `XDG_CURRENT_DESKTOP` 为兼容性写成 KDE）；声明 KDE/Plasma 且无 socket 即假（不扫目录）；否则扫
  `$XDG_RUNTIME_DIR` 与 `/run/user/<uid>`（服务用文件能力运行时 `secure_getenv` 会隐藏前者）下的
  `niri.*.sock`，按 mtime 新→旧最多探 4 个，`niri msg --json version` exit 0 即认定。
- **有界执行**：读 1.5 s、写 10 s（`vdd_utils::run_logged`，fork/exec + 关 fd + 超时 kill）；
  失败后 20 s 冷却，避免每次查询都拉一个进程。
- **读**：`niri msg --json outputs` → `platf::niri::parse_outputs()`（纯函数，`refresh_rate` 的
  milliHz 转 Hz、`current_mode` 是模式下标、`null` 表示输出关闭）→ 映射成 `compositor_output_t`。
  niri 没有 mode id，`id` 用下标字符串代替。
- **写**：`niri msg output '<name>' mode WxH@R` / `on` / `off`。**`niri msg` 无论请求是否被接受都
  exit 0**（未连接/非法模式只打一行 stdout），所以 `niri_change()` 与 kscreen 一样回读状态判定，
  最多 3 次、间隔 500 ms。
- **HDR / 主屏**：niri 的 IPC 两者都没有，`hdr_state_str` 恒空、`set_as_primary_device()` 返回
  false 并打一次性 warning；`apply_config` 对这两项显式容忍（不把会话判失败）。
- **测试**：`tests/unit/test_niri_ipc.cpp` 11 例覆盖 milliHz 换算、`current_mode` 下标、输出关闭、
  越界下标、缺字段默认值、非对象/坏 JSON 拒绝。

### 6.17 DSU 运动数据服务器（cemuhook）

`src/dsu_server.{h,cpp}` 从 `src/platform/windows/` 挪到顶层共享源（`cmake/sources/host.cmake`），
平台差异只剩一处：`WSAIoctl`/`SIO_UDP_CONNRESET` 的初始化块包在 `#if defined(_WIN32)` 内。协议
实现本身（16 字节 header、CRC32 自校验、INFO/DATA 两种消息、100 字节数据包、客户端超时清理）
一行未改，Windows 预处理结果与合并前逐字相同。

- **数据源**：Moonlight 客户端经 `gamepad_motion_t` 发来的 `LI_MOTION_TYPE_ACCEL` /
  `LI_MOTION_TYPE_GYRO`。挂载点在 `src/platform/linux/input/inputtino_gamepad.cpp` 的 `motion()`，
  与 Windows 的 `dsu_send_motion` 同源。**不是**宿主 IMU —— 早先 gap 文档判断错了。
- **惰性启动**：首个 motion 事件才 `init_dsu_server()`，受 `config::input.enable_dsu_server`
  （默认 false）门控；`start()` 失败即销毁并只告警一次，与 Windows 的生命周期逻辑一致。
- **单位与轴向**：转发客户端原始值（m/s²、deg/s），未到达的那一半传 0，服务保留上一次的值；
  服务端按 cemuhook 约定重排轴向（X=−x、Y=z、Z=−y、Yaw=−y）。
- **配置**：`enable_dsu_server` / `dsu_server_port`（默认 26760）是共享配置键，WebUI 的开关与端口
  在 Linux 上直接生效，无需单独接线。
- **既有怪癖（未改）**：服务端从请求偏移 8（header 的 crc 字段）取"客户端 ID"并回显，而非
  cemuhook 文档的偏移 12。真实客户端一律填 0 所以从未暴露；测试按实际行为断言，避免为"修 bug"
  改动 Windows 也依赖的字节布局。
- **测试**：`tests/unit/test_dsu_server.cpp` 9 例，真实回环 UDP，覆盖 INFO 响应字段、CRC32、
  未订阅不发数据、订阅后收包、加速度/角速度轴向、分次到达的保留语义、未知消息类型、重启。

### 6.18 GNOME Mutter 显示后端

`src/platform/linux/mutter_display.{h,cpp}` 直连 `org.gnome.Mutter.DisplayConfig`（session bus），
`display_device.cpp` 的分发顺序变为 `niri → mutter → kscreen`，三者都不在时仍退化为 no-op 加一条
warning。Mutter 的模型与另外两个后端差别很大，因此接入点全部按它的语义重写：

- **整份替换、一次原子写入**：`GetCurrentState` 拿 serial + 全量配置，改完 `ApplyMonitorsConfig`
  （method 2 = persistent）。没有 per-output 动词，所以 `mutter_change()` 把
  "读 → 改 → 写 → 回读" 串成一个模板函数，3 次重试 / 500 ms，`mutate` 返回 false 表示这条改动
  根本无法表达（如未知 connector）→ 立即停止重试。
- **mode id 是字符串**：Mutter 只接受它自己发出去的 id（`2560x1440@144.001` 这种），`compositor_mode_t::id`
  因此存原串而不是像 niri 那样用下标；改模式 = 把选中的候选标成 `current` 再整份写回。
- **禁用 = 从 logical monitor 里摘连接器**，摘空的 logical monitor 一并删除；启用 = 追加一个
  logical monitor，位置排在现有桌面右边缘（`mutter_right_edge()` 按各 logical monitor 的实际宽度
  换算逻辑坐标）。没有任何 logical monitor 时补一个 primary。
- **主屏是 logical monitor 的 flag**，所以 `set_as_primary_device` 在 Mutter 上能表达与 Windows
  相同的语义（恰好一个 primary），不像 niri 只能退化成"第一个输出"。
- **HDR = color-mode**：1 = `BT.2100`（HDR），0 = default（SDR）；`supported-color-modes` 不含
  BT.2100 时明确报错而不硬写。`hdr_state_str` 只在显示器声明支持 HDR 时才填。
- **复制拓扑**（`LINUX_PORT_GAPS.md` §1.4）：一个 logical monitor 可含多个 connector。
  `is_topology_valid`/`set_topology` 在 Mutter 会话下放行多设备组并按组重建 logical monitor
  （已存在的组沿用原 x/y/scale/transform/primary，新组依次排到右边），`get_current_topology` 用
  `compositor_output_t::replication_source` 把同组输出聚合回一个镜像组，因此 `set_topology` 的
  回读校验对镜像拓扑同样成立。
- **已知约束**：`set_hdr_states`/`set_display_modes` 的"回读确认"用的是 `query_outputs()`，即
  每次重试都重新走一遍 D-Bus（Mutter 的 serial 只有一次有效，不能缓存）。
- **测试**：`tests/unit/test_mutter_display.cpp` 7 例，用真实 sd-bus 消息做编解码往返（构造
  `GetCurrentState` 的返回签名与 `ApplyMonitorsConfig` 的请求体后逐字段读回），不需要合成器；
  没有会话总线时整组 GTEST_SKIP。开发中被这批用例抓出 3 个真 bug：根 tuple 不能
  `enter_container`、monitor 结构签名少一层括号、缺可变 `find_monitor` 重载。
- **未做运行时验证**：开发机上没有 mutter/gnome-shell，`busctl --user introspect` 返回
  `The name is not activatable`。等有 GNOME 会话时可做端到端确认（切分辨率/HDR/主屏 + 镜像拓扑
  + 还原）。

### 6.19 KScreen 镜像拓扑

旧文档断言"kscreen-doctor 没有 replication 命令"，这条是错的：`kscreen-doctor --help` 里就有
`output.HDMI-2.mirror.eDP-1` / `output.HDMI-2.mirror.none`。于是 §1.4 的 KDE 半边不需要 KWin 脚本，
也不需要 libkscreen D-Bus。

- **写入**：`set_topology` 在使能/禁用输出之后追加一次 `kscreen_change`，参数由纯函数
  `src/platform/linux/mirror_plan.h` 的 `platf::mirror::plan()` 算出 —— 它只发差量：
  成员指向组首（`mirror.<source>`），不再需要镜像的输出显式 `mirror.none`（不清就会留下残留关系），
  已经正确的组合一条都不发。
- **能力判定**：`compositor_supports_replication()` 对 Mutter/KScreen 返回 true，对 niri 返回
  false —— niri 没有镜像概念，多设备组在校验层就被拒绝（早失败，报错信息与 setter 一致）。
- **回读**：`get_current_topology()` 用 `compositor_output_t::replication_source`（KScreen 与
  Mutter 都填"源输出的数字 id"）把镜像成员折叠回一个组，因此三后端的拓扑比较、`set_topology`
  自动回退、`apply_config` 的还原校验共用同一套逻辑。
- **顺序**：镜像必须在使能之后发（禁用的输出不能当镜像目标）；失败时回退路径同样重放
  `apply_kscreen_mirroring(current)`，best effort。
- **实测（本机 KDE，2026-10-22）**：`kscreen-doctor output.eDP-1.enable output.eDP-1.mirror.DP-2`
  之后 `kscreen-doctor -o` 报 `eDP-1 enabled` + `replication source: 1`（1 = DP-2 的输出 id），
  随后 `output.eDP-1.disable` 复原。这条命令正是 `mirror_plan` 生成的形态，回读字段也正是
  `query_kscreen_outputs()` 解析的 `replication source:`。
- **实测发现的怪癖**：输出被禁用后**会保留**残留的 `replication source`（eDP-1 关掉后仍报
  `replication source: 1`）。所以 `mirror_plan` 不碰禁用输出上的关系（动它会让整条原子请求失败），
  而是靠"使能 → 再回收"的顺序兜住：需要独立的输出先被使能（此时旧关系复活），随后
  `apply_kscreen_mirroring()` 发现它已启用且不在期望成员里，补一条 `mirror.none` 清掉。
  这条顺序依赖就是 `tests/unit/test_mirror_plan.cpp` 里 `IgnoresAMirrorOnADisabledOutput` 与
  `SwapsWhichOutputCarriesTheRelation` 两个用例的来源。
- **测试**：`tests/unit/test_mirror_plan.cpp` 8 例 —— 已镜像不重复发、新镜像、回收、改指向、交换
  方向（先回收再重指，两条命令的顺序也固定）、禁用输出上的残留关系不碰、未知输出拒绝、扩展桌面
  不变。

### 6.20 HDR 亮度分析：逐像素 max(R,G,B)

- **问题**：Windows 分析器是 D3D11 计算着色器跑 scRGB 帧，看到的是真 max(R,G,B)；Linux 走 KMS
  捕获的 PQ YUV，旧实现直接拿**亮度**当 maxRGB 累加。亮度恒 ≤ maxRGB，饱和纯色下差距是量级级别：
  纯红 100 nits 的帧，亮度只有约 1.2 nits。
- **做法**：`src/video_hdr_analyzer.h`（纯 header，`namespace video::hdr_analyzer`）把每个
  Y'CbCr 三元组按非恒定亮度反矩阵还原成 R'G'B' 的 PQ 信号，取最大者落回 10-bit 码进直方图。
  矩阵系数按帧的 `colorspace` 选：BT.2020 NCL 默认，只有显式 BT.709/470BG/170M/240M 才换 BT.709
  系数（否则 SDR 帧会被 2020 系数算歪）。`G' = Y' - (Kr·R' + Kb·B')/Kg` 用 `Kg = 1 - Kr - Kb`
  归一，灰色三元组因此精确回到自身亮度——这是 `GreyKeepsItsLuma` 用例守的等式。
- **色度取址**：4:4:4 直接同址；4:2:0（P010LE / YUV420P10LE）按最近邻取 `col/2, row/2`。分析在
  已降采样到 ≤1920×1080 的帧上跑，插值成本换不来精度。
- **为什么不上 GPU**：`hdr_analysis_interval = 4` ⇒ 每 4 帧一次、帧已降采样，CPU 每像素 6 次乘加
  可以忽略；而 CUDA/Vulkan 路径要给 scRGB hwdevice 与 VAAPI/软件两条链路都加分支。PQ 数学仍只由
  `video_hdr_metadata.h` 提供（`pq_to_nits` / `st2084_*`），没有第二份实现。
- **契约修正**：`platf::hdr_frame_luminance_stats_t` 的字段注释本来就写着 max(R,G,B)
  （`src/platform/common.h:527-549`），旧实现与之不符；现在实现与文档一致，Windows 软件路径同样
  受益（硬件路径本来就走着色器）。
- **测试**：`tests/unit/test_video_hdr_analyzer.cpp` 10 例 —— 纯红给 100 nits 而不是 1.2、
  灰阶等式、有限/全范围等价、MSB/LSB 等价、4:2:0 色度覆盖每个像素、无色度回退亮度、黑帧
  near-black = 1、坏帧不发布零值、序列号逐帧递增、BT.709 独立矩阵。

---

### 6.21 X11（RandR）显示后端

- **问题**：KDE（kscreen）、GNOME（Mutter D-Bus）、niri（IPC）各有一个后端，裸 X11 会话
  （i3/openbox/bspwm/X11 桌面会话）三个都没有，display_device 只能整段降级。
- **实现**：`src/platform/linux/xrandr_display.{h,cpp}`（`namespace platf::xrandr`），
  `src/platform/linux/display_device.cpp` 增加 `compositor_is_xrandr()` 与
  `query_xrandr_outputs()` / `xrandr_change()`。
- **模型差异**（决定了实现形状）：
  1. output = 连接器，crtc = 时序发生器；**两个 output 共用一个 crtc 就是镜像**，且必须同模式。
  2. 没有 per-output 动词：写 = 一串 `XRRSetCrtcConfig` + 一次屏幕尺寸，无 serial、无校验。
     因此 `apply()` 先快照所有 crtc 与屏幕尺寸，任一步被拒就按快照回滚（`BadMatch`/`BadValue`
     经 `XSetErrorHandler` 捕获，`XSync` 后判定）。
  3. 禁用输出 = 把它从 crtc 上摘掉（`mode=None`, 0 outputs），没有 off 动词。
  4. **RandR 没有 HDR / 色彩模式 / 缩放 / 小数刷新率概念**：`hdr_state_str` 恒空，
     `set_hdr_states()` 对 X11 直接拒绝并打一次性 warning，而不是假装成功。
  5. 主屏是 screen 上某个 output 的属性（`XRRSetOutputPrimary`），可以表达。
- **纯函数 `plan_for()`**（可单测）：把"想要的 state"翻成"每块 crtc 扫哪个模式、放在哪、
  带哪些 output"。拒绝无法表达的组合（未知/未连接的 output、镜像成员模式不一致、
  没有可用模式、多个主屏）。`apply()` 只负责把 plan 落到 Xlib 上。
- **选择顺序**：`compositor_is_xrandr()` 排在 niri / Mutter / kscreen **之后**——Wayland 会话总能
  命中前三者之一，裸 X11 才会落在这里。XWayland 能应答 RandR 读，但永远不会被选为后端。
- **实测**（本机 Plasma 的 XWayland，`DISPLAY=:0`）：`query_state()` 与 `xrandr --query` 逐字段一致
  —— `DP-2 connected primary 1920x1080+0+0`、screen 1920x1080、29 个模式、当前模式
  `1920x1080@59.96`。
- **发现的三个真 bug（都由测试抓出）**：
  1. `crtc->mode` 是 RRMode **句柄**而不是 `resources->modes[]` 的**下标**，按句柄当下标取
     时序会读到越界内存；必须按 `.id` 比对。
  2. `XRROutputInfo::modes[]` 里装的同样是**模式 id**，不是下标。早期实现把它当下标用，
     在 `DISPLAY=:0` 上表现为「id 大于 `nmode` → 条目被跳过」（实测 29 个模式一个都没进列表），
     而 id 恰好落在范围内时会静默取到**另一个**模式的分辨率。现在按 `mode_info.id ==
     resources_mode` 查表，查不到才跳过并记录——xrandr 自身也是这么做的。
  3. 镜像分组原先在**一趟**里完成：成员若在名字排序上早于它的 leader（如 `DP-1` 镜像
     `HDMI-A-1`），成员先建了自己的 crtc 请求，leader 再建一个 → 镜像退化成并排，且可能因为
     需要第二个 CRTC 而整体失败。现在先按 `leader_name` 分组、再逐组生成请求。
- **CRTC 分配还要求合法**：回退分配时除「未被其它组占用」外，还检查该 crtc 在该组**每个**
  output 的 `XRROutputInfo::crtcs` 允许列表里（服务器没给列表时视为不限制）。否则
  `XRRSetCrtcConfig` 会让整份请求被拒，现象是"合成器无视我们"。
- **回滚不冒充成功**：计划被拒时恢复快照，但 `apply()` 仍返回失败（回滚成功不等于应用成功），
  并把屏幕尺寸恢复成**快照**尺寸而不是计划尺寸。
- **测试**：`tests/unit/test_xrandr_display.cpp` 20 例——16 例纯规划（单输出/禁用/并排/镜像共享
  crtc/镜像尺寸不一致/未知或禁用的镜像源/主屏/主屏冲突/无模式/非当前 mode id/旋转与翻转/
  时序换算/**成员排序早于 leader 的镜像**），4 例真机（query 自洽、live 状态可规划、**回写当前
  配置**要么被接受要么带原因被拒）。
- **未验证**：真实 X11 会话下的写路径。本机只有 XWayland，且**没有 Xvfb/Xephyr**，无法起嵌套 X
  服务器；XWayland 侧写操作被接受但布局不变（其 RandR 是只读镜像）。sway/Hyprland 等
  wlroots 兜底当时未做，已在 §6.26 完成。

### 6.22 客户端身份：虚拟屏的规范标识（§1.1 阶段一）

- **问题**：Windows 把每客户端的 GUID 交给 ZakoVDD（`CREATEMONITOR {GUID}:...`），所以每客户端
  是自己的显示器；Linux 没有驱动可交，只能占用物理连接器 + EDID override，而客户端标识此前
  **只进了一行日志**（`vdd_utils::generate_client_guid` 在 Linux 半边恒返回空串）。后果是合成器
  把一个虚拟屏当成所有客户端共用的一台显示器，宿主机重启后也无从判断某连接器属于谁。
- **实现**：新增共享的 `src/vdd_client_identity.{h,cpp}`（加入 `cmake/sources/host.cmake`，
  Windows 同样编译）：
  - `guid_for_identifier()`：RFC 4122 v5（SHA-1，nil 命名空间）UUID，格式与 Windows 交给驱动的
    完全一致（花括号 + 小写十六进制）。
  - `serial_for_identifier()`：同一次派生的前 32 位，永不为 0——EDID 的 serial-number 字段
    （字节 12..15）是**唯一**能承载客户端身份的位置：产品名必须保持 `ZAKO_NAME`，而基块的四个
    描述符槽（DTD1 / 0xFC / 0xFD / DTD2）已全部占用。
  - `vdd_utils.cpp` 两个平台半边的 `generate_client_guid()` 都改为委托这一个实现，杜绝同名不同值。
  - `src/platform/linux/vdd_edid.cpp` 在有客户端标识时用它替换旧的"按分辨率/刷新率派生"序号；
    **无标识符时保持旧值不变**，因此既有的单客户端配置不会被认成新显示器（保住用户已保存的
    显示设置）。`serial_number_of()` 供采纳路径读回。
  - `vdd_utils.cpp` 的采纳路径（`adopt_orphan_vdd_locked`）现在会读出并记录该串号，创建路径也
    记录客户端 GUID + 串号。
- **验证**：`tests/unit/test_vdd_client_identity.cpp` 5 例 + `test_vdd_edid.cpp` 新增 4 例——
  期望 GUID 由 Python `uuid.uuid5(uuid.UUID(int=0), name)` 独立复算（`living-room-tv` →
  `{fed83b8c-4d8b-5380-93f9-2613daf4e420}`），因此这条断言同时钉住"两平台同源"；串号等于 GUID
  前 32 位、恒非零、随标识符而变、无标识符时回落到历史序号；两个客户端的 EDID 只有 seq 字段不同，
  产品名一致。

### 6.23 并行多实例虚拟屏（§1.1 阶段二）

- **问题**：阶段一让虚拟屏"知道"自己属于谁，但后端只有**一台**——`vdd_utils.cpp` 的
  `active` / `active_connector` / `active_edid_opts` 是单实例状态，`create_vdd_monitor()` 在已有活屏时
  直接返回，清理逻辑还会把"非当前活动连接器"的残留虚拟屏一并扫掉。于是第二个客户端接入
  （`session.cpp` 的 `rebuild_old_vdd_id` 链路）必然**销毁重建**，第一个客户端正在看的屏就没了；
  Windows 由驱动按 GUID 建多台，没有这个问题。
- **实现**：把单实例状态换成实例表，规则与状态分离。
  - `src/platform/linux/vdd_instances.{h,cpp}`（加入 `cmake/compile_definitions/linux.cmake` 的
    `PLATFORM_TARGET_FILES`）只装**纯规则**，不碰 DRM，因此可脱离硬件单测：
    `find(records, identifier, selected)` 按 EDID 串号在表里定位请求所属记录（从未记录的串号可
    认领收养来的屏；无身份的调用方退回"选中记录"，即历史单槽行为，且不会因编号过期而误中）、
    `live_count()`、`used_connectors()`、`pick_connector(candidates, unavailable)`。
  - `vdd_utils.cpp`（Linux 半边）保留共享的 `active_*` 会话字段，另加
    `std::vector<instance_t> instances` + `selected_instance`，用
    `store_current_locked()` / `load_instance_locked()` / `clear_view_locked()` /
    `erase_instance_locked()` 在"请求态"与"某台虚拟屏的态"之间搬运；
    `adopt_orphan_vdd_locked()` 改为把**所有**活的虚拟连接器收养进表（原来至多一台）。
  - `create_vdd_monitor(identifier, …)`：`store_current_locked()` → 该客户端**自己**的活屏直接复用
    （EDID 个性化与合成器布局都不动）→ 否则选空闲连接器，候选里排除表中已占用的连接器，以及独占
    会话关掉的物理输出（它们在 sysfs 里同样只显示 "disconnected"，无从分辨）→ 只清理**无主**的
    残留虚拟屏 → 建新记录并选中。选的连接器按现有偏好顺序（DP > HDMI-A > HDMI > eDP > VGA）。
  - `destroy_vdd_monitor(identifier)` / `destroy_vdd_monitor_nolog(identifier)`：只拆自己那台；
    "物理屏复位 + 主屏交还物理屏"只在**最后一台**虚拟屏消失时执行，仍有客户端在串流时不会把
    用户的物理屏重新点亮。`session_t::destroy_vdd_monitor()` 传 `current_vdd_client_id`，
    重建 / 恢复路径（`prepare_vdd()`）统一用同一个 `vdd_identifier`（`vdd_reuse` 时为 `shared_vdd`，
    否则为客户端标识符），因此不会再误拆另一台。
- **平台中立性**：`destroy_vdd_monitor*` 新增的 `std::string_view` 参数在 Windows 半边显式
  `(void)` 忽略——Windows 的隔离由驱动按客户端 GUID 完成，行为逐字不变；声明与默认实参在共享头
  `src/display_device/vdd_utils.h`，调用方不传即保持旧行为。
- **验证**：`tests/unit/test_vdd_instances.cpp` 9 例（同一标识符认领自己的记录；收养来的屏靠串号
  也能认领；**陌生客户端不会继承别人的屏**——这正是回归；无身份调用保持单槽行为；空闲连接器按序
  分配；独占关掉的物理输出被跳过；两客户端最终落在不同连接器上、表内各自可见）。
  合并后全量 `test_sunshine` 805 例 / 791 通过 / 12 跳过 / 2 项环境依赖失败，无新增失败。
- **本机未能验证**：真正的"两客户端同时串流"需要第二个客户端与至少两个空闲连接器；本机断开态
  连接器只有 `DP-1` 与 `HDMI-A-1`（`eDP-1` 是真实内屏，不能占），独占会话还会排除物理输出，
  因此多实例的端到端形态只做到规则层单测 + 单客户端回归。上限本身也受空闲连接器数量约束：
  没有空闲连接器时退回原有行为（返回失败并记录日志），不会去抢别人的屏。

### 6.24 Windows 中立性审计（可复跑）

- **动机**：Windows CI 也构建本仓库，而本分支往共享文件里加了大量 Linux 代码（`git diff origin/master..HEAD`
  = 53 个共享文件、+5462/−381）。两类错误很难靠肉眼发现：改动落进了 `#if defined(_WIN32)` 区域（悄悄
  改变 Windows 编译的内容），或 Linux 专属源被写进了共享构建文件（Windows 去编译它）。
- **工具**：`tools/audit-windows-parity.py`（默认比对 `origin/master..HEAD`，可传 `<base>..<head>`）。
  - 检查 1：对每个共享文件重建**预处理嵌套栈**（识别 `#ifdef _WIN32`、`#if defined(_WIN32)`、`#ifndef _WIN32`
    的 `#else` 分支），再用 `git diff -U0` 把每一处增/删行映射回行号，只报"会被 Windows 编译到"的改动行，
    供人工逐条判断。纯预处理指令行不计（那是改动的形状，不是 Windows 编译的代码）。
  - 检查 2：`cmake/sources/host.cmake`（共享）不得出现 `src/platform/linux/` 下的任何源；`src/platform/linux/`
    下每个 `.cpp` 都必须被 `cmake/compile_definitions/linux.cmake` 显式列举或 glob 覆盖。
- **当前结果**（2026-10-22，HEAD `d0ae854b`）：
  - 检查 2：27 个 Linux 专属源，**0 个未列举、0 处泄漏**。
  - 检查 1：36 行需人工判断，逐条已核，全部为**有意的平台化**，没有意外改动：
    - `src/display_device/vdd_utils.{h,cpp}`：`windows.h` 与 `WIN32_LEAN_AND_MEAN` 收进 `#ifdef _WIN32`
      （原本无条件，Linux 编不过）；Windows 半边的 `destroy_vdd_monitor*` 用 `(void) client_identifier` 显式忽略
      新参数，内部调用改传 `{}`（等价于旧的单实例行为）。
    - `src/entry_handler.cpp`：`windows_utils.h` 的 include 加 `#ifdef _WIN32`（上游原本无条件）。
    - `src/globals.{h,cpp}`：`VDD_NAME` / `ZAKO_NAME` 提出门控（Windows 取值不变），并新增规范常量
      `ZAKO_DEVICE_ID`（"23172"，会话把它当显式虚拟屏请求；不再由平台各自写死）。
    - `src/rtsp.cpp`：图片剪贴板能力在 Windows 侧仍是 `constexpr bool images = true;`（行为逐字保持），
      Linux 侧改问 `clipboard_host::image_available()`。
    - `src/nvhttp.cpp` / `src/nvhttp/display_control.cpp`：去掉 Windows 专属门控的地方，Windows 取值不变
      （`VddCapabilityVersion` → `capability_version`，`#else 0` 分支删除）。
    - `src/platform/windows/display_vram.cpp`：`HDR_ANALYSIS_{INTERVAL,MAX_WIDTH,MAX_HEIGHT}` 改为引用共享
      `video_hdr_metadata.h` 的 `hdr_analysis_*`，取值仍是 4 / 1920 / 1080（`src/video_hdr_metadata.h:330,337,338`），
      Windows 行为逐字不变。
    - `src/platform/windows/input.cpp`：只改 include 路径（`dsu_server.h` → `src/dsu_server.h`）。
    - `src/tray/system_tray.cpp`：新代码全在 `#ifndef _WIN32`；被去掉的 `#ifdef _WIN32` 只让**菜单布局**
      在 Linux 上跟 Windows 对齐，Windows 分支设置的菜单索引与文本不变。
    - `src/video.cpp` 的 `#if !defined(_WIN32) … #else`：Vivid T.35 是本分支的 Linux 特性，Windows 侧给空
      `vivid_formats` / `vivid_codec`，原生 NVENC/AMF 路径不受影响。
    - 新文件 `src/dsu_server.{h,cpp}`（Windows 的 `WSAIoctl` 块在 `#if defined(_WIN32)` 内）、
      `src/vdd_client_identity.{h,cpp}`（纯 std）、`src/video_hdr_analyzer.h`（仅 Linux 路径引用）已单独复核。
- **复跑方式**：`python3 tools/audit-windows-parity.py`（推上游前跑一次；检查 2 非零退出即视为回归）。

### 6.25 可选依赖：没有 libsystemd 也能构建

- **问题**：`cmake/compile_definitions/linux.cmake` 一直把 libsystemd 当可选依赖（`pkg_check_modules(LIBSYSTEMD
  libsystemd)` + `else()` 分支只打一行 STATUS），但三处代码把它当成了硬依赖，在没有 `libsystemd` 开发包的
  系统上构建会失败：
  1. `src/platform/linux/display_device.cpp` 无条件 include `mutter_display.h`，而后者无条件
     `#include <systemd/sd-bus.h>` → 缺头文件即编译失败。
  2. `src/platform/linux/foreground_app.cpp` 无条件包含同一头文件，且 KWin 前台生产者整段调用 sd-bus。
  3. `src/rtsp.cpp:1228` 在 Linux 侧无条件调用 `clipboard_host::image_available()`，而
     `src/clipboard_host.cpp` 只在 libsystemd 存在时才被编入 → 头文件放开后错误从"编译失败"变成"链接失败"。
  另外 `SUNSHINE_MUTTER_DISPLAY` 这个宏除了 cmake 里定义它之外**没有任何使用点**，是残留。
- **做法**：把"有没有会话总线"收敛成一个宏 `SUNSHINE_HAVE_SDBUS`（libsystemd 找到时定义，同时荷载
  `SUNSHINE_CLIPBOARD_HOST`），并让三个模块**自带退化实现**，调用方不必写 `#ifdef`：
  - `src/platform/linux/sdbus_session.h`：没有 sd-bus 时 `open_user_bus()` 返回 `nullptr`（类型前向声明，
    调用方仍拿到 `sd_bus *`）。每个调用方本来就把"总线为空"当作"这个生产者不可用"，语义正好。
  - `src/platform/linux/mutter_display.h`：只前向声明 `struct sd_bus_message;`，不再强迫包含者拉进 sd-bus 头。
  - `src/platform/linux/mutter_display.cpp`：实现在 `#if defined(SUNSHINE_HAVE_SDBUS)` 内，`#else` 半边
    （整个后端自报"这里没有 Mutter"，一次 info 日志说明原因）之外保留纯函数 `find_monitor` /
    `find_logical_monitor` / `current_mode` / `matching_mode`，它们只对 `state_t` 做运算。
  - `src/rtsp.cpp` / `src/clipboard_host.h`：`clipboard_host.h` 在无 provider 时给出 inline 的
    `start()` / `stop()` 空实现与 `image_available() → false`，于是"没有剪贴板主机"自然等于"不通告图片能力"。
  - `tests/CMakeLists.txt`：`test_mutter_display.cpp` 用手写 sd-bus 消息做编解码往返，无 libsystemd 时不参与
    构建（与 `if (WIN32)` 排除同一处）。
  - 删掉 `SUNSHINE_MUTTER_DISPLAY`；`else()` 分支的 STATUS 文本改为列出受影响功能。
- **验证**：用一个假 `pkg-config` 把 libsystemd 报成缺失（其余模块转发给真 pkg-config），单独配置一棵
  `build-nols` 并完整构建：
  ```sh
  printf '#!/bin/sh\nfor a in "$@"; do case "$a" in *libsystemd*) exit 1;; esac; done\nexec /usr/bin/pkg-config "$@"\n' > /tmp/pkgconfig-stub/pkg-config
  cmake -B build-nols -S . -G Ninja -DPKG_CONFIG_EXECUTABLE=/tmp/pkgconfig-stub/pkg-config \
    -DSUNSHINE_ENABLE_CUDA=OFF -DBUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release
  ninja -C build-nols sunshine test_sunshine
  ```
  结果：配置阶段打印 `libsystemd not found - session-bus features disabled …`，`sunshine` 与 `test_sunshine`
  均构建成功且无警告；`build-nols/tests/test_sunshine` 798 例 / 784 通过 / 12 跳过 / 2 环境依赖失败——
  与主构建的 805 例相比正好少掉 7 个 Mutter 编解码用例，失败面完全一致。
- **无 libsystemd 时的功能面**：剪贴板主机（文本 + 图片）不启动、GNOME 显示配置后端自报不可用（KScreen /
  RandR / niri 继续工作）、KDE 的 KWin 前台生产者不可用（niri IPC、wlroots 协议、X11 三个生产者不受影响）。
  Arch 包的 `depends` 里本来就有 `systemd`，所以正常安装不受影响；这条修复只针对自建/裁剪发行版。

### 6.26 wlroots（wlr-randr）显示后端

- **问题**：§6.21 之后仍有一个显示后端缺口 —— sway / Hyprland / labwc / wayfire 这类 wlroots
  合成器。它们既不是 KDE（无 kscreen-doctor），也不说 Mutter 的 D-Bus 接口，更不是 niri（没有
  `NIRI_SOCKET`），于是整段 display_device 降级，客户端的分辨率/开关请求都被丢弃。
- **为什么走 CLI 而不是直接绑协议**：wlr-output-management-unstable-v1 是 Wayland 协议，读它就得
  编出协议代码并持有连接；而四个后端里有三个已经是"通过小工具说话"（kscreen-doctor、niri msg、
  xrandr CLI），多一个 `wlr-randr` 与此一致，也避免为一个多数构建用不到的合成器把协议代码
  链进二进制。本仓 `third-party/wlr-protocols/` 里本来就有该 XML（§2.10 的前台检测用过），但这条
  路径不需要它。
- **会话判定**：wlroots 合成器**不设置**任何 `NIRI_SOCKET` / 总线名 / 环境变量可供识别，唯一的
  诚实答案来自探针本身：跑一次 `wlr-randr` 看它是否列出 head。为了不让这个探针在每次状态读取时
  都去敲一次合成器，`session_supports_wlr_randr()` 缓存结论，失败则置 20 s 冷却；工具不在
  `/usr/bin`、`/usr/local/bin`、`/bin` 时直接判否（服务环境的 PATH 不可信，与三个前辈一致）。
- **选择顺序**：niri → Mutter → **wlroots** → X11(RandR) → KScreen。wlroots 排在 RandR **之前**是有
  意的：wlroots 会话里 XWayland 也在跑，它同样应答 RandR 读取，但真正拥有连接器的是 wlroots 输出
  管理器；把 RandR 排在前面会让这类会话落到一个只读镜像上。
- **协议形状带来的行为**（与另外三个后端的差异）：
  1. **一次写 = 整份配置**：`wlr-randr --output X --on/--off/--mode …` 会重新应用它读到的每一个
     head，所以单个输出的开关/模式请求只需列出该输出，其余 head 保持原样。
  2. **模式 id 是字符串**（如 `3840x2160@59.94`）：工具把速率换算成 millihertz（`round(hz*1000)`）
     再回匹配，因此解析出来的 spec 可以原样回传 —— 这条往返由
     `WlrRandr.ModeSpecRoundTripsMillihertz` 与 `WlrRandr.ParsedSpecsAreAcceptedBackAsArguments` 把守。
  3. **启用一个关着的 head 不需要我们给模式**：工具会替它填上 preferred 模式（源码
     `fixup_disabled_head()`），紧随其后的模式请求再覆盖掉，语义与 KScreen/niri 的"先开再设"一致。
  4. **无主屏字段、无镜像动词、无 HDR 控制**：`set_as_primary_device()` 与 HDR 请求显式跳过并打
     一次性 warning，`compositor_supports_replication()` 返回 false（多设备组在校验层就被拒绝）。
  5. **工具会对 argv 做严格解析**：`--tcp-port` 那类"必须前置于子命令"的坑在 wlr-randr 上不存在，
     但输出名来自合成器、而我们经 `/bin/sh` 执行，因此名字一律按 shell 规则转义
     （`WlrRandr.QuotesOutputNamesForTheShell`）。
- **`--dryrun`**：wlr-randr 能把整份配置交给合成器**测试**（协议的 test 请求），`build_args(..., true)`
  已打通；写路径目前与另外三个后端一样只做"回报 + 回读校验"，尚未把 dryrun 接到 apply 前。
- **测试**：`tests/unit/test_wlr_randr.cpp` 8 例 —— 列表字段、模式与 flag、禁用 head 的默认几何、
  未知字段的向前兼容、enable/disable/mode 的 argv 形状、多 head 一次调用、shell 转义、dryrun 只在
  有请求时追加、millihertz 往返、以及"没有工具就不认领会话"。
- **用真工具做的验证**：从 emersion/wlr-randr 的 `main.c` 在 `/tmp` 编译出真二进制（对方仓库里没有
  Makefile，用 `wayland-scanner` 生成客户端代码后 gcc 直编），在本机 Plasma 会话下实测它的失败
  分类正是本后端探测所依赖的两个串：有合成器但没有该协议时输出
  `compositor doesn't support wlr-output-management-unstable-v1` 且 exit 1；没有合成器时输出
  `failed to connect to display` 且 exit 1（两者都走 stderr，而 `vdd_utils::run_logged` 抓的是
  合并输出）。
- **未验证**：成功路径（读回真实 head、真正改模式/开关）。本机**没有任何 wlroots 合成器**，
  sway/wlroots/wlr-randr 都未安装，无法起一个来做端到端；因此这条后端的正确性证据是
  协议/源码契约 + 单测 + 失败分类的实测，而不是一次真实的模式切换。

### 6.27 显示后端的判定顺序（可测契约）

- **问题**：五个后端都可能对同一个会话"举手"，其中两个还会在**不属于它**的会话里应答：
  XWayland 在**每一个 Wayland 会话**里都应答 RandR 读，KScreen 只要 `kscreen-doctor` 存在就应
  答（wlroots 合成器并不理会它）。所以"先问谁"不是实现细节而是契约：先问 RandR 会让
  sway/Hyprland 会话悄悄落到真实输出的只读镜像上。
- **做法**：把顺序抽成 `src/platform/linux/display_backend.h` 里的 header-only 选择器
  `platf::select_display_backend(supported)`——按 `niri → mutter → wlr_randr → xrandr → kscreen`
  依次问谓词，**第一个举手就是答案，之后的谓词一次都不调用**（探测不白花，尤其 wlroots 的探测
  可能真的去跑一次 `wlr-randr`）。`display_device.cpp` 的 `compositor_is_*()` 四个助手与
  `query_outputs()` 的派发都改成经由 `selected_backend()`，成本与改前逐次问助手完全相同。
- **理由写在头文件里**，逐条对应：niri 有独占 socket；Mutter 占一个只有 GNOME 会发布的
  bus name；wlroots 的 output manager 才是连接器真正的所有者；RandR 是裸 X11 会话仅剩的
  API；KScreen 是兜底（它没有自己的探测，所以是"其他都拒绝之后剩下的那个"）。KScreen 的排除
  条件仍写在 xrandr 谓词内部（Plasma 会话不能被 XWayland 镜像服务），顺序本身不掺平台判断。
- **测试**：`tests/unit/test_display_backend.cpp` 7 例，用假谓词把顺序钉死，无需任何合成器
  （一台机器装不下 Plasma/GNOME/niri/sway 四种会话）——含"wlroots 必须赢过 XWayland 镜像"
  这一条，以及"探测在胜者处停止"（全举手时只问了 niri；无人举手时问满四个后落到 KScreen）。
- **未覆盖**：真会话里的端到端（要真起 sway/GNOME），同 §6.16/§6.18/§6.26 的诚实边界。

### 6.28 客户端触控事件与 Windows 的接触语义对齐

用户报"多点触控好像有问题"。排查的**第一个结论是"不是本分支的回归"**：`src/platform/linux/input/
inputtino_touch.cpp` 与上游逐字相同（`git diff origin/master:<file> HEAD:<file>` 为空），inputtino
的引脚也与上游一致（`d28ec79eb63324e68d73a7de22bcb5ff0a6f6bf8`）。问题在上游 Linux 路径本身。

上游那份实现把客户端事件直接当成设备调用：`HOVER/DOWN/MOVE` 一律 `place_finger`，
`UP/CANCEL/HOVER_LEAVE` 一律 `release_finger`，`CANCEL_ALL` 只留了一行 `// TODO`。对着 Windows
实现（`src/platform/windows/input.cpp` 的 `populate_common_pointer_info` 与 `touch_update`）逐条
比对后，有**三处语义偏差**，每处都能在多指手势里看出症状：

| 偏差 | Windows 语义 | 上游 Linux 的行为 | 症状 |
|---|---|---|---|
| `CANCEL_ALL` 未处理 | `cancel_all_active_touches()`：释放全部已按下触点 | 什么都不做 | 客户端取消手势（失焦/手势中断）后主机仍按着旧触点，下一根手指到达时被当成**第三根**手指——捏合/双指滚动随即错乱 |
| `HOVER` 当成触点 | hover 只标 in-range、不进 contact（`INRANGE\|UPDATE`，不含 `INCONTACT`） | `place_finger`，把 `pressureOrDistance`（hover 时是**距离**）当压力写下去 | 支持 hover 的客户端会在屏幕上留下**幻影触点**，且压力值是错的量纲 |
| 未上报旋转（`LI_ROT_UNKNOWN = 65535`）与零压力 | 未知旋转 → 方向 0；压力为 0 → 512/1024 | `65535` 走 0..360→-90..90 换算后落到取整边界，被 inputtino `clamp` 成 **90°**；压力为 0 就传 0 | 每个触点都自称"横躺 90°"、压力 0；部分应用/合成器的接触面积与手势判定跟着变 |

另外补了 Windows 有而上游 Linux 缺的两件事：未知事件类型打警告（Windows 会
`BOOST_LOG(warning) << "Unknown touch event"`），以及触点表溢出（>16 个 pointer）时先取消全部
再安置新触点（Windows 的 "No unused pointer entries! Cancelling all active touches!"）。

- **做法**：把"事件 → 动作"抽成 header-only 的纯函数
  `src/platform/linux/input/touch_plan.h`（`plan_for()` / `orientation_for()` / `pressure_for()` /
  `known_event()`），`inputtino_touch.cpp` 只负责执行动作并维护**每客户端**的
  `active_touch_pointers` 集合（`client_input_raw_t` 里新增字段，注释说明为什么必须挂在客户端上：
  设备是 MT-B 有状态的，只有客户端知道哪些 pointer 按着）。
- **测试**：`tests/unit/test_touch_plan.cpp` 14 例——hover 不产生触点 / hover 会释放已按下触点、
  UP/CANCEL/HOVER_LEAVE 释放、CANCEL_ALL 释放全部、BUTTON_ONLY 与未知类型不动状态、旋转 0..360
  全表映射且恒在 -90..90 内、`LI_ROT_UNKNOWN` 不声称方向、零压力回落到 0.5、触点表溢出时
  `release_all` + 重放新触点、已知触点更新不算新触点。不碰 uinput，也不需要真实客户端。
- **诚实边界**：本机没有 Moonlight 客户端可做端到端手势验证（合成器与内核事件流也读不到：uinput
  建出的节点是 `0600 root:root`，合成器靠 logind `TakeDevice` 打开，我们的探针只能验证"设备声明
  了 BTN_TOUCH + `INPUT_PROP_DIRECT` + 16 槽位"）。所以"多点触控确实好了"这一步需要用户在真机上
  用两指手势确认；若症状不是上述三类，请把客户端与手势描述出来，我再往下查。

### 6.29 虚拟触屏在 KWin 上的输出归属（`kwin_input_device`）

§6.28 把事件语义对齐到 Windows 之后，用户复报"什么都点不动"。证据链把问题从我们的事件层推到
合成器的投递决策：内核 → libinput 的事件流正常（`/tmp/touchprobe` 直接注入，`libinput
debug-events` 可见 `TOUCH_DOWN/UP`），XWayland 指针跟随，但自建的 `wl_touch` 观察者客户端
（`/tmp/wlobserve`，绑 `wl_seat` + `xdg_shell` 全屏窗口）收不到任何触摸事件。

KWin 侧（`src/backends/libinput/connection.cpp`）：

- `applyScreenToDevice()` 为每个触屏设备推断 output：物理尺寸匹配 → **内屏** → 第一个 output。
  虚拟设备的物理尺寸是 0×0，于是落到内屏（本机 `eDP-1`，串流时是禁用的那块）。
- `LIBINPUT_EVENT_TOUCH_DOWN` 在 `device->output()` 为空时丢弃事件。
- `mapToWorkspace=false`（默认）把 0..1 坐标限制在同一块输出内。

实现：新增 `src/platform/linux/kwin_input_device.h/.cpp`。

- `plan_mapping(enabled_outputs, streamed_output)` —— 纯函数：始终 `map_to_workspace = true`
  （Windows 语义），`output_name` 优先流式连接器，否则 `enabled_outputs.front()`，都没有就留空；
- `collect_matching_nodes()` —— 纯函数，按设备名从 `/sys/class/input` 里挑 `eventN`（排序，稳定）；
- `enabled_outputs()` —— 扫 `/sys/class/drm/card*-*` 的 `status`/`enabled`，剥掉 `cardN-` 前缀；
- `available()` / `apply()` —— 会话总线上查 `org.kde.KWin`，再对
  `/org/kde/KWin/InputDevice/<eventN>` 写 `outputName` 与 `mapToWorkspace`；
- `sync_our_touch_devices(streamed)` —— 编排，无 KWin 时打一行 debug 就返回。

接线：`inputtino_common.h` 的 `client_input_raw_t` 创建触屏后调用一次；`display_device.cpp` 的
`apply_config()` 成功末尾与 `revert_settings()` 末尾各调用一次（输出集合刚变过，映射必须跟着变）。

验证：7 例判定/匹配单测 + 1 例 live 冒烟（真机 `event30`，写入成功后回读 `outputName="DP-2"`；
未流式时自动 skip）。真机确认：设置前触摸无反应，设置后立即恢复。

边界：属性不持久化到 `kwinrc`，KWin 重启后需重新设置（下一次会话或显示变更会补上）；非 KDE
合成器无此 API。这套映射**只作用于触摸设备**：笔设备由独立的输入类
（`src/platform/linux/input/inputtino_pen.cpp`）创建，KWin 对 tablet 的归属规则不同，
`sync_our_touch_devices()` 因此显式跳过它（`tests/unit/test_kwin_input_device.cpp` 里有
"笔设备不能被误配"一例守护），并不表示笔输入不受支持。

### 6.30 虚拟屏存在期间的主屏归属（对齐上游 #1175）

上游 `0219abe2`（#1175，2026-10-23）修的是 Windows 侧同一个语义：`vdd_as_secondary`
（物理屏为主屏、虚拟屏为副屏）原来直接把 `physical_devices` 按枚举顺序铺进拓扑，而"枚举结果
不保证首个设备就是原主屏"，于是副屏可能被设成主屏。它改成把 **VDD 创建前识别的原主屏**放到
拓扑第一位。

Linux 后端没有"有序拓扑"这个原语，每个合成器给的是**每输出的主屏标志**（kscreen 的
`priority 1`、Mutter 逻辑监视器的 `primary`、RandR 的 primary output），但同一个隐患换了形态
存在：`vdd_as_secondary` 原来对**每一个**物理输出都发一次 `hint_primary_output(…, 1)`，
而主屏标志是"后写覆盖先写"，所以最终主屏落在合成器最后处理的那个输出上——多显示器时可能正是
用户没在看的那块屏。

对齐后的规则：

- 新增 `src/platform/linux/vdd_primary_plan.h`（纯函数，7 例单测）：
  `secondary_plan(physicals, vdd, original_primary)` —— **只有已知的原主屏会被提升**，
  其余物理输出显式降为副屏；原主屏未知（已拔掉 / 名字对不上 / 从来没观测到）时**整个物理侧
  一个 hint 都不发**，只把虚拟屏降为副屏，让合成器保留它已有的主屏——这是唯一不会把主屏
  交给错误屏幕的答案；
- 原主屏在**进锁之前**采样：`apply_vdd_prep()` 先读一次合成器（走共享 API
  `display_device::is_primary_device()`，五个后端都覆盖），再取 `state_mutex`。必须这样排，
  因为该查询会枚举输出、可能反向调用 `vdd_utils`（`is_vdd_connector()` →
  `enum_available_devices()` → `offlined_physical_connectors()`），而 `state_mutex` 不是递归锁；
- 采样结果保存在 `original_primary_connector`，跨多个串流会话沿用，直到**最后一个**虚拟屏销毁时
  归还主屏角色后再清空（下一次会话重新采样当时的真实布局）；
- 采样点早于 `restore_offlined_physicals()`：被独占会话强制关掉的屏此刻读作 disconnected、不会
  被采到，此时宁可不提升也不猜。

验证：`tests/unit/test_vdd_primary_plan.cpp` 7 例（已知主屏提升且其余降级/未知主屏不碰物理侧/
原主屏已拔掉/记录里是虚拟屏本身/销毁时归还/无记忆时什么都不做/无物理屏时只降级虚拟屏）。
真机无法覆盖两屏以上并发场景（见 §十一 的诚实边界）。

### 6.31 第四轮 review：客户域会话模式、失败回滚与构建门控

同日第三批 review（`5638185757`）指出四个真问题，都已修：

- **会话模式写错客户端**：`set_vdd_session_mode()` 与 `wait_for_mode_publication()` 原来都只操作
  "共享视图"（`cached_width`/`active_edid_path`/`selected_instance` 描述的那块屏）。单客户端时
  这就是唯一那块屏，但两个客户端并存时，A 的请求可能落到 B 的连接器上，连 EDID 一起覆盖 B。
  现在两个函数都多收一个 `client_identifier`：
  `src/platform/linux/vdd_instances.h` 新增纯函数
  `session_mode_target(records, identifier, selected)` 返回三态——`selected`（未识别调用方，
  保持原行为）/`instance`（该客户端有自己的活显示器，先 `load_instance_locked` 把视图切过去）/
  `stash_pending`（它的显示器还不存在：把请求存进 `pending_session_modes`，**视图一个字节都不写**，
  等 `create_vdd_monitor()` 创建该客户端显示器时再取用）。凡是"这条请求属于谁"的判定都走
  `find()`，所以上一轮 `adopt_orphan_vdd_locked()` 从 EDID serial 恢复的孤儿显示器也能匹配上。
  通话链：`session.cpp` 的 `prepare_vdd()`（用 `vdd_identifier`）与 `apply_vdd_display_stage()`
  （用 `config::video.vdd_reuse ? "shared_vdd" : get_client_id_from_session(session)`，延迟重试的
  定时器回调里也在捕获时算好同一个值）。
- **创建失败污染共享视图**：`create_vdd_monitor()` 从"开始描述请求"到最后成功之间有多条失败返回
  路径（连接器被占、EDID 写不进、使能失败等）。原来失败返回时共享字段仍描述着这次没起来的
  显示器，紧接着的 `store_current_locked()` 就会把它写进**上一个客户端**的记录，用一块从没存在
  过的屏覆盖掉它的身份。现在进了这段就架一个 `view_restore_t` 作用域守卫，析构时按进入时的
  `selected_instance` 决定 `load_instance_locked()` 还是 `clear_view_locked()`，成功路径
  `restore_view.armed = false` 解除。
- **`find_master_holder()` 泄漏 fd**：成功分支在 `*out_fd = target_fd` 之后直接 `return true`，
  而它 `pidfd_getfd()` 得到的 `dup_fd` 没关——每成功一次泄漏一个 DRM fd。现在成功分支也先
  `::close(dup_fd)`（`*out_fd` 存的是持有者自己的 fd 号，调用方会重新 `pidfd_getfd` 取一次，
  所以关掉不影响语义）。
- **libdrm / libcap 无条件依赖**：`cmake/compile_definitions/linux.cmake:128` 只在
  `LIBDRM_FOUND AND LIBCAP_FOUND` 时定义 `SUNSHINE_BUILD_DRM`，但 `vdd_utils.cpp` 的头文件与
  符号使用没有全部跟随这个开关——关掉 DRM 的构建会编译失败。现在 `<sys/capability.h>`、
  `<xf86drm.h>`、`<xf86drmMode.h>`、`elevated_caps`、以及全部 `drmIoctl`/`drmMode*`/`cap_*` 使用点
  都落在 `#if defined(SUNSHINE_BUILD_DRM)` 内；无 DRM 构建下 `elevated_caps` 是空操作，代码路径
  退化为"依赖二进制自带的有效能力集"，这一点写在替代实现上方。

验证：`tests/unit/test_vdd_instances.cpp` 新增 5 例（未识别调用方保持视图 / 请求跟随自己的客户端
即使别的客户端正被选中 / 客户端还没有显示器时暂存 / 记录已不活时暂存待重建 / 上一轮收养的
无名字显示器按 serial 命中），`VddInstances.*` 共 14 例全绿；全量 `test_sunshine` 665 用例
660 通过；`python3 tools/audit-windows-parity.py` 确认落入 Windows 区域的改动行为 0。
两客户端并发现场本机无法构造（只有一个客户端），所以上面第一条的正确性由纯函数单测覆盖。

### 6.32 第五轮 review：设备归属、跨卡编号与两处打包缺陷

五个独立缺陷，都能在没有第二个客户端的机器上判定：

- **虚拟屏按名字定位会碰到别人的屏**：`prepare_vdd()` 用
  `find_device_by_friendlyname(ZAKO_NAME)` 取设备 id，而所有虚拟屏的友好名都是同一个
  `ZAKO_NAME`；两个客户端并存时它可能指向另一个客户端的监视器，随后的
  `update_vdd_resolution()` 模式发布判定与 `apply_vdd_display_stage()` 的
  `wait_for_mode_publication()` 就会对"不是本次会话在串流的那块屏"校验成功。
  新增 `vdd_utils::owned_virtual_display_connector(owner)`：在实例表里按 EDID 串号
  （`vdd_instances::find`）定位该 owner 的记录，只有连接器仍为 `connected` 才返回其裸名
  （Linux 的设备 id 就是连接器名）；无记录或已断开返回空。`prepare_vdd()` 与
  `apply_vdd_display_stage()` 都用它覆盖按名字取到的 id，并在替换时打 debug 日志。
  Windows 半边不经过这段（`#ifndef _WIN32`），驱动按 GUID 隔离。
- **跨卡连接器编号对不上**：`kms_display_names()` 的 `conn_type_count_t` 声明在卡循环**之外**，
  一台机器两张卡时第二张卡的 DisplayPort 会被播成 `DP-2`；而 `display_t::init()` 每卡都从零
  编号，于是监视器列表里的名字解不回 CRTC，虚拟屏的裸名还可能在别的卡上误命中。
  新增 `connector_numbering(card_dir, hwdevice_type)`：用与枚举**完全相同**的卡顺序与跳过规则
  （含 `mem_type_e::cuda` 的 NVIDIA 过滤及其 `encoder != "nvenc"` 例外）预演一遍共享计数器，
  记下每张卡的起始值；`init()` 取 `live_virtual_display_card()` 把搜索钉在宿主卡上，
  非宿主卡直接跳过，并按"名字来自监视器列表 → 用共享起始值；名字是虚拟屏裸名 → 用 card-local
  零起始"两种口径各自重建 `crtc_to_connector_name`，每次重试都从同一 base 开始。
- **PulseAudio 操作对象可能为空**：`pa_context_load_module` / `unload_module` /
  `get_server_info`（sink 与 source 各一次）/ `set_default_source` 在上下文未就绪时返回空指针，
  而调用点无条件 `alarm->wait()`——`alarm_t` 没有超时，等待永不返回，整个启动或会话清理会挂死。
  八处调用后都判空、记 `pa_strerror(pa_context_errno(...))` 并返回该函数的失败值
  （`PA_INVALID_INDEX` / `-1` / 原名 / `false`）。
- **本地包的版本戳读得太早**：`packaging/arch-local/PKGBUILD` 在顶层读构建树里的版本戳，而
  makepkg 先跑 `prepare()`（其中会重新 link）再读 `pkgver`，重新链接后包名与包内二进制会不一致。
  改成 `pkgver=0` 占位 + `pkgver()` 函数：`_pkgver_from_stamp || _pkgver_from_git || printf 0`。
- **AUR 的 `sha256sums` 比 `source` 多一项**：多出的一行 `SKIP` 让 makepkg 的校验数与源数不等，
  构建前即报错。按 `makepkg --printsrcinfo` 重新生成，工作树的 `.SRCINFO` 与生成结果逐字节相同
  （26 源 / 26 和）。

验证：`ninja -C build sunshine test_sunshine` 通过；`test_sunshine` 665 例 / 660 通过 / 5 跳过 /
0 断言失败；AUR 的 `bash -c 'source ./PKGBUILD; echo ${#source[@]} ${#sha256sums[@]}'` 输出
`26 26`（本地包 `arch-local` 不含 `source` 数组——它安装已构建的树——所以只校验 `pkgver()`）；
`python3 tools/audit-windows-parity.py` 确认落入 Windows 区域的改动行为 0。
两客户端的现场形态仍无法在本机构造，`owned_virtual_display_connector()` 的多实例分支由
`vdd_instances::find` 的既有单测（14 例）间接覆盖。

### 6.33 KWin 看不见强制点亮的连接器（虚拟屏独占连接 503 的根因）

手机客户端选"虚拟屏幕独占"连接时 `/launch` 一直 503，日志里的失败链是同一处：

```
00:59:43 Info  vdd: virtual display is live on card1-DP-2
00:59:44 Info  vdd: [kscreen-doctor output.DP-2.enable] exit=0 output: Output with name or uuid DP-2 not found.
00:59:44 Warn  vdd: could not switch physical output eDP-1 off: ... 不允许通过配置更改禁用所有输出
00:59:46 Error Cannot set display mode for unknown output: DP-2
00:59:48 Error Unable to find display or encoder during startup.        → 503
```

根因不在我们的 DRM 操作，而在"强制点亮"与合成器之间缺少一次事件：`apply_edid_and_enable()`
往连接器的 `status` 节点写 `on`，内核因此只发**连接器级** uevent；而 KWin 6.8
（`src/backends/drm/drm_backend.cpp:174`）用 `filterSubsystemDevType("drm", "drm_minor")`
建监听，`handleUdevEvent()`（`:190-191`）又丢弃一切 sysname 不是 `cardN` 主节点的设备。
于是连接器在 sysfs 里是 `connected`，KScreen 却从未见过它——该文件里
`Output with name or uuid DP-2 not found` 出现过 7 次，同日所有 `kscreen-doctor -o` 输出
（含强制点亮后连续三次轮询）都只有 `1 eDP-1`。

第二个缺陷让这个失败被掩盖：`connector_has_crtc()` 把 `connector->encoder_id` 当成
"合成器已接管"，而 nvidia 驱动的连接器在**断开**状态下仍可能留着上次的 encoder
（`/sys/class/drm/card1-DP-2/enabled` 至今读作 `enabled`，状态却是 `disconnected`）。
创建流程因此跳过了全部补救分支，还打出与事实相反的 `virtual display is live`，
把失败推迟到模式设置，最终表现为 503。

修法三条，都在 `src/display_device/vdd_utils.cpp`：

- 新增 `notify_compositor(card)`：往 `/sys/class/drm/<card>/uevent` 写 `change`
  （等同 `udevadm trigger --action=change`），让 KWin 走 `updateOutputs()`
  重读连接器列表；`apply_edid_and_enable()` 在 `status=on` 之后调用它，
  KScreen 可观测的会话在首次轮询落空后还会再补一次。
- 创建与"活模式切换"两条路径都改成以**合成器是否列出该 output**为唯一判据：
  KScreen 可观测却始终没列出时直接报
  `vdd: compositor never surfaced DP-2; refusing to create a virtual display it cannot use`
  并返回失败，不再用陈旧 CRTC 冒充成功；master-steal 回退只留给无法观测的合成器
  （niri 与 GNOME 会话由 `session_supports_kscreen()` 判为不可观测，行为不变）。
- `connector_has_crtc()` 先要求连接器 `status` 为 `connected`，再读 encoder，
  断开的连接器上残留的 encoder 不再算"已分配"。

验证：`ninja -C build sunshine` 与 `test_sunshine`（665 例 / 660 通过 / 5 跳过 / 0 断言失败）
保持原基线。合成器侧的效果无法在无头环境验证——本机没有第二个 DRM 会话可复现，
只能由用户在自己的 Plasma 会话里用手机重新连接确认；代码路径把"没被列出"变成
一条明确的错误日志，而不是拖到 503。

### 6.30 KWin 触屏对象的就绪等待（`kwin_input_device` 重试）

§6.29 的 `mapToWorkspace` 写入在真实会话里偶发
`could not configure event31: mapToWorkspace: No such object path`，然后整场没有触控：
KWin 只在 libinput 上报 `deviceAdded` 之后才在 D-Bus 上发布
`/org/kde/KWin/InputDevice/<event node>`，而我们在 inputtino 创建设备后立刻写入，
对象还不存在；`apply()` 当时会因失败返回、`sync_our_touch_devices()` 只打一行 debug，
设备就此被永久放弃。

修法（`src/platform/linux/kwin_input_device.cpp`）：

- 对象路径不再从内核节点猜测后盲写：`resolve_object_path()` 先试
  `<event node>`，再枚举 `/org/kde/KWin/InputDevice` 的子对象、用各自的 `sysName`
  属性匹配（`nodes_from_introspection()` 解析 `Introspect` 回复，纯函数、可测）。
- 引入 `map_state_e { applied, object_missing, refused }`：对象还没发布时
  `sync_our_touch_devices()` 在 2 s 预算内以 50 ms 步长重试（`kObjectWaitBudget` /
  `kObjectWaitStep`），一旦对象出现就写入；写被明确拒绝时不重试，避免打转。
- 预算耗尽仍无对象时升为 **warning**（原来是 debug 一行），失败不再无声。

验证：`tests/unit/test_kwin_input_device.cpp` 新增两例（正常 XML 解析出 `event30`、
畸形 XML 返回空），`KwinInputDevice*` 10 例 9 通过、1 跳过（`LiveAppliesToARealDevice`
需要真实串流会话）；整机 `test_sunshine` 基线不变。KWin 侧的效果仍需在 Plasma 会话里
用手机连接确认。

### 6.31 sparxie 平台层：Linux 上的取图与解码

`src/sparxie/platform.cpp` 的非 Windows 半区原来是 12 个空桩：
`host_http_get`/`host_http_post_json` 恒 `nullopt`、`host_decode_image`/`host_decode_webp`
恒空、`host_process_running` 恒 false、`host_raise_game_priority` 恒 0、
`host_list_roots` 只返回 `/`。结果是从 `host.cpp` 到 23 条 `src/confighttp/sparxie.cpp`
路由全都空转：官方封面、图标、Hero 图一律为空。

现在按 Windows 半区的语义实现（`WinHTTP` → libcurl、WIC → stb_image + libwebp）：

| 函数 | Linux 实现 | 与 Windows 对齐的边界 |
|---|---|---|
| `host_http_get` / `host_http_post_json` | libcurl，`https://` 前缀校验、UA `foundation-art/1`、自动解压、只认 200 | 32 MiB 响应上限、60 s 总超时、8 s 连接超时、`cancelled()` 在传输中可中断、POST 带 `Content-Type: application/json` |
| `host_decode_webp` | 系统 libwebp（`pkg-config libwebp`，`SUNSHINE_HAVE_LIBWEBP`） | `WebPGetInfo` 先查尺寸，`kMaxDecodedPixels = 40'000'000`，RGBA |
| `host_decode_image` | WebP 走 libwebp，其余走 `sparxie::decode_image()`（stb_image，已在 `art.cpp` 内） | 诊断串写明解码器与失败阶段 |
| `host_process_running` | 读 `/proc/<pid>/{comm,exe}`，比较镜像名 | `comm` 被内核截到 15 字符，长名按截断前缀匹配 |
| `host_raise_game_priority` | 轮询匹配进程，`setpriority(-5)`，首个命中后再看 20 s | 已经是更优先级的进程不动；返回真正提升的个数 |
| `host_list_roots` | 读 `/proc/self/mountinfo`，取 `/media`、`/run/media`、`/mnt` 下的挂载点 | 每个卷一条 `drive` 条目，`/` 永远第一条 |

CMake：`cmake/compile_definitions/linux.cmake` 用 `pkg_check_modules(LIBWEBP libwebp)`
追加 `PLATFORM_LIBRARIES` 并定义 `SUNSHINE_HAVE_LIBWEBP`（可选依赖：找不到时只是 WebP 图
解不出来，构建与其余取图链路不受影响）；`tests/sparxie/CMakeLists.txt` 的三个独立目标
补 `CURL::libcurl` 与 libwebp。

验证：新增 `tests/sparxie/test_host_platform_linux.cpp` 8 例（拒绝明文 HTTP、取消、
PNG 往返解码、解码失败诊断、残缺 WebP、自身进程识别、根卷列表）全过；
`tests/sparxie` 全套 251 例通过；整机 `test_sunshine` 与其余 101 个 ctest 套件基线不变。

### 6.38 P0/P1 收束：诚实声明、G22、帧节奏、HDR 判定、音频归属（2026-11-30）

按 `LINUX_PORT_GAPS.md` §十三 的分层清单，先把"谎报能力"和真 bug 收掉，再补体验差异。

| 项 | 改动 | 证据 |
|---|---|---|
| **G22** DV 首帧门控 | `encode_avcodec()` 在 `dolby_vision_.stage()` 之前加启动门控：`startup_pending()` 时 `prepare_frame()` 返回 hold 则丢弃该帧、返回 idr/timed_out 则强制 I 帧，首个 RPU 未注入时关闭 DV 并回退 base layer，与 nvenc/amf 一致 | `src/video.cpp`（`encode_avcodec` 内） |
| 系统负载 | 新 `src/platform/linux/system_load_linux.cpp`：`/proc/stat` 两采样求 CPU 占用、`/proc/meminfo` 求内存、NVML `dlopen`（缺驱动则 GPU 字段为空） | `src/system_load_stub.cpp` 转发；`tests/unit/test_system_load.cpp` |
| doctor | usbip 按 PATH 上 `usbip` + `vhci_hcd` 平台设备真探测；`audio_endpoints` 返回 `checked=false` 与理由（该单元不链 libpulse 客户端）；`vdd_driver_version`/`windows_build` 在 Linux 无对应概念 | `src/doctor/doctor_os.cpp`；`tests/unit/test_doctor.cpp` |
| 图像增强能力 | `/api/image-enhancement/config` 与 `/status` 增加 `supported`：Linux 无后端时 `false`，前端据此隐藏页面 | `src/image_enhancement/api.cpp`、`config.h` |
| Windows-only 配置 | `keep_sink_default`、`mat_live`、`usb_wired_streaming_enabled`、`wgc_disable_secure_desktop`、`pin_prompt` 启动时各警告一次 | `src/config.cpp` |
| 清点工具 | `tools/audit-windows-inventory.py` 比对两平台 cmake 源集，列出只在 Windows 编译的源 | 脚本 |
| 音频默认设备归属 | `restore_sink_if_assigned()` / `has_assigned_sink()` 按 PulseAudio 默认 sink 实现：只在仍拥有默认时还原，用户中途改选则保留，还原后释放所有权 | `src/platform/linux/audio.cpp` |
| 帧节奏 | 新 `src/platform/linux/frame_pacing.{h,cpp}`：组锚定首帧 `frame_timestamp`、绝对相位 `start+n*period`、错过槽位作废重锚；7 个捕获循环改用 `pacer_t` | `tests/unit/test_frame_pacing.cpp` 6 例 |
| HDR 判定 | 新 `src/platform/linux/drm_hdr_probe.{h,cpp}`：按输出名解析 DRM connector 读 `HDR_OUTPUT_METADATA`，kmsgrab 复用同一解析；`wlgrab`/`x11grab` 覆盖 `is_hdr()` | 四个 Linux 源文件 |

验证：CUDA ON / sm_86 全量构建通过；新增 `frame_pacing_unit_tests` 后 109 套件 108 通过，
`test_sunshine` 仍只有两个已知环境失败（缺 assets、无 `cap_sys_admin`）；`ctest -j` 下
`Logging/*` 偶发失败是共享日志伪冲突，单跑必过。仍未收束：P2 结构性缺口、pre_encode_filter、
mat_live、触屏键盘、DS5 原生键、barrelRoll（inputtino 无 twist 轴）、ICC（归合成器）。

### 6.39 P2 第一块：X11 窗口级采集（2026-11-30）

Windows 的 WGC 能按窗口建帧池；Linux 三个后端此前都只能整屏。X11 不需要 portal，因此先落地
这一半：`capture_target=window` + `window_title` 时，`x11_attr_t::init()` 调 `resolve_window()`
按标题找窗口（EWMH `_NET_CLIENT_LIST`，退化到 root 子窗口；`_NET_WM_NAME` 优先、`WM_NAME`
兜底），把窗口的 root 相对几何作为裁剪区，`snapshot()` 照旧抓 root 的该区域。窗口移动、缩放
或关闭时 `window_area_changed()` 返回 true，会话按既有 `capture_e::reinit` 重新解析；20×250ms
重试后找不到则回退整屏（与 `display_wgc.cpp` 的重试/回退一致）。标题打分在
`src/platform/linux/window_title_match.h`（精确 > 前缀 > 子串 > 全词），配
`tests/unit/test_window_title_match.cpp` 7 例。

`misc.cpp` 在 `capture_target=window` 且非 Wayland 会话时直接选 X11 后端（KMS/NvFBC 只能整屏）；
Wayland 会话由 `wlgrab` 打一条警告后仍抓整屏——单窗口在 Wayland 下只能走 ScreenCast portal，
仍是 §14.4 的 2–3 周工程，未开工。

验证：构建通过；`window_title_match_unit_tests` 7/7；`ctest` 110 套件 109 通过（同一组已知环境
失败）。窗口解析这一半已用无头 X 服务器实测：`tools/test-x11-window-capture.sh` 起 `Xvfb :99`、
用 `xmessage -geometry 300x200+120+80 -title "Probe Target"` 映射一个窗口，再跑
`tools/x11_lookup_probe.cpp`（链接 `src/platform/linux/x11_window_lookup.{h,cpp}`）——返回
`id=0x200020 geometry=300x200+121+81`（xmessage 自带 1px 边框）、`"probe"` 大小写不敏感命中、
不存在的标题返回 not found。该检查已注册为 ctest `x11_window_lookup_integration`（仅当机器有
Xvfb + xmessage 时注册，1.1 s）。**尚未验证**的是"真的把该窗口画面编进流"：
本沙箱没有带 cookie 的 X 会话，需要用户在自己的 X11 桌面上用 `capture_target=window` 跑一次；
Wayland 单窗口仍需 portal（❌，§14.4）。

### 6.48 Away Mode 在 Linux 上落地（2026-12-05）

Windows 的 Away Mode 是 `/sleep` 请求里 `sleep_mode = away` 的分支：`enter_away_mode()` 用
`SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_AWAYMODE_REQUIRED)` 让系统
"请求睡眠也不睡"、再 `SC_MONITORPOWER 2` 关屏，`/resume` 时清标志、`ES_DISPLAY_REQUIRED` 并模拟
一次鼠标移动唤醒显示。Linux 侧此前是**空实现**：`enter_away_mode()` 只打一行
"Away Mode is not yet implemented on Linux"，`exit_away_mode()` 与 `is_away_mode_active()` 全是
no-op/false，于是 `/sleep` 照样回 200（`enter` 返回 void，`sleep()` 只看 `system_sleep` 的返回值），
客户端以为主机进入 Away Mode，实际桌面亮着、系统还会按 idle 超时挂起。

新 `src/platform/linux/away_mode.{h,cpp}` 把语义补齐：

- **系统保持唤醒**：`org.freedesktop.login1.Manager.Inhibit("idle", "sunshine", …, "block")`，
  返回的 fd 用 `dup()` 留一份并持有到 `exit()`（sd-bus 会关掉它交出的那份）。这台机器实测
  `busctl call … Inhibit ssss idle sunshine … block` 返回 `h 5`，即 logind 接受无 polkit 交互的
  idle 抑制。
- **关屏**：`display_power_command(on, wayland)` 给出 `kscreen-doctor --dpms off/on`（KDE
  Wayland 才有；本机 `kscreen-doctor --help` 确认 `--dpms off|on` 存在，且注明 wayland only）。
  X11 需要 `xset dpms force off`，但本机无 `xset`（xrandr 关不掉输出），niri 也没有等价工具——
  这两种会话只做唤醒抑制并打 warning，`/sleep` 的响应仍是 200，日志说明实际做到了哪一半。
- `misc.cpp` 的 `enter_away_mode()/exit_away_mode()/is_away_mode_active()` 改为调用它，
  `nvhttp.cpp:866` 的"收到 resume 就退出 Away Mode"与 `:1110` 的 sleep 分支无需改动。

**验证**：`AwayModePowerCommand` 两例单测（Wayland 给出 `kscreen-doctor --dpms off/on`、X11 返回
nullopt）在 `test_sunshine` 里通过；logind 调用在真机上用 busctl 验证过返回值。**未验证**的是
真实"关屏→客户端重连→`/resume` 点亮"的完整回路，需要用户在自己的 KDE Wayland 会话里跑一次
（`/sleep` 用 away 模式）。

### 6.49 睡眠/休眠改走 run_logged，并先退出 Away Mode（2026-12-05）

`system_sleep()` / `system_hibernate()` 原来直接 `std::system("systemctl suspend")`。两个问题：
`std::system` 走 `/bin/sh`，子进程会继承我们的监听 socket（AGENTS 里 `popen` 那条坑的同类），
而且没有超时——logind 卡住时调用线程就永远挂着，端口还被占着。Windows 侧还有一个语义差异：
它在 `SetSuspendState` 之前先 `exit_away_mode()`，否则 Away Mode 的 `ES_AWAYMODE_REQUIRED` 会把
这次挂起拦住。

现在两个函数共用 `systemd_sleep_verb(verb)`：先 `exit_away_mode()`（若 active），再用
`display_device::vdd_utils::run_logged("systemctl <verb>", 30s)`——fork/exec、关闭全部 fd、
超时 SIGKILL，失败时把退出码和输出写进日志，`/sleep` 因此能正确回 500 而不是假装成功。

**未验证**：真正挂起/休眠没有在开发机执行（会打断会话），只验证了编译与失败路径的日志格式；
真实调用得由用户在需要时触发。

### 6.50 上游同步 `132befce..8ed90a9f`（51 提交，已合并）

2026-12-05 合并（merge commit 见 `git log --merges -1`），tag `v0.9.31-linux-upstream-sync`。
区间 151 文件 +10320/−694，三个子模块 pin：`moonlight-common-c` → `0bebe7a1`、`pyrowave` → `b4b0446f`、
面板子模块 → `5d232f13`（面板只进 Windows 安装包，未重跑 `npm ci`）。

**这是上游第一次改动 `src/platform/linux/`**：`misc.cpp` 的 UDP 发送路径（#1590 未绑定源地址时
`PKTINFO` 的 CMSG 位置算错、GSO 分支；#1565 的 `submitted_prefix` 反馈）、`kmsgrab.cpp`/`wlgrab.cpp`
各一行签名跟进——都是 Linux 侧的实质修复，自动继承。

冲突共 4 个文件，逐个的判据：

- `src/nvhttp.cpp`：上游把 `FoundationPhysicalScreenModes` 与 `VddCapabilityVersion` 一起放进
  `#ifdef _WIN32`，非 Windows 版本号报 0。本分支的 Linux VDD（sunshineVD helper）是真实实现的，
  所以保留"Linux 也报真实能力号"，只把 `FoundationPhysicalScreenModes` 留在 Windows 分支——否则
  Linux 会向客户端广告一个接受了却什么都不做的模式。
- `src/display_device/session.cpp`（4 处）：上游的隐私基线保护（`pending_restore_ && load_privacy_baseline()`
  时跳过销毁）与本分支的"按 identifier 销毁自己那块 VDD"合并；拓扑快照的 `pre_saved_initial_topology`
  + `pre_saved_topology_is_pre_vdd` 跟踪保留（上游直接在 `pending_vdd_` 上用），延迟回调同时捕获
  `vdd_owner`、`pre_saved_initial_topology` 与上游新增的 `initial_topology`。
- `src/display_device/session.h`：`<string_view>` / `<boost/atomic.hpp>` 与本分支一致，并接上上游新增的
  `privacy_session.h`。
- `.gitignore`：两边条目都保留（makepkg 产物 + `docs/architecture/`）。

**新出现的 Windows 专属能力与 Linux 的处置**（已加运行期告警，见下）：

- 隐私屏（#1580）：`physicalScreenMode=off|artwork` + `vdd_privacy_screen`。上游在
  `read_physical_screen_mode()` 里对非 Windows 把请求降级成 400
  `Unsupported or ambiguous physicalScreenMode`，是诚实的；但**配置项本身**在 Linux 会被读取并忽略，
  所以补了 `warn_unsupported_platform_options()` 里的两条告警（`vdd_privacy_screen`、`vdd_privacy_image`）。
  用我们现有的 display 后端实现"关掉实体屏"技术上可行，但要实机会话验证、且崩溃后可能留下黑屏，
  按风险留作独立项（GAPS §十四）。
- remote-connect（#1608/#1614/#1618，EasyTier 直连）：整个 `src/remote_connect/` 进共享宿主源，Linux
  能编译、路由在、POSIX 撤权是持久化实现；但 `runtime_t::start()` 在非 Windows 直接返回
  `installation_required_error`（捆绑的 EasyTier core 只有 Windows 包），`remote_connect_enabled`
  默认也取 `bundled_runtime_available`（Linux 为 false）。属"接口在、平台后端无、失败明确"，
  另在启动时对显式打开该选项的配置加一条告警。
- 其余（安装器/NSIS、面板、启动画面、Windows 会话通知、PyroWave 子模块）都是 Windows 侧，
  Linux 不参与。

**验证**：`ninja sunshine` 无 error；全量 ctest **119 套件 / 118 通过**，唯一失败仍是 `test_sunshine`
里的两个已知环境项（`NvhttpApps` 缺 `/usr/share/sunshine/assets`、`EncoderVariants` SetUpTestSuite 需
`cap_sys_admin`）；单独跑 `test_sunshine --gtest_filter=-NvhttpApps.*:EncoderVariants/*` 是
1677 passed。`audit-windows-parity.py` / `audit-windows-inventory.py` 见 §6.50 末尾的数据。

## 七、功能可用性矩阵

> 2026-11-30 复核后重写。口径：✅ 只收"Linux 端到端有实现"；Windows 有而 Linux 收窄或代价高的进
> ⚠️；整条栈缺失的进 ❌。逐条证据、代码行号与判定见 `LINUX_PORT_GAPS.md` §三 与 §十三——本表是
> 那份清单的速查版。

### ✅ 完整可用

| 功能 | 说明 |
|---|---|
| 核心串流 / Moonlight 配对 / WebUI | 上游成熟代码，全平台 |
| 捕获：KMS / Wayland(wlr) / X11 | KMS 与 Wayland 抓整屏；X11 另有 `capture_target=window` 按标题裁剪单窗口（§6.39），Wayland 单窗口仍需 portal（❌）。合成器限制见 §五第 4 条 |
| 编码：NVENC / VAAPI / Vulkan / 软件 | Linux 注册四个编码器；NVENC 走 FFmpeg avcodec + CUDA hwdevice；YUV 4:4:4 已解禁（§6.10） |
| 输入注入 + 手柄振动 | inputtino（libevdev/uinput），含 rumble 回放 |
| 触摸 / 多点触控 + 笔 | 每客户端独立触摸屏与笔设备；语义按 Windows 对齐（§6.28），KWin 输出归属见 §6.29 |
| 触觉反馈（haptics 协议层） | DS5 PCM 分析 → IR v2 回发客户端、legacy rumble 合成；"主机直连 DualSense 播放/耳机"是 Windows 专属 |
| 文件夹共享 file_mapping | HTTP/WS/RPC/token 跨平台；资源管理器右键入口是 Windows 专属 |
| Webhook / client_fingerprint / launch_session_manager / ABR | 纯逻辑层；ABR 前台检测四生产者：KWin D-Bus、wlr-foreign-toplevel、niri IPC、X11 `_NET_ACTIVE_WINDOW`（§6.13） |
| 虚拟显示器 | 原生 EDID 后端 + 全组合模式表 + prep 模式 + 独占还原 + 残留 adopt（§6.1） |
| 虚拟显示器 per-client 隔离 | 客户端身份进 EDID 串号，实例表切换不销毁重建（§6.22 + §6.23） |
| 物理显示器 display_device | 五后端：kscreen / niri / Mutter / wlroots(wlr-randr) / RandR；分辨率 + 拓扑 + 持久化还原；HDR 只 kscreen 与 Mutter（§6.2/6.16/6.18/6.21/6.26/6.27） |
| 复制拓扑（镜像） | Mutter 写同一 logical monitor（§6.18），KScreen 用 `output.<name>.mirror.<source>`（§6.19），回读经 `replication_source` 聚合 |
| 剪贴板主机同步（文本 + 图片） | KDE：klipper sd-bus + ext-data-control；niri/sway/Hyprland 文本走 ext-data-control；共用帧/回声/blob 回退（§6.4、§6.14） |
| 远程麦克风写主机 | 虚拟 null-sink + 背压队列 + 默认录音设备切换 + 状态上报（§6.5） |
| HDR 静态元数据（MDCV/CLL） | kmsgrab 读 DRM blob → avcodec side data |
| HDR10+ / DV P8.1 / HDR Vivid（动态） | avcodec 路径全通（§6.3），分析器逐像素 maxRGB（§6.20）；DV 首帧 RPU 启动门控已覆盖 avcodec 会话（G22 修复） |
| 增强托盘 | 打开 UI/语言/项目链接/重启/退出 + 通知 + VDD 子菜单（§6.9） |
| nvhttp 扩展 API | dynamic_params / network_probe / sessions / abr_api / ai_api / pairing |
| perf_recorder / input_activity / video_probe / cursor_channel | 跨平台；cursor_channel 因无光标生产者干净禁用 |
| 音频增强：Opus DRED / 持续音频 / 7.1.4 12 声道 | DRED 是 libopus≥1.5 编译期特性检测；12ch 有 Linux null-sink 实现 |
| AI API Key 凭据 | Secret Service（libsecret），无 keyring 时降级为 `SUNSHINE_LLM_API_KEY`（§6.11） |
| DSU 运动广播 | 共享协议 + inputtino motion 转发，Cemu/Ryujinx 可用（§6.17） |
| `/api/runtime/system` 负载 | `/proc/stat` + `/proc/meminfo` + NVML（dlopen），无 NVIDIA 驱动时 GPU 字段为空 |

### ⚠️ 降级可用（编译运行正常，功能面收窄）

| 功能 | Linux 状态 |
|---|---|
| HDR 采集 | `is_hdr()` 现在覆盖 KMS、wlr Wayland（按输出名解析 DRM connector）与 X11（显式输出名；"默认整屏"由 `x11_output_lookup` 取 root 原点所在 CRTC 的输出名，2026-11-30）；仍缺的是 **X11 侧 HDR 开关**（`display_device.cpp:1819-1836` 拒绝并只警告一次） |
| HLG 编码与 DV P8.4 | 内核 UAPI 不接受 HLG EOTF（`kmsgrab.cpp:951-952`），属内核限制；P8.1 覆盖主流 |
| 预编码滤镜 / 图像增强 | 共享策略层在（`src/video.cpp:4531-4544`），但 Linux 无 `supports_pre_encode_filter()` override：串流时剥离并 warning；`/api/image-enhancement/*` 现返回 `supported=false` 的诚实应答 |
| DS5 体感上报率 | 100 Hz（Windows 250 Hz，`src/ds5/src/ds5/tuning_runtime.h:39-46`） |
| 触控笔 barrelRoll | 共享层已有字段；inputtino 的 `PenTablet::place_tool` 没有 twist 轴，需自建 uinput 轴或上游补 API |
| PyroWave 编码 | 共享脚手架编译进 Linux 但不协商：广告与派发段是 `#ifdef _WIN32`（`src/rtsp.cpp:1374`、`src/video.cpp:3215-3224`），客户端选它 ANNOUNCE 415 |
| doctor | usbip 已按 PATH/vhci_hcd 真探测；audio_endpoints 返回 `checked=false` + 理由（不链 PulseAudio 客户端）；vdd_driver_version / windows_build 在 Linux 无对应概念 |
| 崩溃转储 | 信号 + `/proc/self/maps`（`src/telemetry/crash_posix.cpp`），无 minidump/WER |
| 远程 USB（USB/IP 主机） | 后端可用（§6.15）；vhci `attach` 仅 root 可写，端到端需 root 或 sudoers 包装 |
| frame_contract（帧管线契约） | 策略层跨平台（`src/platform/frame_contract.cpp`），只有 Windows 采集端消费 |

### ❌ Windows 专属 / 不可移植

| 功能 | 原因 |
|---|---|
| 窗口级采集（WGC） | `src/platform/windows/display_wgc.cpp` 无 Linux 对应；KMS/XShm/wlr 只能整屏，Wayland 下也无嵌入式单窗口协议 |
| VDD 驱动直供 / 密封通道 | Windows 驱动 `display_vdd.cpp:494`；Linux 的 VDD 只是 DRM connector，采画面仍走 kmsgrab |
| RTX HDR / TrueHDR / DLSS NR | 需要 Windows 驱动的后处理管线，未编译进 Linux |
| NVENC SDK 13 直连 / AMF QVBR / 多硬件实例 | `src/nvenc/`、`src/amf/` 仅进 Windows 构建；Linux NVENC 走 FFmpeg |
| DS5 原生 HID 客户端 + 耳机/麦克风 | `windows.cmake` 的 `ds5_native_client`/`ds5_pad_audio`；Linux 只有 uhid 手柄 |
| 虚拟麦克风 UAC1 / 虚拟 USB 设备 | 唯一 transport 是 `usbip_device_transport.h`（Windows）；Linux 编了无传输层的 UAC1 |
| Dolby MAT 实况 | `mat_capture.cmake` 对非 Windows 直接 return；`mat_live` 配置照常解析但不生效 |
| 触摸键盘自动唤起 | 无 Linux 实现文件，配置项保留但不隐藏 |
| nvprefs | 无 Linux 实现，`/api/config` 无 `nvidia_vsync` 节点 |
| 虚拟鼠标 UMDF | `src/platform/windows/virtual_mouse.h`；Linux inputtino 内为空实现 |
| GUI Panel / Agent、launch splash 绘制、text_context 观察者 | 逻辑与路由在，渲染者/观察者在 Linux 不存在（`gui_alive()` 恒假） |
| 崩溃 minidump / WER | 只有信号处理 |
| 服务包装器 / UAC / GFE 集成 | Windows 安装与权限模型专属 |
| Zako Direct 零拷贝借帧 | D3D11 共享纹理；KMS 直读 DRM plane 已覆盖功能面 |
| 虚拟扬声器位深匹配 | Windows PolicyConfig COM；Linux 固定 `PA_SAMPLE_FLOAT32`（质量无损） |
| 颜色 profile / ICC 持久化 | 颜色管理归合成器（KWin 系统设置、niri 无对应接口），`display_device` 五后端都没有设置入口 |

不可移植项的完整原因与 Linux 对应物见 `LINUX_PORT_GAPS.md` §三。

---

## 八、编码器与本机 GPU（RTX 3050 Mobile, Ampere sm_86）

- **首选 `nvenc`**（h264_nvenc / hevc_nvenc / av1_nvenc，经 FFmpeg）——不需要 `cuda` 包。
- **YUV 4:4:4 已解禁**：客户端开 4:4:4 后 h264 444=8-bit、hevc 444=10-bit HDR；Ampere 上
  h264/hevc 444 可用，AV1 444 需 Ada（探测自动拒绝）。
- **CUDA 默认 ON**：CUDA 加 NVFBC 路径并移除 NVENC 的 GPU→RAM→GPU 往返；普通 KMS/Wayland/X11
  路径仍在编译内。cuda 13.5 / sm_86 编译、链接、单测均已验证（`2026.1130.101333.d76c7e37`，
  `ldd` 无 `libcuda`，运行时 dlopen 驱动）。NVFBC 的实际抓屏要在串流会话里才验证得到，本会话
  只做到构建 + `ctest`；日志里 `Attempting to use NVENC without CUDA support. Reverting back to
  GPU -> RAM -> GPU` 应消失。
- **`vulkan`** 编码器是该分支跨平台新增项，可作实验选项；**`vaapi`** 在 NVIDIA 上不适用。

**HDR 全链路边界**：**可用** = PQ 静态元数据透传、HDR10+、DV P8.1、HDR Vivid（均见 §6.3）；
**不可用** = HLG（kmsgrab 不支持 HLG EOTF 输入）、DV P8.4（需 HLG 基层）。

### 6.34 2026-11-11 上游同步（`0219abe2..6d41627e`，25 个提交）

同步点 `6d41627e`（认证 UDP endpoint refresh #1227），252 文件 / +18947 −2168。冲突 5 处，全部
以"取上游语义 + 保留本分支的平台中立性"为原则解决，细节见 `LINUX_PORT_GAPS.md` §八：

- `vdd_utils.cpp` 的 `get_client_physical_size()`：删上游在 Windows 半边内联的表，把 `"huge"`
  与新的 `"large"` 数值并入共享的 `client_physical_size_for_class()`。
- `session.{h,cpp}`：上游独立解决了"友好名无法确立归属"，引入
  `current_vdd_identifier`/`current_vdd_device_id`；本分支早先的 `current_vdd_owner_id` 让位，
  共享↔独占重建由上游 `identity_changed` 接管。
- `confighttp/diagnostics.cpp` 并集注册 `/api/mat/status` 与本分支去门控的 `/api/vdd/status`；
  `main.cpp` 的 MAT 头留在 Windows 块内。
- `tests/unit/test_config_runtime.cpp` 补 Linux 桩（上游只给了 Windows 半边）。

**工具链适配（本机 OpenSSL 于 2026-10-24 升到 4.1.0）**——`src/crypto.cpp` 三处：

| 破坏点 | 适配 |
| --- | --- |
| `ASN1_BIT_STRING` 变不完整类型 | `signature()` 改用 `ASN1_STRING_get0_data/_length` |
| `X509_get_subject_name()` 返回 const | 自建 `X509_NAME` 再 `X509_set_subject_name/issuer_name` |
| CN 回退被移除 | `gen_creds()` 在 CN 形如主机名时补 `subjectAltName: DNS:<cn>` |

第三项同时解释了为什么 `BeastHttp.ClientVerifiesTlsHostnameAndUsesExplicitTrustAnchors` 与
`…CaClientCertificatePolicyAndServerHostnameVerificationWorkTogether` 在升级后转红：证书只有 CN，
`openssl verify -verify_hostname localhost` 直接报 `error 62 … hostname mismatch`（只比链则 OK）。
SAN 必须构造成 GeneralNames 序列——用 `X509_EXTENSION_create_by_NID(..., IA5STRING)` 会产出
`ossl_x509v3_cache_extensions:invalid certificate` 的畸形证书。

另：上游新测试 `vdd_mode_list_unit_tests` 链接 `Boost::optional`，Arch 的 Boost CONFIG 包未请求该
组件时不导出 target，`cmake/dependencies/Boost_Sunshine.cmake` 补了与本分支给 `Boost::format`
的同形 imported-target 兜底。子模块随之推进：`moonlight-common-c` `a7895e84`（endpoint refresh）、
AMF `57ee0cfb`、`moonlight-audio-haptics` `c4f1b8c4`。

验证：`ninja -C build` 通过；`test_sunshine` **675 例 / 670 通过 / 5 跳过 / 0 断言失败**；
`ctest` **31 个套件、30 通过**（唯一红仍是 `EncoderTest` 的 `SetUpTestSuite`，缺 `cap_sys_admin`）；
`beast_http_unit_tests` 23/23；`python3 tools/audit-windows-parity.py 04b9b161..HEAD` 落入 Windows
区域 0 行、Linux-only 源泄漏 0。

本次同步给 Linux 带来两个**平台能力缺失**（不是回归，行为是优雅降级）：
DS5 音频触觉没有投递端（inputtino `PS5Joypad` 无 actuator PCM 接口，`gamepad_is_ds5()` 恒 false）、
Dolby MAT 实况采集 `prepare_live()` 在非 Windows 直接返回空——见 `LINUX_PORT_GAPS.md` §5.6/§5.7。

### 6.35 探测冷却把"没采到证据"当成"合成器拒绝"（6.33 闸门的自伤）

§6.33 给虚拟屏创建的判据是"合成器必须列出该 output，否则拒绝建屏"。这条判据本身是对的，
但它把**查询失败**与**查询结果为空**当成了同一件事，于是自己把自己憋死：

- `kscreen_backend.h` 的 `kProbeTimeout = 1500ms`，正常 `kscreen-doctor -o` 只要 **23ms**；但
  `notify_compositor()` 刚写完 `/sys/class/drm/<card>/uevent`，KWin 正在重枚举 DRM 资源，
  这一次查询会卡过 1.5s。
- 超时后 `note_unavailable()` 武装 `kRetryCooldown = 20s`（`kscreen_backend.cpp`），而
  `kscreen_sees_connector()` 开头就查 `probe_allowed()` —— 冷却期内**一次都不探，直接返回 false**。
- 于是 `wait_for_compositor_output()` 的整段预算（2s + 2.5s）是在"瞎子等"，结论必然是
  `compositor never surfaced DP-2` → `/launch` 失败，客户端只看到一句"启动串流失败"。
  实测现场：`11:46:24.300` 一次超时把冷却武装到 `11:46:44.3`，第二次尝试
  `11:46:37→42.6` 全程落在冷却里；而 KScreen 在 6.5–14s 之后确实列出了这块假屏。

修复（本轮）：

| 问题 | 处理 |
| --- | --- |
| 查询失败 = 没有证据 | 探测改成三态 `compositor_probe_e { seen, absent, unavailable }` |
| 冷却期盲等 | `probe_allowed(ignore_cooldown)`；创建路径永远不被自己武装的冷却挡住 |
| 只在两段预算间补一次 uevent | `wait_for_compositor_output()` 内部每 2.5s 重发 `notify_compositor()` |
| 预算太短 | 创建路径改为单段 `kCompositorSurfaceBudget = 15s`（`kCompositorProbeInterval = 400ms`） |
| 拒绝条件过宽 | 新增纯函数 `vdd_utils::compositor_verdict(observable, seen, probed)`：只有"答了但没列出"才 `refuse`；"从没答上"降级为 `unverified`，让采集路径去判 |
| 失败留下残局 | `prepare_vdd` 失败分支在 `restore_state_impl()` 之后用本次真正保存的 `pre_saved_initial_topology` 把拓扑放回去（`pre_saved_topology_is_pre_vdd` 只认本次快照，避免把"含 VDD 的旧拓扑"装回来） |

顺带修掉 `tests/unit/test_file_mapping_ws_network.cpp` 在 OpenSSL 4 下的编译失败
（`X509_get_subject_name()` 返回 const，`X509_NAME_add_entry_by_txt()` 要非 const → 自建 `X509_NAME`），
这个文件此前因为 `.o` 陈旧一直没有被重新编译，所以 §6.34 那轮没暴露。

验证：`ninja -C build` 通过；`test_sunshine` **680 例 / 672 通过 / 8 跳过 / 0 断言失败**
（新增 `tests/unit/test_vdd_compositor_verdict.cpp` 5 例）；`ctest` 31 套件 30 通过。
真实合成器侧的恢复时序无法在无头环境复现，需要用户在 Plasma 会话里重连确认。

**残留（2026-11-19 现场复核）**：三态探测已经解决"拒绝建屏"，但**单次探测超时值仍偏小**。
同一次成功启动的日志里仍有两次超时，只是现在只记警告、继续等：

```
13:01:13.869 Warning: vdd: [kscreen-doctor -o] timed out after 1500ms; killing
13:01:15.777 Warning: vdd: [kscreen-doctor -o] timed out after 1500ms; killing
13:01:16.468 … 列出 DP-2 …            ← 第三次探测才拿到答案
13:01:17.487 Launch timing: display and encoder setup 5194 ms
```

`kscreen_backend.h` 的 `kProbeTimeout` 仍是 **1.5s**（正常查询只要 23ms，但 KWin 在处理 uevent
引发的重枚举时确实会卡到秒级）。因为 `kCompositorProbeInterval = 400ms` 会一直重试，功能上不再
出错，代价是每次多等 ~4s 才建屏。若要压缩这段时间，把 `kProbeTimeout` 提到 3–5s 即可
（探测本身有 15s 总预算兜底，放宽单次超时不会让失败路径变慢）。

---

### 6.36 2026-11-19 上游同步（`6d41627e..d4508310`，76 个提交）

规模 **76 提交 / 1617 文件 / +231375 −43620**，三个子模块前进（control-panel `6867f53f`、
build-deps `1b6a3546`、moonlight-common-c `61dcbc33`），合并提交 `94a370bb`。

**14 个冲突的解法**（细节在 commit body，这里只留会被人反复问到的几条）：

| 文件 | 取法 | 理由 |
| --- | --- | --- |
| `src/crypto.cpp` | 整体取上游 | 上游 `260f07a6` 自己做了 OpenSSL 4 适配（`is_dns_host_name()` :554、`X509V3_EXT_conf_nid()` 造 SAN），§6.34 里我们手写的那套构造（`sk_GENERAL_NAME_new_null()` + `X509V3_EXT_i2d()`）退场 |
| `tests/unit/test_config_runtime.cpp` | 取上游 257 行无桩版 | 上游 #1258 之后该套件直接链真实 host 库，我们 118 行 Linux 桩不再需要 |
| `src/confighttp/diagnostics.cpp` | 并集 | 只把上游 `/api/usbip-root/{status,repair}` 与 usbip helper 关进 `#ifdef _WIN32`；`getVddStatus()` 与 `/api/vdd/status` 保持跨平台（6.33 的判据仍要能被 Linux 调用） |
| `src/display_device/session.cpp` | 两处取 HEAD | `wait_for_mode_publication(vdd_device_id, requested_mode, client_identifier)` 三参版是我方 6.33 的会话模式判定依据，上游仍是 `config.device_id` 两参 |
| `src/display_device/vdd_utils.cpp` | 补 Windows 半边定义 | `vdd_utils.h:302` 只声明三参（带默认值）、`session.cpp` 是共享代码 → Windows 半边的定义改成三参 `wait_for_mode_publication(device_id, requested_mode, std::string_view /*client_identifier*/)`，否则 `build_win` 链接期 undefined |
| `src/remote_usb/remote_usb_host_controller.h`、`src/main.cpp`、`cmake/dependencies/Boost_Sunshine.cmake` | 并集 | `linux_vhci_ready_` + `sweep_mutex_`；`clipboard_host::start()` + 上游 telemetry/lifetime 钩子；我们的 format/optional 兜底 + 上游 clang libiconv 过滤 |

**Linux 从零构建的三条新前置条件**（已写进 `AGENTS.md`，`LINUX_PORT_GAPS.md` §9.1 有完整证据）：

1. web UI 需要一个 sibling 的 `../ds5-ui-m3e`（`AlkaidLab/foundation-ui` @ `scripts/ci/foundation-ui.sha`
   `b7a03fd3`，`npm ci`），否则 `web-ui.stamp` 缺依赖。
2. `Boost::random` 也是 header-only 依赖 → `cmake/dependencies/Boost_Sunshine.cmake` 的兜底从
   format/optional 扩成 `foreach(_boost_header_only format optional random)`。
3. `third-party/build-deps` 只能稀疏部分克隆（`--depth=1 --filter=blob:none` + `sparseCheckout`
   只留 `dist/Linux-x86_64/`），完整 fetch 每次都被 TLS 重置。

**三处 Linux-only 测试/链接修复**（Windows 分支字节不变，`tools/audit-windows-parity.py` 复查
0 行落入 Windows 区域、29 个 Linux-only 源 0 unlisted/0 leak）：

1. `tests/CMakeLists.txt` 非 WIN32 分支 `REMOVE_ITEM test_ds5_button_map.cpp`——ds5 core 是仓库内
   vendored（`third-party/alkaidlab-ds5-core`），但 test_sunshine 只在 `if (WIN32)` 里链接
   `alkaidlab_ds5_core`；该文件有独立 target。
2. 同上 `REMOVE_ITEM test_ds5_tuning.cpp`——16 个 `Ds5Tuning*` 用例报
   `none of the submitted keys are implemented by the running path`，根因是
   `src/ds5/tuning_runtime.h:171 native_path_compiled()` 在 Linux 返回 false（上游设计），而
   `DS5_TUNING_TEST_NATIVE_PATH` 只在 `ds5_tuning_unit_tests`（`tests/CMakeLists.txt:359`）里定义。
3. `tests/unit/config_runtime_stubs.cpp` 的 `#else` 补 `VDD_NAME`/`ZAKO_NAME`/`ZAKO_DEVICE_ID` 与空的
   `enum_available_devices_checked()`；`tests/unit/pairing_pending_platform_stubs.cpp` 的
   `#ifndef _WIN32` 补 `system_tray::update_tray_require_pin(std::string)`（调用点在
   `src/nvhttp/pairing_pending.cpp:208`，实现只在 `src/tray/system_tray.cpp:1695`）。

**DS5 重判**：上游 `e9c4d4b9 refactor(ds5)!` 删掉 .NET sidecar，改为共享 `src/ds5/*` +
Windows 原生 USB/IP 客户端；`src/haptics/authored_ir.cpp` 进 host 源 → Linux 有了 authored-IR
分析侧，投递端仍缺（`gamepad_is_ds5()` 恒 false），`native_path_compiled()` 让 native 键在 Linux
显示 UNAVAILABLE。详见 `LINUX_PORT_GAPS.md` §5.6 的 2026-11-19 复核。

**验证**：构建 `Sunshine version: 2026.1119.115957.94a370bb.杂鱼`；`ctest` 82 套件 81 通过；
`test_sunshine` 1174 用例 / 1167 通过 / 6 跳过 / 1 失败（`NvhttpApps.*` 缺
`/usr/share/sunshine/box.png`）+ `EncoderVariants/EncoderTest: SetUpTestSuite`（缺 `cap_sys_admin`）。

### 6.37 2026-11-29 上游同步（`9e5dcb8f..ceef0a27`，80 个提交）

规模 **80 提交 / 468 文件 / +35157 −16708**，control-panel 子模块 `7f4f6976 → dadbe0f3`，
foundation-ui 固定 sha `3eac607c → c0cfbeb2`，合并提交 `4993c5d1`（tag `v0.9.6-linux-upstream-sync`）。
`src/platform/linux/` 仍然零上游改动——本区间没有一条提交碰 Linux 后端。

**先修历史，再合并。** 上次同步 `011a8ee8` 是单父 squash 合并，`9e5dcb8f` 不是 HEAD 的祖先，
`git merge-base HEAD origin/master` 还停在 `d4508310`，直接 merge 会拿 76 个提交的旧基线去比，
产生 **56 个冲突**（绝大多数是 add/add 假冲突）。做法：`git commit-tree HEAD^{tree} -p HEAD -p
9e5dcb8f` 造一个树不变的合并提交 `65111599`，把真实同步点写进历史；之后 `--no-commit` 干跑只剩
**2 处真冲突**。合并前备份分支 `backup/pre-sync-20261129`。

**2 处冲突的解法**：

| 文件 | 取法 | 理由 |
| --- | --- | --- |
| `src/display_device/vdd_capability.cpp` | 上游 `query_state()`/`query_detail()` 结构 + 保留 `#ifdef __linux__` 分支 | Linux 把 VDD 助手映射到同一份 status 面：无条件 include `vdd_utils.h`，直接取 `vdd_utils::get_vdd_status()`（`src/display_device/vdd_utils.cpp:143`）填 `detail.control_available/state`，`driver_unreachable` 时 `detail.unreachable = classify_unreachable(running, problem_code_valid, problem_code)` |
| `src_assets/common/sunshine-control-panel` | `dadbe0f3`（v2026.1128.123806） | 上游安装器资产；只有 `cmake/targets/windows.cmake:24` 会 add_subdirectory 它，Linux 构建不引用 |

**1 处编译硬断点**：共享 `src/platform/common.h:24` 引 `boost/process/v1.hpp`，上游新增的
`poster_unit_tests`（`src/nvhttp/poster.cpp` → `platform/common.h`）在 Linux 上没链接
`Boost::process`，三个目标文件一起报 `fatal error: boost/process/v1.hpp：没有那个文件或目录`。
`tests/CMakeLists.txt:316` 补 `Boost::process Boost::system`（Windows 侧本来就系统级可寻，
链接这两项是无害的并集）。

**构建前提的两处变化**：

1. foundation-ui 钉到 `c0cfbeb2`（`package.json` 新增 `./registry`、`./brand-assets`、
   `./device-icons`、`./help-tiles` 四个 exports 与两个 build script），**必须重新 `npm ci`**。
   `.cache/foundation-ui` 的 origin 指向只读 sibling，没有该 commit 时直接从
   `https://github.com/AlkaidLab/foundation-ui.git` 按 sha 取。
2. **合并验证期 CUDA 工具链一度缺席**（`/opt/cuda` 消失、`nvcc` 不在 PATH、pacman 无 cuda 包），
   原 `build/` 缓存的 `CMAKE_CUDA_COMPILER` 失效，配置期即失败。于是先以
   `-DSUNSHINE_ENABLE_CUDA=OFF` 就地重配（旧 cache 备份在 `/tmp/CMakeCache.build.cuda.bak`）
   把合并验证做完；随后工具链装回（cuda 13.5，`/opt/cuda`），再用
   `-DSUNSHINE_ENABLE_CUDA=ON -DCMAKE_CUDA_ARCHITECTURES=86` 重编，二进制
   `2026.1130.101333.d76c7e37`，`ctest` 结果与 OFF 版完全一致（见下）。
   注意 OFF 版会把 **NVFBC 抓屏与 NVENC 的 GPU→RAM→GPU 直连**排除在外，普通
   NVENC/VAAPI/KMS 路径照旧——所以正式包仍按 AGENTS.md 的 CUDA 配方构建。
   另：新建 build 目录会重新 FetchContent 下载 Boost（824 MB），复用已有 `build/_deps`
   是唯一省时的办法；从 OFF 切回 ON 只是增量重编。

**Linux 侧顺带继承、无需改动**：`#1434` 的默认 sink 运行时切换走 `src/audio_sink_switch.h`
模板，Linux 的 `server_t::set_sink` 已存在，`has_assigned_sink()` 默认 false 走平路径；
`#1416` 的 `src/streaming/display_recovery.h` 是平台无关模板；`#1484` 把海报缓存挪到
`platf::appdata()/covers/cache/poster`，Linux 上即 `~/.config/sunshine/covers/cache/poster`。
**Windows-only 新功能**记进 `LINUX_PORT_GAPS.md` §12.4（host 生成的封面渲染器 `generated_cover`、
`pin_prompt`、USB wired streaming、安装器与 WebUI 主体）。

**验证**：`Sunshine version: 2026.1130.101333.d76c7e37`（CUDA 13.5 / sm_86；同一提交的
`-DSUNSHINE_ENABLE_CUDA=OFF` 版是 `2026.1129.235715.4993c5d1.杂鱼`，两版测试结果一致）；
`ctest` **108 套件 107 通过**；
`test_sunshine` **1588 用例 / 1575 通过 / 12 跳过 / 1 失败**（`NvhttpApps.*` 仍缺
`/usr/share/sunshine` 资产）+ `EncoderVariants/EncoderTest: SetUpTestSuite`（headless，无
`cap_sys_admin`）；`tools/audit-windows-parity.py` check2：29 个 Linux-only 源 0 unlisted / 0 leak。

## 九、测试基线

2026-11-30（并入上游 `ceef0a27` 之后，CUDA=ON，cuda 13.5 / sm_86）：

```
ctest: 108 个套件，107 通过，1 失败（test_sunshine）
test_sunshine: 1588 用例，1575 通过，12 跳过，1 失败（NvhttpApps 缺资产）
```

同一提交的 `-DSUNSHINE_ENABLE_CUDA=OFF` 版结果完全一致（`2026.1129.235715.4993c5d1`）。

2026-11-19（并入上游 `d4508310` 之后），CUDA=ON 构建树：

```
ctest: 82 个套件，81 通过，1 失败（test_sunshine）
test_sunshine: 1174 用例，1167 通过，6 跳过，1 失败
```

2026-11-12（修完 6.35 的探测冷却与拓扑回滚之后）当时是：

```
ctest: 31 个套件，30 通过，1 失败（test_sunshine）
test_sunshine: 680 用例，672 通过，8 跳过，0 失败
```

套件数 31 → 82 全是上游 76 个提交里逐个 `add_test` 带进来的（`ds5_*`、`haptics_*`、
`device_scale_*`、`authored_ir_*` 等）；用例 680 → 1174 同理，唯一净增来自本分支的是
`test_vdd_compositor_verdict.cpp`（5 例，见 6.35）。

套件数从 24 涨到 31 是上游新增（`authored_ir_extended_unit_tests`、`display_scale_steps_unit_tests`、
`vdd_mode_list_unit_tests`、`current_capture_target_unit_tests`、`hdr_calibration_unit_tests`、
`config_runtime_unit_tests`、`config_overrides_unit_tests`）加本分支的 `perf_frame_rate_unit_tests`；
用例 +10 也全部来自上游这批提交。

**用例层面全绿**。ctest 里 `test_sunshine` 仍报红，唯一原因是下面那个 `SetUpTestSuite` 夹具，
不是用例失败。三个时间点的用例数（都是同一构建树里的 `test_sunshine`）：

| 构建树 | 时间点 | 用例 |
| --- | --- | --- |
| `a7a20060` | 并入上游 `c211d711` 之后（中间统计） | 650 用例 / 645 通过 |
| `89420200` | 第一轮 review 修复之后 | 652 / 647 |
| `8c095703` | 第二轮 review 修复之后 | 653 / 648 |
| `fe0d2338` | 并入上游 `0219abe2`（#1175）+ 主屏归属对齐 | 660 / 655 |
| 本次（第四轮 review 修复之后） | 客户域会话模式等 4 项修复 | 665 / 660 |
| 第五轮 review 修复之后 | 设备归属、跨卡编号、PulseAudio 判空与两处打包缺陷 | 665 / 660 |
| 并入上游 `6d41627e`（#1227）+ OpenSSL 4 适配 | 25 个上游提交 + `crypto.cpp` 的 SAN/API 适配 | 675 / 670 |
| 修完 6.35 探测冷却/拓扑回滚 | 三态探测、冷却旁路、15s 预算、失败回滚拓扑 | 680 / 672 |
| 并入上游 `d4508310`（76 提交） | 14 冲突 + 三处 Linux-only 测试/链接修复 | 1174 / 1167 |
| 并入上游 `ceef0a27`（80 提交）+ P0/P1 收束 | 2 冲突（`vdd_capability.cpp`、控制面板指针）+ 16 个功能提交 | 1589 / 1575（13 跳过；`NvhttpApps` 缺 assets、`EncoderVariants` 无 `cap_sys_admin`） |
| 2026-11-30 第 7 轮：portal 会话探测 + 路径纯函数 | `tools/portal_session_probe.cpp`、`src/platform/linux/portal_paths.h` + 7 例 | 1617 / 1603（12 跳过；失败仍是上面两项环境依赖） |
| 2026-11-30 第 8 轮：ScreenCast 客户端 + 桩 portal 集成 | `src/platform/linux/portal_screencast.{h,cpp}`、`tests/portal/*` + `portal_client_integration` | 114 套件 / 113 通过（`test_sunshine` 1617 例不变，12 跳过；失败仍是上面两项环境依赖） |
| 2026-11-30 第 9 轮：Start / OpenPipeWireRemote + PipeWire 帧消费 | `src/platform/linux/portal_capture.{h,cpp}`、`tests/portal/pipewire_capture_probe.cpp` + `pipewire_capture_integration` | 115 套件 / 114 通过（`test_sunshine` 1617 例不变，12 跳过；失败仍是上面两项环境依赖） |
| 2026-11-30 第 10 轮：portal 后端接线 + 帧搬运纯函数 | `src/platform/linux/portal_display.{h,cpp}`、`portal_capture.h:copy_frame_rows`、`tests/unit/test_portal_frame_copy.cpp` | 116 套件 / 115 通过（`test_sunshine` 1617 例不变，12 跳过；失败仍是上面两项环境依赖） |

从 843 降到 650 是上游 `c211d711`（#1176 测试清理）删掉重复、空跑与外网用例
所致——`tests/unit/test_audio.cpp`、`test_mouse.cpp`、`test_entry_handler.cpp`、
`tests/tools/vmouse_logging_stubs.cpp` 被删，`DownloadFileTests`（访问 `https://httpbin.org/`，
离线必失败）也一并移除，所以此前记录的两项环境依赖失败不再出现。
650 之后的增量都出自本分支，不是上游带来的：`+2` 例来自 `tests/unit/test_perf_frame_rates.cpp` 的
`PerfScanoutTracker.BaselinesTheFirstFramebuffer` 与 `PerfScanoutTracker.CountsOnlyNewFramebuffers`
（同一提交把 `PerfFrameRates.ReportsDrmVblankAsTheSourceKind` 改名为
`…ReportsDrmFbFlipsAsTheSourceKind`，净增 2），`+1` 例来自 `tests/unit/test_xrandr_display.cpp` 的
`XrandrPlan.MirrorMemberMaySortBeforeItsLeader`，`+7` 例来自 `tests/unit/test_vdd_primary_plan.cpp`
（对齐上游 #1175 的主屏归属规则，见 §6.30），最后 `+5` 例来自
`tests/unit/test_vdd_instances.cpp` 的 `SessionModeTarget` 系列（客户域会话模式，见 §6.31）。

- `NvhttpApps.StreamsLargeAssetOverTlsAndPreservesNotFoundAndBadArguments` 曾因"未知 appid 期望
  404、而 `DEFAULT_APP_IMAGE_PATH` 编译期就是 `/usr/share/sunshine/box.png`"失败（本机装过包，
  文件存在 → 返回 200）。已改为按该资产是否存在分支断言，并把性质补强为"响应永远不是请求 app
  自己的图"（`tests/unit/test_crypto.cpp:376-395`），现在恒绿。详见 `LINUX_PORT_GAPS.md` §7.3。

剩下的那一个 `SetUpTestSuite` 失败（`EncoderVariants/EncoderTest`）根因已查明：**测试二进制没有
`cap_sys_admin`**，KMS 采集自检在 `src/platform/linux/kmsgrab.cpp:1837` 取不到 framebuffer 的 GEM
handle 而放弃，于是 `platf::init()` 返回空、`tests/tests_common.h:18/23` 的
`ASSERT_TRUE(platf_deinit)` 报错（用例体本身是优雅跳过的）。上游 #1176 删掉 `test_audio.cpp` 与
`test_mouse.cpp` 后，原先并列的 AudioTest / MouseHIDTest 两个夹具已不存在。已安装的
`/usr/bin/sunshine-*` 由 `packaging/arch-local/sunshine-foundation.install` 的 `do_setcap()` 打了
能力，所以真实运行不受影响。设备权限不是原因：`/dev/dri/card1`、`/dev/dri/renderD128`、
`/dev/uinput` 都能打开，`strace` 也确认测试进程确实开了这两个 DRM 节点。设备齐备时给测试二进制
加能力即会通过。

**注意事项**：
- 直跑 `ctest` 需要可写的 `$HOME`（FileHandler 用例在 `~/.config/sunshine` 下建目录），否则聚合套件
  提前 abort。
- 增量只编 `sunshine` 时 `ctest` 会跑旧的 `test_sunshine` 并掩盖新失败——改测试相关代码后要重建该目标。

---

## 十、标签与提交约定

**里程碑标签阶梯**（每完成一个功能里程碑继续延伸）：

`v0.1-linux-base` → `v0.2-linux-vdd` → `v0.3-linux-display-device` → `v0.4-linux-clipboard-host` →
`v0.5-linux-mic-redirect` → `v0.5.1-linux-restart-fixes` / `v0.5.2-linux-tray-restart` →
`v0.6-linux-abr-foreground` → `v0.7-linux-hdr10plus` → `v0.8-linux-dv-rpu` →
`v0.8.1-linux-tray-vdd-state` / `v0.8.2-linux-tray-msgbox` →
`v0.8.3-linux-manual-vdd` / `v0.8.4-linux-vdd-mode-list` →
`v0.8.5-linux-vdd-name` / `v0.8.6-linux-parity-audit` → `v0.8.7-linux-vdd-refresh-ladder` →
`v0.9.0-linux-full-mode-table` → `v0.9.1-linux-full-cross-product` → `v0.9.2-linux-nvenc-yuv444` →
`v0.9.3-linux-upstream-sync` → `v0.9.4-linux-upstream-sync` → `v0.9.5-linux-touch-storefront` →
`v0.9.6-linux-upstream-sync`（**当前**，2026-11-29 同步完成点）

**提交约定**：每个逻辑步骤一个 commit；commit message 用英文、conventional-commit 风格
（`feat(linux): …`）。用户读中文。

**Windows 中立性**：本仓库由 Windows CI 构建，任何共享代码改动都必须保证 Windows 行为恒等或在
`#ifdef _WIN32` / `#if !defined(_WIN32)` 门控内。落地后用
`git diff <merge-base>..HEAD -- <shared file>` 审计。详见 `AGENTS.md` 的 Platform rules 与
Windows parity conventions。

## 十一、剩余项的收束与重启判据（2026-10-22）

本表是 2026-10-22 的收束记录。可做的项已在 §六 落地；剩下的 6 项不是"没做"，而是**做不了或
不该做**，逐条附证据与**重启判据**。2026-11-30 复核在此之上新增 G22（DV 门控缺 avcodec 路径）
与 9 处 C 类静默失效，权威计数与逐条证据见 `LINUX_PORT_GAPS.md` §十三。

| 项 | 判定 | 一句话证据 | 重启判据 |
|---|---|---|---|
| §1.5 帧管线契约 | 不移植 | 策略层跨平台，但采集端开关 `supports_pre_encode_filter()` 的**唯一 override 在 `src/platform/windows/display.h:383`**（基类 `src/platform/common.h:859` 返回 false），真实滤镜是 D3D11 计算着色器 | 上游把 pre_encode_filter 抽成带平台后端的接口 |
| §1.7 音频位深 | 不处理 | Linux null sink 固定 48 kHz/float（PipeWire 服务端原生格式，转换无损）；Windows 走 PolicyConfig COM 按位深建设备只是为躲开 WASAPI 重采样 | 实测出现可听失真，或某类设备拒收 float |
| §2.7 DS5 触觉 sidecar | 不移植 | 本机 `lsusb` 无 Sony `054c`；hidraw 只有 ITE(8910)/Compx VGN×3/Synaptics。上游侧车是 PowerShell + .NET + HIDMaestro 补丁的 Windows 工具链 | 有一台能被 Linux 直连的 DualSense 挂在主机上 |
| §2.8 NVENC SDK 直连 | 搁置 | avcodec 路径功能面已齐（`src/video.cpp:1611-1612` 的 444 格式、同段 HDR 选项），直连只剩细粒度码控/lookahead/多实例增益 | 出现实测的画质或延迟瓶颈，或需要多编码实例 |
| §2.9 Tauri 面板 | 搁置 | 阻塞点是"约 20 个模块只有 Windows 实现"，**不是工具链**（本机 `webkit2gtk-4.1` 已装）；WebUI 已覆盖配置/配对/监控 | 用户提出 WebUI 覆盖不到的具体需求（届时单独立项） |
| §2.11 VAAPI 4:4:4 | 不启用 | 本机 VAAPI 驱动 `/usr/lib/dri/nvidia_drv_video.so` **只解码**：`nm -D` 只导出 `__vaDriverInit_1_0`，`strings` 里 `nvEncode*` 命中 0；vaapi 条目 444 槽位仍是 `AV_PIX_FMT_NONE`（`src/video.cpp:1917-1924`） | 换成 Intel/AMD iGPU 或出现带编码的 VAAPI 驱动 |

另有两类不属于"待办"：**§2.1b 剪贴板 file-offer**（`kKindFileOffer` 的常量在
`src/clipboard_bridge.h:58`，但整个 C++ 树里没有生产者也没有消费者——上游尚未定义协议，等上游）、
以及 **17 项本质不可移植**（`LINUX_PORT_GAPS.md` §三，逐条给出 Windows 对应物与 Linux 现状）。

**诚实的边界**：以下能力在本机**无法取得端到端证据**，文档中的结论来自协议/源码契约 + 单测 +
失败路径实测，而不是一次成功实机运行：GNOME Mutter（无 GNOME 会话）、wlroots/wlr-randr（无
sway/Hyprland）、X11 写路径（只有 XWayland 的只读镜像，且无 Xvfb/Xephyr）、DS5 触觉（无硬件）、
VAAPI 444（驱动无编码）、以及 §1.1 的两个并发客户端形态（本机只有一个客户端）。
