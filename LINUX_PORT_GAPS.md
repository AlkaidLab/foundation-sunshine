# Linux 移植遗留差距清单

- **基线**：2026-11-30，`linux-migration` HEAD `30639260`（构建戳
  `2026.1130.101333.d76c7e37`）。已并入上游 `origin/master` `ceef0a27`（merge `4993c5d1`，
  tag `v0.9.6-linux-upstream-sync`）；同步链 `ed415026` → `7a0995e2` → `c211d711` →
  `0219abe2` → `6d41627e` → `d4508310` → `9e5dcb8f` → `ceef0a27`。包版本跟随二进制版本戳
  `<YYYY>.<MMDD>.<HHMMSS>.<commit>-1`。
- **对照**：同一棵树里的 Windows 实现——`src/platform/windows/**`、
  `cmake/compile_definitions/windows.cmake` 的编入集、以及 `#ifdef _WIN32` 内的共享分支。
  **判定只看代码与构建清单，不看文档自述**；2026-11-30 的全量复核见 §十三。
- **用途**：**结论清单**（2026-10-22 起）。可做的都已落地或已评估收束；每项含代码位置、证据与
  **重启判据**（什么条件变化才值得重新开启）
- **约定**：✅ 已完成｜⏸ 已评估收束（附重启判据）｜⛔ 本质不可移植｜○ 等上游定义协议
- **已完成项**：见 `LINUX_MIGRATION_REPORT.md` §六，本文档不再复述

---

## 总览

核心体验链路已全部对齐：虚拟显示器（原生 EDID 后端 + 配置全组合模式表 + prep 模式 + 独占还原 +
残留 adopt）、物理显示器 display_device（五个后端：kscreen / niri / Mutter / wlroots / RandR，
分辨率 + 拓扑开关 + 镜像 + 持久化还原）、HDR 三件套
（静态透传 / HDR10+ 动态 / DV P8.1 RPU / Vivid）、剪贴板文本+图片双向（KDE 走 klipper+合成器，
非 KDE 桌面走合成器）、远程麦克风、ABR 前台检测
（KWin / wlroots toplevel / niri IPC / X11 四个生产者）、托盘/向导/打包。

**剩余待办不是 0。** 2026-10-22 的六项收束仍然有效（§十一）；2026-11-21 的"可做未做 6 项"
因为 G22 变成 **7 项**（§十一 A-1）。2026-11-30 又用"逐行对照 Windows 实现"的方式重做了一次
全量复核（§十三），把能力缺口重新分成四层：**A 结构性缺口 17 项**（§三）、
**B 等价但机制不同 8 类**、**C 配置在但静默失效 9 处**、**D 行为级差异 10 条**
（其中 G22 是真 bug，其余是精度/体验差异）。当前分布：
**真实可做未做 7 项**（§十一 A-1，含 G22）、
**4 项等上游或被上游阻塞**（§十一 A-2）、
**已评估收束 6 项**（§十一 A-3 = §一 §1.5 帧管线契约 / §1.7 音频位深；§二 §2.7 DS5 sidecar /
§2.8 NVENC 直连 / §2.9 Tauri 面板 / §2.11 VAAPI 4:4:4 —— 每项都写明证据与"什么条件变化才重新开启"）、
**A 类本质不可移植 17 项**（§三 / §十一 A-4，含 Windows 对应物与 Linux 现状）。
判定依据分三类：**本机没有验收对象**（无 DS5 硬件 / 无 wlroots、GNOME 会话 / 无 Windows Panel agent）、
**本机驱动没有该能力**（nvidia VAAPI 只解码）、
**收益已被替代路径吃掉**（WebUI 覆盖面板、avcodec 覆盖 NVENC 直连、PipeWire 无损转换覆盖位深）。
（2026-10-22 告一段落、已从待办中移除：§1.2 HDR 分析精度（逐像素 maxRGB）、§1.3 剪贴板图片 + 非 KDE
桌面 provider、§1.6 / §2.6 AI Key 的 Secret Service 后端、§2.5 非 KDE
前台检测、§2.1 剪贴板图片双向同步、§2.2 USB/IP 主机后端、§2.3 GNOME Mutter 显示后端（含复制
拓扑）、§2.4 DSU 运动广播、§2.10 显示后端四项（niri + wlroots/wlr-randr + X11（RandR）+ KDE 复制
拓扑）、§7.1 管线帧率的"源更新"段、
§1.1 虚拟显示器 per-client 隔离（阶段一客户端身份进 EDID + 阶段二并行多实例）、
§7.3 依赖系统已安装资产的单测（改成按资产是否存在分支断言）、
§7.2 依赖外网的单测（复核确认上游已自行摘出 ctest 门禁）。
另有**有意保留的差异**（§四，决策记录）、**上游新特性的 Linux 缺口**（§五），以及
**2026-10-22 上游同步（`ed415026..7a0995e2`，33 个提交）新引入的缺口**（§七，其中 §7.1/§7.2/§7.3
已了结，§7.4 记录了 `SetUpTestSuite` 失败的根因——测试二进制没有 `cap_sys_admin`，非缺口；上游 #1176 删掉
`test_audio.cpp`/`test_mouse.cpp` 后只剩 `EncoderTest` 一个）。

---

## 一、显示与音频的收束项（✅ 完成 / ⏸ 已评估收束）

### 1.1 ✅ 虚拟显示器 per-client 隔离（2026-10-22 完成，阶段一 + 阶段二）

- **阶段一（客户端身份进虚拟屏）**：`src/vdd_client_identity.{h,cpp}` 是共享的规范实现
  （RFC 4122 v5 / SHA-1 / nil 命名空间），Windows 交给 ZakoVDD 的 GUID 与 Linux 写进 EDID 序号的
  32 位串号**同源派生**，所以两个平台对"这是哪个客户端的虚拟屏"判断一致；产品名仍是 `ZAKO_NAME`，
  客户端身份不外泄到用户可见命名。
- **阶段二（并行多实例，2026-10-22 落地）**：后端状态从单实例改成实例表。
  - `src/platform/linux/vdd_instances.{h,cpp}` 只装**纯规则**（无 DRM、可单测）：
    `find()`（按 EDID 串号定位请求所属记录；无身份的调用方退回"选中记录"，即历史单槽行为）、
    `live_count()`、`used_connectors()`、`pick_connector(candidates, unavailable)`。
  - `src/display_device/vdd_utils.cpp` 保留共享的 `active_*` 会话字段，但新增
    `std::vector<instance_t> instances` + `selected_instance`，并以
    `store_current_locked()` / `load_instance_locked()` 在"请求态"与"某台虚拟屏的态"之间搬运；
    `adopt_orphan_vdd_locked()` 现在会把**所有**活的虚拟连接器都收养进表（原来至多一台）。
  - `create_vdd_monitor(identifier, …)`：先 `store_current_locked()` → 该客户端**自己**的活屏直接
    复用（连 EDID 个性化与合成器布局都不动）→ 否则选一个空闲连接器（排除表中已占用的连接器，
    以及独占会话关掉的物理输出——它们在 sysfs 里也只是 "disconnected"，无从分辨）→ 只清理
    **无主**的残留虚拟屏 → 建新记录并选中。
  - `destroy_vdd_monitor(identifier)` / `destroy_vdd_monitor_nolog(identifier)`：只拆自己那台；
    "物理屏复位 + 主屏交还"只在**最后一台**虚拟屏消失时执行，仍有客户端在串流时不会把物理屏
    重新点亮。`src/display_device/session.cpp` 的 `session_t::destroy_vdd_monitor()` 把
    `current_vdd_client_id` 传下去，重建/恢复路径统一用同一个 `vdd_identifier`
    （`vdd_reuse` 时是 `shared_vdd`，否则是客户端标识符），因此不会再误拆另一台。
- **平台中立性**：`destroy_vdd_monitor*` 新增的 `std::string_view` 参数在 Windows 半边显式
  `(void)` 忽略（Windows 由驱动按客户端 GUID 管理虚拟屏，本来就有真正的隔离），Windows 行为逐字不变。
- **上限**：受空闲连接器数量约束（本机断开态连接器只有 `DP-1` 与 `HDMI-A-1`，`eDP-1` 是真实内屏
  不能占；独占会话还会把物理输出排除掉，此时实际只剩一两个可占）。
- **验收**：`tests/unit/test_vdd_instances.cpp` 9 例全绿——同一标识符定位到自己的记录、收养来的屏
  靠串号也能认领、陌生客户端**不会**继承别人的屏（回归就是这个）、无身份调用保持单槽行为、
  空闲连接器按序分配、独占关掉的物理输出被跳过、两客户端最终落在不同连接器上。
  合并后全量 `test_sunshine` 821 例 / 808 通过 / 12 跳过 / 1 项环境依赖失败（§7.2，已被 ctest 门禁过滤），无新增失败。

### 1.2 ✅ HDR 亮度分析精度（2026-10-22 完成，走 CPU 而非 GPU）

- **做法**：新增 `src/video_hdr_analyzer.h`（纯 header 的 `video::hdr_analyzer`），把原来"拿亮度当
  maxRGB"的直方图改成**逐像素 max(R,G,B)**：按 BT.2020 NCL（显式 BT.709 系标号时才换矩阵）反
  矩阵把 Y'CbCr 还原成 R'G'B' 的 PQ 信号，取三者最大再落回 10-bit 码进直方图。4:4:4 与 4:2:0
  都在内（4:2:0 按最近邻取同址色度），P010/P16 的 MSB 对齐与 planar P10 的 LSB 对齐统一由一个
  `shift` 处理。`src/video.cpp` 只负责把 `AVFrame` 填成 `hdr_analyzer::frame_t` 再调用。
- **为什么不用 CUDA**：这条分析每 4 帧对一张**已降采样**的帧跑一次，CPU 逐像素 6 次乘加在分析
  分辨率下可以忽略；CUDA 路径要把 scRGB 的 hwdevice 与 VAAPI/软件编码两条链路都做成条件分支，
  收益不抵复杂度。PQ 数学仍只由 `video_hdr_metadata.h` 提供，没有第二份实现。
- **顺带修正的契约问题**：`platf::hdr_frame_luminance_stats_t` 的字段注释一直写的是 max(R,G,B)
  （`src/platform/common.h:527-549`），旧实现喂的是亮度，属于实现与文档不符；现在两边一致。
- **实测**：纯红 100 nits 的帧，旧实现（亮度）给 ~1.2 nits，新实现给 100 nits（见单测）。
- **验收**：`tests/unit/test_video_hdr_analyzer.cpp` 10 例 —— 纯红不再是亮度值、灰阶仍等于亮度、
  有限/全范围一致、MSB/LSB 对齐一致、4:2:0 色度覆盖到每个像素、无色度回退亮度、黑帧
  near-black 覆盖率为 1、坏帧不发布零值、序列号逐帧递增、BT.709 走自己的矩阵。

### 1.3 ✅ 剪贴板图片 + 非 KDE 桌面 provider（2026-10-22 完成）

- **现状**：`src/platform/linux/clipboard_data.{h,cpp}`（`ext_data_control_v1`）双向承载
  **图片与文本**。图片：PNG 发布/接收（`/tmp` 三尺寸实测 md5 一致）。文本：原先只有 klipper
  一条路，非 KDE 桌面（niri/sway/Hyprland）上双向都不工作；现在启动时探测 klipper
  （`klipper_present()`，一次 `klipper_get` 探针），**缺失且 data-control 可用时自动改走合成器**
  （`ext_text`），发布/接收都带 UTF-8 mime 协商（`src/platform/linux/clipboard_mime.h`：
  `text/plain;charset=utf-8` → `UTF8_STRING` → `text/plain`，非 UTF-8 字符集直接拒收而不是转码
  成乱码）。真机实测：`set_text` → `wl-paste` 读到同一字符串；外部 `wl-copy` → sink 收到。
  mime 策略由 `tests/unit/test_clipboard_mime.cpp` 10 例覆盖。
- **仍缺**：`KIND_FILE_OFFER`（主机侧写 uri-list）→ 见 §2.1b；klipper 仍优先于合成器（KDE 上文本
  仍走 klipper，避免两套文本源互相覆盖）。
- **验收（已达成）**：Plasma 6 下手机/客户端复制截图 → 主机粘贴为图片；无 klipper 的桌面复制文本
  → 主机粘贴得到同一文本。

### 1.4 ✅ 复制拓扑 + 非 KDE 桌面显示后端（2026-10-22 完成，五个后端）

- **现状**（✅ 2026-10-22 完成）：三后端已齐 —— kscreen-doctor（KDE Plasma）、niri IPC（§6.16）、
  Mutter DisplayConfig（§2.3）。分发顺序 `niri → mutter → kscreen`，都不在时退化为 no-op 并打
  一条 warning（不破坏）。
  - **复制拓扑（两个平台都已支持）**：
    - Mutter：一个 logical monitor 可含多个 connector，`set_topology` 直接写多设备组（§6.18）。
    - KScreen：**`kscreen-doctor` 其实有镜像命令** —— `output.<name>.mirror.<other|none>`
      （`kscreen-doctor --help` 里明写，旧版本文档"没有 replication 命令"的判断是错的，凭
      `output.<name>.mirror.eDP-1` 即可）。`apply_kscreen_mirroring()` 在使能/禁用之后追加这一步：
      成员指向组首（`mirror.<source>`），不再需要镜像的输出显式回收（`mirror.none`，否则残留关系
      不会被清除）；具体要发哪几条由纯函数 `src/platform/linux/mirror_plan.h` 算出。
    - niri 没有镜像概念，`compositor_supports_replication()` 对它返回 false，多设备组仍被校验层
      拒绝（早失败、报错信息一致）。
  - **统一读取**：`get_current_topology()` 用 `compositor_output_t::replication_source`（KScreen 与
    Mutter 都填"源输出的数字 id"）把镜像成员折叠回一个组，所以三后端的拓扑回读、`is_topology_the_same`
    校验、`set_topology` 的自动回退都是同一套逻辑。
- **验收**：`tests/unit/test_mirror_plan.cpp` 8 例覆盖"已镜像/新镜像/回收/改指向/交换方向/禁用输出/
  未知输出/扩展桌面不变"；命令形态已在本机 KDE 上实测（`output.eDP-1.mirror.DP-2` → 回读
  `replication source: 1`，随后 disable 复原）。遗留的只是"真镜像下画面是否一致"这层观察。

### 1.5 ⏸ 帧管线契约（frame_contract）——已评估，不移植（2026-10-22）

- **结论**：不移植。契约的策略层是跨平台的，但它在 Linux 上**没有可挂的前置滤镜实现**，单独
  移植只能得到永远为 none 的管线策略。
- **证据（本次复核）**：
  - 契约本身是共享层：`src/platform/frame_contract.cpp` 107 行 + `.h` 125 行，由
    `src/platform/common.h:29` 引入；`src/video_colorspace.cpp:58`、`src/rtsp.cpp:1844/1861`、
    `src/image_enhancement/nr_defaults.h:5` 都在共享层消费它。
  - 采集端能力开关 `platf::display_t::supports_pre_encode_filter()` 的基类返回 **false**
    （`src/platform/common.h:859`），**唯一 override 在 `src/platform/windows/display.h:383`**；
    共享的 `strip_unusable_pre_encode_filter()`（`src/video.cpp:4531-4544`）一旦看到 false 就
    打 warning 并把 `config.pre_encode_filter` 置回 none。
  - 两个真实滤镜 `external_sdr_to_hdr` / `external_neural_enhancement` 的实现是
    `src/platform/windows/pre_encode_filter.cpp`（D3D11 计算着色器路径），属 §三 不可移植清单。
- **重启判据**：上游把 pre_encode_filter 抽成带平台后端的接口（出现非 Windows 的
  `supports_pre_encode_filter()` 实现），或 Linux 出现等价的 GPU 端前置滤镜需求。


### 1.6 AI API Key 加密存储（✅ 已完成，2026-10-22）

- **已做**：`src/ai/credential_store.cpp` 在 `SUNSHINE_BUILD_LIBSECRET` 下走 Secret Service
  （KWallet 的 secret-service 兼容层 / gnome-keyring）。条目是每用户一条，schema
  `org.lizardbyte.sunshine.LlmApiKey` + 属性 `application=sunshine,purpose=llm-api-key`，
  label `Sunshine LLM API key`，落在默认 collection。
- **读取顺序**：keyring → `SUNSHINE_LLM_API_KEY` 环境变量兜底（与 Windows 一样，持久化值优先，
  env 只做引导）。
- **擦除**：清 keyring 条目；若 env 仍设着则报错提示先清理 service 环境（否则 key 仍在生效）。
  清空不存在的条目视为成功（幂等）——libsecret 对"无匹配"返回 FALSE 且**不带 GError**，这点已实测。
- **构建**：`cmake/compile_definitions/linux.cmake` 里 `pkg_check_modules(LIBSECRET libsecret-1)`
  可选发现，找不到就退回纯环境变量（`message(STATUS "libsecret not found …")`），Windows 半边不变。
- **验收**：`tests/unit/test_credential_store.cpp` 的 `RoundTripsThroughTheKeyring` 通过
  （write→read→空写擦除→not_found→erase 幂等）；无 Secret Service 或已有用户 key 时 `GTEST_SKIP`，
  不会覆盖真实凭据。
- **残留风险**：若 collection 处于锁定状态，libsecret 的同步调用可能等解锁提示而阻塞调用线程
  （本机 KWallet 未锁，实测 write/read/erase 合计 16 ms）。真出现再考虑加超时/异步。

### 1.7 ⏸ 音频设备位深匹配——已评估，不处理（2026-10-22）

- **结论**：不处理。差异真实存在，但代价是一次**无损**转换。
- **证据（本次复核）**：
  - Linux：`src/platform/linux/audio.cpp` 建的虚拟 sink 固定 48 kHz / float（`:47`，`PA_SAMPLE_FLOAT32`）；
    **虚拟麦克风是 S16 单声道**（`:752`，`PA_SAMPLE_S16LE`，客人送回 float 时由 PipeWire 在服务端
    无损转换），两者不一样，早先的版本把麦克风侧也写成了 float32，已更正。
  - Windows：`src/platform/windows/audio.cpp:87-122` 用 PolicyConfig COM 按客户端位深建设备
    （`wBitsPerSample` 16/24/32 + `WAVE_FORMAT_EXTENSIBLE`），为的是避免 WASAPI 重采样。
  - Linux 侧转换发生在 PipeWire 服务端，float32 正是服务端原生格式 ⇒ 无量化损失，只是多一次
    内存内的采样格式转换。
- **重启判据**：实测出现可听的失真（例如 24-bit 客人在 float 往返后出现截断伪影），或某类设备
  （如独占直通）拒收 float 格式。


## 二、可行项的去向（✅ 完成 / ⏸ 已评估收束）

### 2.1 剪贴板图片（✅ 图片已完成，2026-10-22；file-offer 拆分到 §2.1b）

- **落地**：`src/platform/linux/clipboard_image.{h,cpp}`（`SUNSHINE_BUILD_WAYLAND` 下编译）用标准化
  的 `ext_data_control_v1` 在独立连接/线程上双向同步 PNG，与 §6.4 的 klipper 文本半边共用
  `clipboard_wire` 帧。传输全部由事件循环 pump（非阻塞 fd + 10 s 截止），回调里不阻塞——否则
  `send()` 会与自己的阻塞读互锁。
- **能力通告**：`src/rtsp.cpp` 的 `clipboard_image` 改由 `clipboard_host::image_available()` 决定，
  合成器没有 data-control 协议时仍不通告（wlroots 系目前只导出 wlr 拼写，保持 text-only）。
- **实测**：594 B / 45 KB / 3.4 MB 双向 bytes 与 md5 一致（`wl-copy`/`wl-paste` 对照）。
- **验收**：客户端复制图片 → 主机 `wl-paste --type image/png` 得到同一 PNG；主机复制图片 → 客户端
  粘贴得到图片。✅

### 2.1b 剪贴板 file-offer（⏸ 等上游——本树里两端都不存在，不是移植缺口）

- **勘察结论（2026-10-22）**：`kKindFileOffer`（kind 4）在宿主 C++ 里**既没有生产者也没有消费者**
  ——`src/clipboard_wire.h:54` 的 `is_known_kind()` 认这个 kind，除此之外整棵树没有任何地方发它
  （`grep -rn kKindFileOffer src/` 只有 `clipboard_bridge.h:58` 的定义）。它的生产者是 Windows 的
  **GUI agent（Tauri 面板）**：`src_assets/…/tauri/src/file_transfer.rs` 的
  `post_file_offer_payload()` 往 **`POST /api/v1/file-transfer/offers`** 发请求，再把手柄贴进
  Sunshine 的剪贴板通道；而**这个端点在本树里同样不存在**。也就是说 Windows 侧端到端也依赖仓外组件。
- **因此**：原先写的"接 xdg-desktop-portal FileChooser"是错的——portal 只能表达"让用户挑文件"，
  而真实语义是"把主机已选中的文件交给客户端"，生产者属于 agent，不是宿主。
- **结论**：等上游先定义宿主侧协议与端点；在那之前列进待办只会误导。Linux 侧要做也只能做
  "读合成器选择里的 `text/uri-list` → 组帧"这半边，协议未定义时无从对齐。
- **验收**（若上游补齐）：客户端粘贴主机文件 → 得到文件句柄而非提示不支持。

### 2.2 USB/IP 主机（✅ 后端已落地，2026-10-22；部署需 root）

- **现状**：`usbip_host_backend` 增加 `usbip_linux` 方言，`automatic` 在 Linux 解析到它。控制器
  （`src/remote_usb/remote_usb_host_controller.cpp`）对两种方言共用同一套生命周期/补偿逻辑，只换
  argv 与端口来源：
  - attach：`usbip --tcp-port PORT attach -r 127.0.0.1 -b BUSID`（`--tcp-port` 是全局选项，必须在
    子命令前；没有 win2 的 `--once/--terse`）
  - detach：`usbip detach -p PORT`
- **端口来源**：usbip-utils 成功时**不输出任何东西**，所以端口从内核 vhci 的
  `/sys/devices/platform/vhci_hcd.0/status` 反推：attach 前快照已占用端口，attach 后取差集（探针
  略滞后，50 ms × 20 次有界轮询）。取差集的窗口用文件级互斥串行化，避免并发 attach 互相认领同一端口。
  拿不到新端口就报 `attach_failed` 而不是返回一个无法 detach 的绑定。
- **端口编号**：vhci 端口是 **0 基**（`pdev_nr * VHCI_PORTS + i`），而绑定沿用 win2 的 1 基校验，
  因此内部存 `port + 1`，detach 时再减一。端口 0 与 15 都有单测覆盖。
- **可用性判定**：`backend_supported()` 要求 ① `usbip` 可执行文件存在（`usbip` 在 Arch 是独立包
  `extra/usbip`，属 linux-tools）② vhci 状态文件可读。任一缺失就回到 `unsupported`，reverse tunnel
  保持关闭而不是在 attach 时才炸。
- **部署前置（重要）**：vhci 的 `attach`/`detach` sysfs 属性**只有 root 可写**，而本仓打包的 service
  以用户身份运行（文件能力只含渲染相关）。因此远程 USB 实际启用需要二者之一：
  ① `sunshine` 以 root 运行（系统级 unit）；② 给 `usbip` 配 sudoers 并把 `usbip_host_controller_config`
  的 `executable` 指向包装脚本。权限被拒时 detail 会追加
  `(the vhci attach attribute is writable by root only)`，不会只留一句 helper stderr。
- **未做**：本仓没有"导出主机设备"的 `usbip bind` 侧——fork 的方向是**客户端设备进主机**（
  `loopback_usbip_bridge` 作服务端喂 PDU），这条方向与 Windows 完全一致，未改协议。
- **验证**：单测覆盖 argv 约定、差集端口推导、0 基端口表示、无新端口失败、状态文件缺失降级（23 例
  `RemoteUsbHostController.*` 全绿）。真机挂载未验证——本机 `usbip` 未安装、`vhci-hcd` 未加载，
  需要用户 `pacman -S usbip` + `modprobe vhci-hcd` + root 才能做端到端。

### 2.3 GNOME Mutter 显示后端（✅ 已完成，2026-10-22）

`src/platform/linux/mutter_display.{h,cpp}` 是 Mutter 的 `org.gnome.Mutter.DisplayConfig` 客户端，
`display_device.cpp` 在 `niri → mutter → kscreen` 的顺序里分发。与另外两个后端的关键差异都已
按 Mutter 自己的模型落地：

- **写入是整份替换**：`GetCurrentState` 取 serial + 全量配置，改完一次性 `ApplyMonitorsConfig`
  （method 2 = persistent），没有 per-output 动词；因此 `mutter_change()` 统一做
  "读 → 改 → 写 → 回读确认"，3 次重试 / 500 ms。
- **mode id 是字符串**：Mutter 只接受它自己发出去的 id（形如 `2560x1440@144.001`），所以
  `compositor_mode_t::id` 存原串而不是下标；改模式 = 把候选标成 current 后整份写回。
- **禁用输出 = 从 logical monitor 里摘掉连接器**，摘空的 logical monitor 一并删除。
- **主屏是 logical monitor 上的 flag** → `set_as_primary_device` 在 Mutter 上语义与 Windows 一致
  （恰好一个 logical monitor 为 primary），不像 niri 只能退化为"第一个输出"。
- **HDR = monitor 的 color-mode**：1 = BT.2100，0 = default（SDR）；`supported-color-modes` 不含
  BT.2100 时明确报错而不是硬写。
- **复制拓扑**（§1.4）：一个 logical monitor 可含多个 connector，`set_topology` 在 Mutter 会话下
  接受多设备组，`get_current_topology` 用 `replication_source` 聚合回镜像组。

测试：`tests/unit/test_mutter_display.cpp` 用真实 sd-bus 消息做编解码往返（无需合成器，无会话
总线则 skip），7 例全绿；开发中被这批用例抓出 3 个真 bug（根 tuple 不能进容器、monitor 结构
签名少了一层括号、缺可变 `find_monitor` 重载）。

**未在本机运行时验证**：开发机没装 mutter，`busctl --user introspect org.gnome.Mutter.DisplayConfig`
返回 `The name is not activatable`，所以只能靠单测覆盖编解码契约 + 代码走查。**验收**（待有 GNOME
会话时）：客户端"优化游戏设置"能切分辨率/HDR/主屏并还原，镜像拓扑可设置。

### 2.4 DSU 运动数据服务器（✅ 已完成，2026-10-22）

`src/dsu_server.{h,cpp}` 现在是共享源（`cmake/sources/host.cmake`），Windows 的 winsock 专用块
留在 `#if defined(_WIN32)` 内（`WSAIoctl`/`SIO_UDP_CONNRESET`），Linux 走 asio 默认路径。
`src/platform/windows/input.cpp:18` 的 include 改为 `#include "src/dsu_server.h"`，生命周期逻辑
（惰性构造、`start()` 失败即销毁、只告警一次）逐字未动。

Linux 侧在 `src/platform/linux/input/inputtino_gamepad.cpp` 的 `motion()` 里挂载：

- 首个 `LI_MOTION_TYPE_ACCEL`/`LI_MOTION_TYPE_GYRO` 事件到达时才 `init_dsu_server()`，受
  `config::input.enable_dsu_server` 门控（默认 false，WebUI 的"启用 DSU 服务器"+端口 26760
  配置项由共享配置层直接生效）。
- 转发的是**客户端原始值**（加速度 m/s²、角速度 deg/s），与 Windows 一致；两个 motion 类型
  分事件到达，未到达的那一半传 0，服务内部保留上一次的值。
- 服务端把客户端字节序的传感器数据按 cemuhook 的轴向约定重排（X=−x、Y=z、Z=−y、Yaw=−y），
  这部分是 cemuhook 协议本身规定的，与平台无关。

原 gap 文档的"路径修正"判断是错的：DSU 的数据源不是宿主 IMU，而是 Moonlight 客户端经
`gamepad_motion_t` 发来的传感器流（Windows 侧 `src/platform/windows/input.cpp` 的
`dsu_send_motion` 同样如此）。因此不需要 §2.7 的 hidraw 采集先就位，只要客户端是 DualSense
手柄（Linux 的 inputtino PS5 虚拟手柄已经是），运动数据就能到达模拟器。

**测试**：`tests/unit/test_dsu_server.cpp` 用真实回环 UDP 驱动，9 个用例覆盖 INFO 响应
（32 字节、slot_state/device_model/connection_type、MAC 非零）、CRC32 自校验、未订阅时无数据、
订阅后收到 100 字节数据包、加速度/角速度轴向映射、accel/gyro 分次到达时另一半保留、未知消息
类型不回复且服务存活、stop 后同端口可重启。

**一个需要记住的既有行为**：服务端从请求**偏移 8**（header 的 crc 字段）取"客户端 ID"并在响应
里回显，而不是 cemuhook 文档的偏移 12。客户端一律填 0，所以从未暴露；测试按实际行为断言并
在注释里写明，没有改动共享代码的字节布局。

**验收**：Cemu/Ryujinx 在 Sunshine 串流里识别到运动输入（需客户端用手柄串流且开启该选项）。

### 2.5 非 KDE 前台检测（✅ 已完成，2026-10-22）

`src/platform/linux/foreground_app.cpp` 的 producer 选择现在是四级，按能力从强到弱依次探测：

1. **KDE Plasma** — KWin 脚本 + 私有 D-Bus 服务（原有路径，唯一带 pid 的 Wayland 源）。
   只要 `org.kde.KWin` 占着总线名就优先用它，X11 版 Plasma 同样走这条。
2. **wlroots 系（sway / river / wayfire …）** — `wlr-foreign-toplevel-management-unstable-v1`。
   这是**唯一会广播"哪个 toplevel 处于 activated"的通用协议**，所以是 Wayland 的通用解：
   `state` 事件里的 `ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED` 直接给出前台窗口，
   每次 `done` 扫一遍活动项。协议不带 pid，`store_report(0, …)` 靠 exe 名比对照样能识别切换。
   协议 XML 本来就在 `third-party/wlr-protocols/unstable/`（`wlgrab` 用的是同目录的
   export-dmabuf），新增一行 `GEN_WAYLAND` 即可，没有引入新依赖。
   **没有用 wayland-protocols 的 `ext-foreign-toplevel-list`**：它只枚举 toplevel、不带任何
   激活状态，回答不了"谁在前台"这个问题。
3. **niri** — 轮询 `niri msg --json focused-window`（原有路径）。niri 既不实现 KWin 脚本也不实现
   wlroots 的 toplevel 协议，只能走自己的 IPC。查询本身作为探针，避免装了没跑时抢走其它 producer。
4. **X11** — `_NET_ACTIVE_WINDOW` + `PropertyNotify`（根窗口 `PropertyChangeMask`），另有 2s 定时
   重读兜底。字段取自 `_NET_WM_PID`、`WM_CLASS`（取第二段 class，对齐 KWin 的 resourceClass）、
   `_NET_WM_NAME`（`UTF8_STRING`，缺失时退 `WM_NAME`）。X11 库只在 `SUNSHINE_BUILD_X11` 时才链接，
   所以整块都在该宏内。这条同时覆盖"Wayland 合成器完全没有焦点接口时的 XWayland 客户端"。

探测顺序把 KDE 放最前是因为它是唯一带 pid 的源，且 KWin 不实现 wlr 协议——实测当前 Plasma 会话的
registry 里 `zwlr_foreign_toplevel_manager_v1` 与 `ext_foreign_toplevel_list_v1` **都不存在**，
所以通用探针在 KDE 上会快速失败、不会误抢。

**验证**：

- X11 读取逻辑对着自建窗口做过端到端验证（`_NET_WM_PID` / `WM_CLASS` 取 class / 含中文与破折号的
  `_NET_WM_NAME` 三项全部匹配），并已还原被测的根窗口属性。
- wlroots producer 无法在本机运行时验证：当前只有 Plasma 与 niri，niri 不支持该协议，机器上也没有
  sway/river。编译期验证到符号级（`nm` 可见 18 个 `zwlr_foreign_toplevel_*` 符号，生成代码已链接）。
- 仍需在 sway 或 Hyprland 会话上确认 ABR 日志出现前台切换（Hyprland 实现的是
  `ext-foreign-toplevel-list` + 自有的 hyprctl，本 producer 对它同样不生效——Hyprland 目前仍需
  单独的 hyprctl 路径，见 §三 的说明）。

### 2.6 AI Key libsecret 后端（✅ 已完成，2026-10-22）

- 已随 §1.6 一并落地，此处不再列为待办。

### 2.7 ⏸ DS5 本地触觉播放 sidecar——已评估，不移植（2026-10-22）

- **结论**：不移植。它是"主机直连手柄时的高保真触觉回放"增强，不在串流核心链路上，且**本机没有
  任何 DualSense 可验收**。
- **证据（本次复核）**：
  - 硬件：`lsusb` 无 Sony（`054c`）设备；`/sys/class/hidraw/*` 只有 `ITE Device(8910)`、
    `Compx VGN Mouse 2.4G Receiver` ×3、`SYNA2BA6:00 06CB:CE2D`（逐条取自
    `/sys/class/hidraw/hidrawN/device/uevent` 的 `HID_NAME`）。
  - 上游侧车是 Windows 工具链：`scripts/build-ds5-sidecar.ps1` + 完整 .NET 运行时 ZIP +
    `tools/hidmaestro-core-patch/`（HIDMaestro 打补丁 + 注册表隔离）。Linux 侧要重写的是
    `/dev/hidraw` 直写 + 触觉报告编解码，且基础 rumble 已由 inputtino 覆盖。
- **2026-11-19 复核**：上游 `e9c4d4b9 refactor(ds5)!` 已把 .NET sidecar 整条删掉
  （`tools/sunshine-ds5-sidecar/` 全删，`src/platform/windows/input.cpp` 改为
  `#include "ds5/ds5_native_client.h"` + `dsu_server.h`），换成 Windows 原生 USB/IP 客户端与共享
  `src/ds5/*`。结论不变（本机仍无 DualSense 可验收），但"侧车是 Windows 工具链"这条证据过期了：
  现在缺的是 **Windows USB/IP 设备端 + `hidraw` 采集**这一对平台件，Linux 侧对应物仍是
  inputtino 的 `/dev/hidraw` 直写。
- **重启判据**：有一台能被 Linux 直连（USB 或蓝牙）的 DualSense 挂在本机 —— 那时才谈得上
  "波形与 Windows 一致"的验收。


### 2.8 ⏸ NVENC SDK 直连——已评估，搁置（2026-10-22）

- **结论**：搁置。avcodec 路径的功能面已齐，直连只剩下精细码控类增益。
- **证据（本次复核）**：`src/video.cpp` 的 nvenc 条目带 `YUV444_SUPPORT` 与
  `AV_PIX_FMT_YUV444P/P16`（`:1441`、`:1457`），HDR 条目带 `CBR_WITH_VBR` 等（`:1649`），
  HDR10+/DV/Vivid 已在 §6.10、§6.20 那几节有实测记录；直连的剩余增益是 fork 的细粒度码控、
  lookahead、多硬件实例。而 fork 的 Vivid T.35 手写序列化器对直连反而是负资产。
- **重启判据**：出现实测的画质/延迟瓶颈，或需要多编码实例（`nvenc_max_sessions`）时再评估。
- **2026-11-30 复核（spike 已做）**：`tools/nvenc_probe.cpp` 用 dlopen 直接验证了直连可行性——本机
  `libnvidia-encode.so.1` 报 API 13.1，`NvEncodeAPICreateInstance` 成功，以 `NV_ENC_DEVICE_TYPE_CUDA`
  （cuDevicePrimaryCtxRetain 的主上下文）开 session 成功；RTX 3050 上 H.264/HEVC 均支持 YUV 4:4:4 与
  lookahead，HEVC 支持 10bit，**AV1 无编码器**（Ampere 预期）。结论不变：技术上通，收益仍是精细码控；
  但"技术上通"从此有实测证据，重新评估时不需要再猜。
- **2026-11-30 追加（编码闭环）**：probe 现在不只报能力，还真的从 CUDA 设备内存编码一帧
  640×480 NV12（`cuMemAlloc` + `nvEncRegisterResource` + `nvEncMapInputResource` +
  `nvEncEncodePicture` + `nvEncLockBitstream`），本机输出
  `encode: h264 640x480 NV12 -> 159 bytes, first=00 00 00 01`——即 CUDA↔NVENC 互操作、packet 回调
  这两块 Linux 移植最没把握的地方已实测通过。两个坑：`NV_ENC_INITIALIZE_PARAMS::tuningInfo`
  必须与 `nvEncGetEncodePresetConfigEx` 取配置时用的 tuning 一致，`NV_ENC_PIC_PARAMS::pictureStruct`
  必须显式设 `NV_ENC_PIC_STRUCT_FRAME`（0 不是合法值），否则都返回 `NV_ENC_ERR_INVALID_PARAM`；
  另外 `nvEncDestroyEncoder` 调两次会在驱动里 SIGSEGV。正式移植仍需 `src/nvenc/linux` 的
  device/session 包装与 `video.cpp` 接线，工程量未变。


### 2.9 ⏸ Tauri 控制面板选择性移植——已评估，搁置（2026-10-22）

- **结论**：整体搁置，按需立项。**工具链不是阻塞点**，模块集才是。
- **证据（本次复核）**：本机已有 `webkit2gtk-4.1`（Tauri 在 Linux 上的依赖之一），所以"跑不起来"
  不是理由；真正的阻塞是面板约 20 个系统模块只有 Windows 实现（vdd / vigem / vmouse / rtss /
  hwinfo(WMI) / elevation / 注册表自启 / dualsense elevated / shell 右键菜单），而 WebUI 已覆盖
  配置、配对与大部分监控。
- **重启判据**：用户提出 WebUI 覆盖不到的**具体**需求（那时单独立项，优先 QR 配对、实时监控
  （`nvidia-smi`/PipeWire 统计）、文件右键共享（KDE ServiceMenu 更自然），而不是整体移植面板）。


### 2.10 ✅ 通用 wlroots / X11 显示后端（低）— 2026-10-22 全部完成

- **背景**：目标是 **KDE + niri** 双环境。niri 那半边已落地（见下），只剩 sway/Hyprland 等
  wlroots 合成器的通用兜底没有后端。（现已全部落地，本节保留为历史记录。）
- **已完成（2026-10-22）**：niri 输出后端——`src/platform/linux/niri_ipc.{h,cpp}` 做会话判定、
  socket 发现（`NIRI_SOCKET` / `/run/user/<uid>/niri.*.sock` 探活）、20 s 失败冷却与有界执行；
  `src/platform/linux/display_device.cpp` 的 `query_outputs()` 当时分成 `query_kscreen_outputs()` /
  `query_niri_outputs()` 两个生产者（后续三轮又加了 Mutter / wlroots / RandR，共五个），
  模式/拓扑开关按会话分派到 `niri msg output <name> mode|on|off`。`niri msg` 无论请求是否被接受都 exit 0，所以写操作一律回读状态判定。
- **已完成（2026-10-22，第二轮）：X11（RandR）显示后端** ——
  `src/platform/linux/xrandr_display.{h,cpp}`（`session_supports_xrandr` / `query_state` /
  纯函数 `plan_for` / `apply`，apply 自带快照回滚）+ `display_device.cpp` 的
  `compositor_is_xrandr()` / `query_xrandr_outputs()` / `xrandr_change()`。
  裸 X11 会话（i3/openbox/bspwm…）因此有了分辨率、开关、主屏与**镜像**（两个 output 共用一个
  crtc）；`compositor_is_xrandr()` 排在 niri / Mutter / kscreen 之后，Wayland 会话不受影响。
  HDR 在 X11 上不存在色彩模式概念 → `set_hdr_states()` 明确拒绝并打一次性 warning。
  实测 `query_state()` 与本机 `xrandr --query` 逐字段一致；写路径在 XWayland 上无法真正生效
  （其 RandR 只读），真机 X11 会话未验证。详见 `LINUX_MIGRATION_REPORT.md` §6.21。
- **已完成（2026-10-22，第三轮）：wlroots（wlr-randr）显示后端** ——
  `src/platform/linux/wlr_randr.{h,cpp}`：`wlr-randr` 的列表解析（纯函数 `parse_state`）、
  `--mode` 规格与 millihertz 的往返（`mode_spec`）、请求到 argv 的构造（纯函数 `build_args`，
  输出名按 shell 规则转义）、有界执行（`run` 复用 `vdd_utils::run_logged`）以及"探测缓存 + 20 s
  冷却"的会话判定（`session_supports_wlr_randr`）。`display_device.cpp` 侧新增
  `compositor_is_wlr_randr()` / `query_wlr_randr_outputs()` / `wlr_randr_change()`，接入开关、
  模式、拓扑；主屏与 HDR 按协议能力显式跳过；镜像（一个 timing 两个 head）协议不支持 →
  `compositor_supports_replication()` 返回 false。
  **判定顺序**：niri → Mutter → wlroots → X11(RandR) → KScreen。wlroots 排在 RandR 之前是有意的：
  wlroots 会话里 XWayland 也会应答 RandR 读取，而真正拥有连接器的是 wlroots 的输出管理器。
  `--dryrun`（协议的 `test` 请求）已打通，但写路径目前只做"回读校验"，与另外三个后端一致。
  验证：解析/构造/millihertz 往返共 8 个单测（`tests/unit/test_wlr_randr.cpp`）；**用真源码在
  /tmp 编译出 wlr-randr**，在本机 KDE 会话下实测其失败分类（"compositor doesn't support
  wlr-output-management-unstable-v1"、exit 1；无合成器时 "failed to connect to display"）正是
  本后端的探测依据。本机没有任何 wlroots 合成器，**成功路径（读回真实 head、真正改模式）无法
  运行时验证**。详见 `LINUX_MIGRATION_REPORT.md` §6.22。
- **仍为已知边界**（非缺口，属合成器/协议能力）：
  1. **niri 无 HDR 控制**：IPC 不暴露 HDR 亮度/开关，`hdr_state_str` 恒空 → 客户端 HDR 请求被
     记录并跳过（`compositor_is_niri()` 分支），不会失败。niri 侧需上游先提供接口。
  2. **niri 与 wlroots 无主屏概念**：`output <name> priority` 一类命令/wlroots 协议字段都不存在，
     `ensure_primary` 请求被跳过并打一次性 warning。
  3. **缩放/位置未纳入**：`niri msg output <name> scale|position` 与 `wlr-randr --pos/--scale` 都可用，
     但 display_device 的拓扑模型只有"哪个输出开着"，没有布局坐标（Windows 侧也是 per-device 模式，
     不写布局）。
  4. **wlroots 无 HDR、无镜像**：协议里都没有对应字段/动词。
- **验收**：niri 会话下客户端分辨率请求能作用到目标输出（已在嵌套 niri 26.04 上验证 CLI 语法与
  JSON 结构；真实显示器上的端到端验证需要 niri 会话）。
- **注意**：一律先做能力探测，探测失败保持既有降级路径（不得影响 KDE 与非 KDE 现状）；单次探测
  有 1.5 s 上界，失败后有 20 s 冷却，niri 会话里由 `NIRI_SOCKET` 直接命中、不发探针。

### 2.11 ⏸ VAAPI 的 YUV 4:4:4——已评估，不启用（2026-10-22）

- **结论**：不启用。代码链路已备但走不到，且**本机驱动根本不提供编码入口**。
- **证据（本次复核）**：
  - 本机 VAAPI 驱动是 `/usr/lib/dri/nvidia_drv_video.so`（`libva-nvidia-driver`），**只实现解码**：
    `nm -D` 只导出 `__vaDriverInit_1_0`，`strings` 里 `NvEncodeAPICreateInstance|nvEncode|NvEncoder`
    命中 **0** 次 ⇒ 它不会暴露任何编码 entrypoint。
  - `src/video.cpp:1917-1924` 的 vaapi 条目第三对格式仍是 `AV_PIX_FMT_NONE, AV_PIX_FMT_NONE`
    （无 444），与文档记录一致；`get_va_profile()` 虽能把 `HEVC_REXT` 映射到 `Main444/Main444_10`，
    但探测会因驱动不支持而自然拒绝。
- **重启判据**：本机换成 Intel/AMD iGPU（或出现带编码的 VAAPI 驱动），且确有 HEVC 4:4:4 的保真
  需求；那时按 §6 那段做法补 444 格式 + 把 `va_t::set_frame()` 的 surface 导出从 2 层泛化到
  3 平面。


## 三、⛔ 本质不可移植（含原因与 Linux 对应物）

口径：Windows 树里有、Linux 侧**没有整条可替代的栈**（不是"换个 API 就能做"）。逐条给出
Windows 证据、不可移植原因与 Linux 现状——**能用替代路径覆盖功能面的不算缺口**，那类见 §五 与
§十三 B。共 **17 项**（2026-11-30 复核）。

| # | Windows 功能 | Windows 证据 | 不可移植原因 | Linux 现状 |
|---|---|---|---|---|
| 1 | Zako Direct 零拷贝借帧 | D3D11 共享纹理跨进程传帧 | 无 Linux 对等机制 | KMS 捕获直读 DRM plane，功能面已覆盖 |
| 2 | **WGC 窗口级捕获** | `src/platform/windows/display_wgc.cpp:447`（`Direct3D11CaptureFramePool` 可按窗口建帧池）→ X11 侧 `src/platform/linux/x11grab.cpp`（`resolve_window()` 按标题解析窗口并裁剪 root 区域，窗口移动/关闭返回 reinit）；Wayland 侧 `src/platform/linux/portal_display.cpp`（portal + PipeWire，源类型按 `capture_target` 选） | Windows Graphics Capture API / EWMH `_NET_CLIENT_LIST` + `_NET_WM_NAME` / ScreenCast portal | ⚠️ 部分：X11 可裁剪单窗口且已无头实测；Wayland 的 portal 链路各段已入库且有单测/集成测试，但 `Start` 需用户在 portal 选择框里手动选源，真实会话端到端仍待确认 |
| 3 | **ZakoVDD 驱动直供/密封通道** | `src/platform/windows/display_vdd.cpp:494`（共享纹理 + 密封通道，SYSTEM/登录前/HDR 下可采） | 驱动私有 IPC + 会话 0 模型 | VDD 只是真实 DRM connector（`src/display_device/vdd_utils.cpp:2915`），画面仍靠 kmsgrab，必须有用户会话 |
| 4 | RTX HDR / TrueHDR / DLSS NR | `cmake/compile_definitions/windows.cmake:204-219` + `src/platform/windows/image_enhancement/**` | RTX Video SDK + D3D11 计算着色器 | ❌ 未编译；Linux 采集设备 `supports_pre_encode_filter()` 恒 false（`src/platform/common.h:859`），配置项在串流时被剥离（`src/video.cpp:4531-4544`） |
| 5 | AMF 硬件编码 | `src/video.cpp:1339` | AMD Windows 运行时 | VAAPI（上游已有；N 卡不适用） |
| 6 | HLG 捕获源 → DV P8.4 | — | 内核 `HDR_OUTPUT_METADATA` UAPI 只定义 PQ/SDR | ⛔ 等内核演进；P8.1 已覆盖 DV 主流（§六） |
| 7 | ZakoVDD 硬件光标导出通道 | — | 驱动私有通道 | KMS 光标平面（合成器把光标渲染进捕获） |
| 8 | **nvprefs 驱动设置** | `cmake/compile_definitions/windows.cmake:77` | NVIDIA Windows 控制面板 API | ❌ 完全缺席：`/api/config` 无 `nvidia_vsync`，nvidia-drm modeset 属系统层 |
| 9 | **DS5 原生 HID 客户端 + 耳机/麦克风** | `cmake/compile_definitions/windows.cmake:191-195`（`ds5_native_client`、`ds5_pad_audio`） | 主机侧 PowerShell/.NET HID 工具链 + 私有音频面 | `src/platform/linux/input/inputtino.cpp:132-145` 明写没有 DS5 状态/音频触觉；Linux 的 DS5 只是 uhid 手柄（§2.7 的 sidecar 决策） |
| 10 | **虚拟麦克风 UAC1 + 虚拟 USB 设备** | `src/platform/windows/usbip_device_transport.h:54`（全树唯一的 `virtual_usb::transport` 实现） | Windows 驱动栈 | ❌ 无 transport；`src/virtual_usb/uac1_microphone.cpp` 编了模型但无投递端，`loopback_usbip_bridge` 无消费者（远程 USB 反向隧道另见 §2.2，那条是通的） |
| 11 | **空间音频 MAT 实况采集** | `cmake/dependencies/mat_capture.cmake:3-16`（`NOT WIN32` 直接 return） | Dolby Atmos over HDMI 的认证分片采集 | ❌ 源码不进 Linux 构建；`mat_live` 配置照常解析但恒空（§5.7） |
| 12 | **触摸键盘自动唤起** | `src/platform/windows/touch_keyboard_session.cpp`（仅 `windows.cmake:196-197` 收集） | Windows 任务栏注册表机制 | ❌ 无实现文件、配置也不隐藏；`nvhttp.cpp` 的 lease 在 `#ifdef _WIN32` 内 |
| 13 | 虚拟鼠标 UMDF 驱动 | `src/platform/windows/virtual_mouse.h:2-10` | Windows 驱动 | `src/platform/linux/input/inputtino.cpp:40-42` 空实现 |
| 14 | **GUI Panel/Agent 渲染 + launch splash 绘制 + text_context 观察者** | `gui_agent_supervisor.cpp` 仅 `windows.cmake:186`；Panel 是 Windows GUI agent | 桌面外壳组件 + UIA/InputPane | 状态机与 HTTP 路由在，但没有渲染者/观察者：launch splash 只发布状态，text_context 因 `gui_alive()` 恒 false 而 RTSP 不广告（`src/rtsp.cpp:1284`） |
| 15 | 崩溃 minidump / WER | `src/telemetry/crash_win.cpp` | Windows 错误报告 | `src/telemetry/crash_posix.cpp` 只有信号 + `/proc/self/maps`，无 minidump |
| 16 | 系统负载 / GPU 利用率 | `src/platform/windows/system_load_win.cpp`（PDH + DXGI） | Windows 性能计数器 | `src/system_load_stub.cpp` 恒返回空，`/api/system-load` 无数据 |
| 17 | 服务包装器 / UAC 提权 / Win 深色模式 / GFE 兼容 | — | Windows 平台概念 | systemd 用户服务 / 无此概念 ✅ |

---

## 四、有意保留的差异（决策记录，非缺口）

以下项经复核判定**保持现状**，理由记录在此，便于日后按需推翻：

- **空容器契约**：Linux 的 `get_current_*` 以"空集合 = 全部已启用输出"、setter 以"空 map = 无需处理
  （true）"为准；Windows 分别返回 `{}`/false。树内**没有调用方**传空集合查询，而 setter 的空 map
  语义被还原路径依赖（"没有要还原的" → 不能算失败）。改成 Windows 语义只会把无操作变成失败。
- **麦克风契约边界**：null samples → 0（Windows -1）、重复 init → 0（Windows -1）、返回字节数 2 B/帧
  （Windows 端点相关 4 B）、缓冲属性留服务端默认（Windows 显式 100 ms）。消费者 `stream.cpp` 只区分
  `==0`（丢帧计数）与 `<0`（重初始化）；改成 -1 反而会触发无意义的重初始化循环。
- **日志语言**：同一事件 Windows 中文 / Linux 英文。Linux 端整个日志面是英文，混语种更差；**面向用户
  的 UI 文案走托盘 i18n（中/英/日）**。日志字符串不参与行为或线协议契约。
- **"blank HDR toggle"**：Windows 在切换 HDR 前把新启用显示器先切到相反状态、等 2333 ms 再设最终值，
  是 Windows 显示栈（IDD/VDD）的"颜色发白"清理手段；Linux 的 VDD 是真实 DRM 连接器、无对应症状，
  移植只会给每次新启用显示器加 2.3 s 延迟。如实测出现同症状再补。
- **前台 exe 语义**：Linux 报 Wayland app class、Windows 报进程映像名（含 `.exe`）。Wayland 下没有
  等价的"进程映像名"来源（合成器只暴露 app_id/class），改成"猜进程名"会引入不可靠映射。
- **直方图估计器**：Linux 精确 1024 码直方图 vs Windows 256 bin 采样——语义一致、数值不同，Linux 更
  精确。
- **剪贴板线协议常量的跨语言同步**：C++ 侧已收敛到 `src/clipboard_bridge.h`（版本/kind/帧头/内联阈值/
  TTL），Rust agent（`clipboard.rs`）是权威参考且无法包含 C++ 头文件。为 5 个协议常量引入代码生成
  步骤不划算；C++ 镜像由 `tests/unit/test_clipboard_wire.cpp` 的编解码测试守住。
- **显示设置失败时的返回值**：合成器不可用时 display_device 保留 success 结果（Linux 上这是会话的持久
  属性，返回失败会让所有非 KDE 会话进入无法修复的 deferred-retry），但日志提到 warning 并明确
  "显示设置未被应用、串流按当前布局继续"。

---

## 五、上游新特性在 Linux 的缺口

上游 `ed415026`（并入本分支的 50 个提交）带来的新特性在 Linux 侧的现状。这些**不是 fork 的 Windows
增强**，而是上游自己的新功能。均已确认**不会破坏 Linux 构建**（共享层能编译，平台后端缺失处以
`#ifdef _WIN32` 门控或探测拒绝兜底）。

### 5.1 ○ PyroWave 编码后端仅 Windows（高）

- **现状**：共享层完整编译——`src/pyrowave/{types,config,capabilities,gpu_interop,packet,packetizer,
  dynamic_hdr,session,runtime}.cpp` 都在 `cmake/compile_definitions/common.cmake`，
  `tests/unit/test_pyrowave.cpp` 在 Linux 跑通。缺的是**平台后端**：
  `src/platform/windows/pyrowave/{cpu_encoder,gpu_encoder,transport}.cpp` 只在 `windows.cmake`；
  `video.cpp` 的 PyroWave 编码派发整块位于 `#ifdef _WIN32`。
- **Linux 行为**：共享脚手架编译、单测跑通，但 Linux 侧**不会协商到它**：RTSP 广告段整段在
  `#ifdef _WIN32` 内（`src/rtsp.cpp:1374`），共享编码派发里的 PyroWave 分支也在 `_WIN32` 内
  （`src/video.cpp:3215-3224`），编码器表里没有 Linux 的 PyroWave 条目。客户端若强行对
  experimental video format 发 ANNOUNCE，`pyrowave::is_server_runtime_available()` 为假会直接
  415 UNSUPPORTED MEDIA TYPE（`src/rtsp.cpp:1976-1980`），不会静默出坏流。
- **若要做**：Linux 需要 CPU 后端（x264/x265 软件编码 + 块级封装，`cpu_encoder.cpp` 无 D3D 依赖，
  是最可行的一块）与传输层（`transport.cpp` 的 socket/重建路径）。GPU 互操作（`gpu_interop.cpp`）
  在 Linux 需对应 CUDA/EGL 纹理导入。
- **工作量**：中-高（CPU 后端中）。**验收**：Linux 客户端协商 PyroWave 后能出画且 RS 重传生效。

### 5.2 ○ 动态 RS-FEC 已随共享层落地（已基本完成）

- **现状**：`src/streaming/fec.cpp`（动态 RS 保护 + 客户端覆盖）与 `src/streaming/bitrate.cpp`
  （会话码率预算，含音频/开销扣除与 FEC 折算）都在共享列表里，Linux 与 Windows 同源编译。
  `video.cpp::set_bitrate` 已对齐该预算模型——**Linux 的 FFmpeg avcodec 动态码率因此走统一的预算链路**。
- **剩余**：`perf_recorder`、`widget_http` 同样在共享列表（Linux 可用）。真正平台相关的是 NVENC 原生
  帧预算守卫（§5.3）。
- **验收**：Linux 客户端改码率时日志出现 `Applied video budget: total=... encoder=... FEC=...`。

### 5.3 ○ NVENC 帧预算守卫对 Linux 无意义（决策）

- **现状**：`src/nvenc/frame_budget.{h,cpp}` 是**纯函数**（无 SDK、无硬件访问），已加入
  `PLATFORM_TARGET_FILES` 以满足共享 `confighttp.cpp` 的链接需求。但**发布者**
  `publish_frame_budget_report()` 的调用点在 `src/nvenc/common_impl/nvenc_base.cpp`，而整个
  `src/nvenc/` 原生 SDK 路径（含 `common_impl/`）只在 Windows 编译。
- **Linux 行为**：`GET /api/config` 不含 `active_nvenc_frame_budget` 块——Linux 的 NVENC 是 FFmpeg
  的 `*_nvenc` 封装，不经过原生 SDK 的 `create_encoder()`，没有"配置预设 vs 有效预设"的概念。
  这是**正确行为**，不是缺口。
- **验收**：Linux `/api/config` 不出现该块，且不报错。

### 5.4 ⛔ DLSS NR / RTX HDR / Game Bar 小部件等（Windows 专有 SDK）

- **现状**：`sunshine_dlssnr_adapter` / `sunshine_rtx_video_adapter`
  （`cmake/dependencies/dlssnr_adapter.cmake`、`rtx_video_adapter.cmake`）与
  `src/platform/windows/image_enhancement/**` 全部 Windows-only；`src/widget_http.cpp` 共享层在 Linux
  编译，但其 UWP 端点骨架是 Windows 概念。
- **Linux 对应物**：图像增强在 Linux 无等价物（CUDA/Vulkan 自研滤波属独立大特性）；Game Bar 小部件与
  Windows 外壳绑定，无移植意义。

### 5.5 ○ "下线显示模式重映射"重构（已完成，无需跟进）

- **现状**：上游 `8b905e2c` 删除了 `src/display_device/parsed_config.cpp` 的
  `remap_display_modes_if_needed()` 与配置键 `display_mode_remapping`。已核实全树无残留引用，
  Linux 的 `explicit_vdd` 分支（`ZAKO_DEVICE_ID`/`ZAKO_NAME`）完好保留。
- **验收**：Linux 客户端指定虚拟屏仍走 VDD 目标。

### 5.6 ⏸ DualSense 触觉链在 Linux 无投递端（2026-11-11 上游同步引入）

- **上游**：#1186 保留 actuator 模式与控制状态、#1187 不阻塞轮询、#1192 IR v2 可选增强、
  #1199/#1224 authored evidence 与弱触回召。consumer 在**共享层**：`src/stream.cpp:1506-1507`
  按 `ML_FF_DS5_HAPTICS_IR_V2` 决定是否发 authored IR，`src/haptics/{authored_ir,authored_ir_extended,
  legacy_rumble,wire}.{h,cpp}` 全在 `cmake/sources/host.cmake`，Linux 同样编译，
  `authored_ir_extended_unit_tests` 在 Linux 通过。
- **Linux 断点**：`src/platform/linux/input/inputtino.cpp:131` 的 `gamepad_is_ds5()`
  硬编码 `return false`（同文件 `gamepad_has_ds5_audio_haptics()` 亦然），所以共享层永远认为
  Linux 上没有 DS5，`sends_authored_ir` 恒 false。这不是疏忽而是能力缺失：
  `third-party/inputtino/include/inputtino/input.hpp:378-455` 的 `PS5Joypad` 只有
  `set_on_rumble` / `set_on_led` / `set_on_trigger_effect` / `place_finger` / `set_motion` /
  `set_battery`，**没有** actuator PCM 或 haptics 状态接口。
- **本分支与上游一致的部分**：`inputtino_gamepad.cpp:46` 确实会造 `PS5Joypad`
  （054C:0CE6），DS5 的触控板、运动、电池、扳机效果、LED 都在用——缺的只是"音频触觉"这一路。
- **2026-11-19 上游同步后的重判**：`#1186`~`#1224` 那批触觉工作在上游 `d4508310` 里已经长成
  共享层 `src/ds5/*`（`haptics_wire.h`、`rumble_shape.h`、`arrival_policy.h`、`button_map.h`、
  `touchpad_mapper.h`、`tuning_profile.cpp`、`tuning_runtime.h`），并且
  `src/haptics/authored_ir.cpp` 在 `cmake/sources/host.cmake` 里 → **Linux 已经有 authored-IR 的
  分析侧**（`authored_ir_extended_unit_tests` 在 Linux 跑绿）。缺的仍然只有投递端，
  而且上游把这条缺口写成了显式能力位：`src/ds5/tuning_runtime.h:171 native_path_compiled()` 在
  非 Windows 返回 false，`key_implemented()` 因此只放行 analysis 键（band/gate/IR/rumble 时序），
  其余 native 键在调参页显示 UNAVAILABLE。**这是上游设计好的降级，不是本分支的缺陷。**
  本分支仍保持 `src/platform/linux/input/inputtino.cpp:131 gamepad_is_ds5()` 返回 false。
- **重启判据**：inputtino（或我们自己写的 uhid 写端）能发出 DualSense actuator PCM（48 kHz
  stereo S16LE，240 帧内）时，把 `gamepad_is_ds5` 改成按 `joypad` 的 `variant` 判定、把
  `gamepad_has_ds5_audio_haptics` 改成按能力位判定，即可让共享层自然打开。
- **验收**：Linux 客户端（Moonlight 支持 DS5 haptics IR v2 的版本）协商后，日志出现
  authored IR 会话，且虚拟 DualSense 的 actuator 有实际输出。

### 5.7 ⏸ Dolby MAT 实况采集仅 Windows（2026-11-11 上游同步引入）

- **上游**：#1177 新增 `src/spatial_audio/*`（`mat_compat.h`、`mat_capture_protocol.h`、
  `encoded_audio_source.h`、`mat_auto_source.h`…）、`src/spatial_transport/*`，并在
  `src/rtsp.cpp` 里按 `config::audio.mat_live` 广告 `x-ss-audio.mat-live:*`；#1221 把采集助手打进
  安装包并由 MAT 开关启动。
- **Linux 行为**：`src/spatial_transport/mat_live_session.h:25-45` 的 `prepare_live()` 整体在
  `#if defined(_WIN32)` 内，**非 Windows 直接 `return {}`** → `session.mat_live` 恒空 →
  RTSP 不广告该能力，客户端走原有音频路径。`config::audio.mat_live` 默认 `false`
  （`src/config.cpp:535`），启动助手的 `mat_capture_process.start()` 也在 `src/main.cpp` 的
  Windows 分支里。属**正确降级**，不是坏行为。
- **为什么不可移植**：MAT（Dolby Atmos over HDMI）在 Linux 没有等价的"内嵌 PCM 直通 + 认证分片"
  采集端；PipeWire 能拿到的是已解码音频，`MatLiveCrypto`/分片协议要的正是编码流。
- **重启判据**：出现 Linux 侧的 MAT/Atmos 编码流采集端（例如从 HDMI HBR 直通里抓 eARC 帧，或
  ALSA 提供 `MAT` IEC61937 完整帧）时再谈；届时只需实现 `EncodedAudioSource` 的一个 Linux 子类。

---

## 六、仍未完成（诚实清单，2026-11-30 复核）

1. **HLG 域分析源**（2026-11-30 已补）：分析器按 `frame.transfer` 走 ARIB STD-B67 反 OETF +
   BT.2100 OOTF，直方图仍在 PQ 域，`analysis_max_nits` 对 HLG 取 `min(显示峰值,10000)`；HLG 会话
   的 HDR Vivid 与 DV P8.4 门控随之放开（硬件 hwframe 回读路径仍只走 PQ）；
   本机（PQ + NVIDIA）也无法端到端验证。
2. **显示后端的剩余边界**（§2.10）：五个后端都已落地（kscreen / Mutter / niri / wlr-randr /
   RandR）。仍缺的只有两处协议级空白，且都不在 Linux 侧可控范围内：niri 没有 HDR 与主屏接口
   （显式跳过），wlr-output-management 没有映射到输出的 API（同样显式跳过）。
3. **DisplayID 扩展块（中，可选）**：> 655.35 MHz 的模式（3440x1440@120/144、3840x2160@90/120/144）
   目前只能明确拒绝。要真正支持，需要在 EDID 里追加 DisplayID 扩展块（24 位像素时钟），并让 base
   block 的首选 DTD 退回一个可行模式、由会话显式切到该模式；成败取决于内核 DRM 与 KWin 是否把
   DisplayID timing 纳入模式表，需实机验证。
4. **合成器未重探测 EDID 改写的可能**（低）：若实机出现"模式可行但始终未生效"，即为此因。
5. **客户端→主机的 UDP 数据面走隧道时可能整段丢失**（环境类，不是代码缺口，2026-11-19 现场）：
   症状是 RTSP 六步全 200、`CLIENT CONNECTED`、鼠标事件正常，却在 10s 后两条
   `Error: Initial Ping Timeout [src/stream.cpp:4553:recv_ping]`，全天日志没有任何 `Received ping`。
   判别三步：①`grep "Received ping"` 有没有（没有 = 一个 UDP 包都没到，不是 payload 不匹配）；
   ②`endpoint_auto_refresh ... probes_received=0`（#1227 的探针也没到，佐证）；
   ③对照 `sunshine.log.1` 里成功那次的 `Control peer address` 落在哪个 `tunN`，与本次比对。
   本次现场：客户端走 EasyTier `misonomika`（`tun0`，`private_mode=true`、只有 `tcp://` peer），
   ICMP 28–30 ms 通、TCP 控制面通（且 47984/47989/48010 的日志对端被写成主机自己的隧道地址，
   说明这几条 TCP 是被本机代理接住再本地连进来的），唯独 47998/48001 的 UDP 零到达；
   同一客户端当天上午走另一张网 `QiE2035`（`tun1`）时 `Received ping` 正常。
   结论：主机侧（绑 `0.0.0.0`、按 session id 匹配、防火墙全 inactive）无需改动，换传输路径即可验证。
6. **C 类"配置在但静默失效"**（§十三 C，共 9 处）：不是协议缺口而是体验债——图像增强 API 返回
   空 catalog、`pre_encode_filter` 串流时被剥离、`mat_live`/`usb_wired`/`nvidia_vsync`/触屏键盘
   可设无效、DS5 原生键在调参页 UNAVAILABLE、doctor 四项空、`/api/system-load` 空。

---

## 七、2026-10-22 上游同步新引入的缺口

同步点：`ed415026` → `7a0995e2`（33 个提交，403 文件，+29538/−12656）。本节只记录**本次同步带来
的新缺口**；连同 §一/§二 一起才构成完整待办。

### 7.1 ✅ 管线帧率的"源更新"段（KMS 路径已接上，2026-10-22）

**上游机制**：`src/streaming/perf_recorder.{cpp,h}` + `src/streaming/frame_rate_tracker.h`
（`capture_source_kind_e` 与 `capture_source_counter_t`）。平台钩子是
`platf::display_t::frame_rate_source()`（`src/platform/common.h:685`，默认返回空指针），
Windows 三个后端 override 它（`display.h`、`display_vdd.cpp:1453`、`display_wgc.cpp:447`）。

**已做**：`src/platform/linux/kmsgrab.cpp` 的 `display_t` 现在也 override：

- 新增枚举值 `capture_source_kind_e::drm_fb_flips`（JSON 里就是 `"drm_fb_flips"`，映射在
  `src/streaming/perf_recorder.cpp:300`）。这是纯增量，Windows 侧不受影响（switch 有 `default`）。
- `refresh()` 每次读到 `plane->fb_id` 后调用 `observe_scanout(fb_id)`：**扫描出的帧缓冲变了**
  才记一帧。语义与 DXGI present / WGC arrival 一致——静态桌面记 0，这才是这个指标要抓的
  "上游没出新帧"场景。注意 kmsgrab 的捕获循环是**按串流帧率定速**的：屏幕冻住时 `capture` 段
  照样报 60 fps，所以源段和捕获段不是同一个数，接上它是有意义的。
- 驱动的 vblank 计数器两条路都试过，**NVIDIA 全不支持**（实测 `errno=95 EOPNOTSUPP`）：
  `drmCrtcGetSequence`（`/dev/dri/card1` 上直接返回 −1）、`drmWaitVBlank`
  （`DRM_VBLANK_RELATIVE` 同 errno）。所以没有把"绝对刷新率"当源速率——那在主力卡上恒为空。
- 无权限时 `drmModeGetPlane` 会返回 `fb_id=0`，此时直接跳过，不产生错误的 0 帧；有权限时它读的
  就是捕获本身依赖的那个值（`fb_id` 为 0 时 `refresh()` 本来就会 `timeout`），所以"能被这个
  生产者看到"的前提与"能捕获"完全等价。

**另外两个 Linux 后端为什么不接**：

- `wlgrab.cpp`（`wlr-export-dmabuf`）：`dmabuf_t::listen()` 是**一帧一请求**，捕获循环每轮发一次
  请求等一帧，源速率与捕获速率恒等，单独记一列只会误导。合成器侧的 `wp_presentation` 反馈需要
  我们自己持有 `wl_surface`，screencopy 客户端拿不到。
- `x11grab.cpp`：定时 `XShmGetImage` 轮询，没有 damage 事件接入（未用 XDamage），同样没有独立
  信号源。

**验收**：`tests/unit/test_perf_frame_rates.cpp` 的 `ReportsDrmFbFlipsAsTheSourceKind` 覆盖
枚举→JSON 映射与"144 次翻转 / 60 次捕获"的分离；真实 KMS 会话下 `/api/perf/current` 的
`source_kind` 应为 `drm_fb_flips`（需要带能力的二进制 + 活动会话，headless 环境无法复现）。

### 7.2 ✅ 依赖外网的单元测试（上游已自行摘出 ctest 门禁，2026-10-22 复核）

- `DownloadFileTests/DownloadFileTest.Run/1` 访问
  `https://httpbin.org/redirect-to?url=/base64/aGVsbG8h`。离线机器必失败，与本仓代码无关。
- **上游已经把这条路从 ctest 门禁里摘掉了**：`tests/CMakeLists.txt:613-618` 注册的
  `test_sunshine` 用例带 `--gtest_filter=-DownloadFileTests/*`，注释写明该参数组 "report on a
  third party's uptime rather than on this repository"，用例留在二进制里，改
  `http::download_file` 时可手动跑。
- 因此 `ctest` 不会因它变红，只有直接跑二进制才看得到失败。**无需动作**，更不要改产品代码。
- 上游 `c211d711`（#1176 测试清理）把这两个用例从 `tests/unit/test_httpcommon.cpp` 里删除，并从
  `tests/CMakeLists.txt` 的过滤参数里摘掉——本仓并入后二进制里不再有 `DownloadFileTests`，§7.2
  彻底了结。

### 7.3 ✅ 依赖系统已安装资产的单元测试（2026-10-22 修复）

- `tests/unit/test_crypto.cpp` 的
  `NvhttpApps.StreamsLargeAssetOverTlsAndPreservesNotFoundAndBadArguments` 断言"未知 appid →
  404"。但 `DEFAULT_APP_IMAGE_PATH` 是 `SUNSHINE_ASSETS_DIR "/box.png"`（`src/process.cpp:52`），
  编译期就定成本机安装前缀的绝对路径 `/usr/share/sunshine/box.png`；本机装过包，该文件存在 →
  实际返回 200 并把 box.png 流出。（曾用用户命名空间 `unshare -rm` 把空目录 bind-mount 到
  `/usr/share/sunshine` 验证：该断言是环境假设，不是移植回归。）
- **已修**：用例先探一次编译期默认资产是否存在（`fs::exists(fs::path(SUNSHINE_ASSETS_DIR) /
  "box.png")`），据此决定未知 appid 期望 200 还是 404；同时把真正要守的性质补强为"响应**永远不是**
  请求里那个 app 自己的图"——期望 200 时断言 body 长度小于请求的 65 MiB 资产。两种环境都通过，
  断言没有被削弱成恒真（`tests/unit/test_crypto.cpp:376-395`）。
- 结果：`test_sunshine` 805 例 / 792 通过 / 12 跳过 / 1 失败，剩下的就是 §7.2 那条被 ctest
  过滤掉的 httpbin 用例。

### 7.4 `SetUpTestSuite` 失败（EncoderTest）——权限，不是缺口

这个失败从移植第一天起就在（`AGENTS.md` 的构建基线亦记为 headless 现象），本轮查清了根因。
上游 `c211d711`（#1176 测试清理）删掉 `tests/unit/test_audio.cpp` 与 `test_mouse.cpp` 之后，原先
并列的 `Configurations/AudioTest`、`MouseInputs/MouseHIDTest` 两个夹具已不存在，只剩
`EncoderVariants/EncoderTest`。

- 报错点在 `tests/tests_common.h:18` 与 `:23` 的 `ASSERT_TRUE(platf_deinit)`：`platf::init()`
  返回 `nullptr`（`src/platform/linux/misc.cpp:1092-1095`，没有任何采集后端自检通过）。用例体
  本身是优雅跳过的，只有夹具断言报错。
- 根因是**能力**：KMS 自检走到 `src/platform/linux/kmsgrab.cpp:1837` 的
  `if (!fb->handles[0])`——取 DRM framebuffer 的 GEM handle 需要 `cap_sys_admin`。已核对本机
  `/usr/bin/sunshine-*` 带 `cap_dac_override,cap_dac_read_search,cap_sys_ptrace,cap_sys_admin=p`
  （`packaging/arch-local/sunshine-foundation.install` 的 `do_setcap()` 打上），而
  `build/tests/test_sunshine` **没有能力** → 该分支 `break` → `display_names` 为空 → init 失败。
- 设备权限不是原因：`/dev/dri/card1`、`/dev/dri/renderD128`、`/dev/uinput` 在当前用户下都能
  `O_RDWR` 打开（已实测）；`strace` 也确认测试进程确实打开了 `card1` 与 `renderD128`，之后才因
  拿不到 fb handle 放弃。
- **结论**：给测试二进制加上能力即会通过。不要改动上游夹具把它变成 skip——那会在 Windows CI 上
  掩盖真实的 `platf::init()` 失败。`ctest` 的 `test_sunshine` 因此仍报红，属预期。

### 7.5 已随本次同步自动继承（无需后续动作，记录以免误判为缺口）

- **HTTP 传输替换**：Simple-Web-Server → 自带 Beast 实现（`src/http/{types,server,client,
  tls_trust}.{h,cpp}`，`cmake/targets/beast_http.cmake` 建 `sunshine_http` 静态库）。本仓 24 个
  include 点、AUR PKGBUILD 的 `source=`/`prepare()`、`third-party/Simple-Web-Server` 子模块与
  工作区残留目录已全部清掉。`web::StatusCode` 的枚举名与旧 SimpleWeb 不同（`not_found` 等），
  本仓 Linux-only 文件已随合并改到位。
- **confighttp 拆分**：`src/confighttp.cpp` 4270 行 → 171 行，逻辑进 `src/confighttp/` 24 个文件；
  `saveVddSettings` 上移为 `display_device::vdd_settings::save()`（`src/display_device/vdd_settings.cpp`，
  已在 `cmake/sources/host.cmake:32`，Linux 也编）。
- **去门控重新打回**：`/api/vdd/status`（`src/confighttp/diagnostics.cpp:420-422`）与
  `/api/runtime/hdr` 的 `available`（`src/confighttp/runtime.cpp:121`）上游仍是 `#ifdef _WIN32`，
  本仓保留跨平台版本（冲突已手工解决）。
- **text_context 门控**：`notify_gui_alive` 扩到 6 参数（input_pane/uia/agent_present/observer_active/
  generation/agent_id）。Linux 无 GUI agent 上报，`gui_alive()` 恒 false，行为不变。
- **笔 barrel roll**：共享层（`src/pen_barrel_roll.h`、`pen_input_t::barrelRoll`）到位；inputtino 的
  `place_tool()` 没有 barrel roll 参数，Linux 平台端无处落地，`src/rtsp.cpp` 的
  `x-ss-general.penBarrelRoll` 广告也仍被 `#ifdef _WIN32` 挡住——客户端不会协商到，行为正确。
- **AMF 两个提交**（AMF 积压输出、AMD HEVC GOP）：`src/amf/*` 只在
  `cmake/compile_definitions/windows.cmake:118-137` 编译；新增的 `amd_hevc_gop_size` 配置键走共享层。
- **仓库根整理**：`assets/brand/`、`assets/installer/`、`scripts/vite/`、`docs/{readme,en,zh-CN}/`
  已就位；`cmake/packaging/linux.cmake` 自动指向 `assets/brand/sunshine.svg`，本仓额外安装的
  `logo-sunshine-*.png` 规则保留。

### 7.6 ✅ 显示后端判定顺序（工程质量，2026-10-22）

五条显示后端（kscreen / niri / Mutter / wlroots / RandR）里，有两条会在**不属于它**的会话里应答：
XWayland 在每一个 Wayland 会话里都应答 RandR 读，KScreen 只要 `kscreen-doctor` 存在就应答。因此
"先问谁"本身就是契约，`display_device.cpp` 里四个匿名 namespace 的 `compositor_is_*()` 助手
却把它藏在调用图里，无法单测。

**已抽成 `src/platform/linux/display_backend.h`**：header-only 的
`platf::select_display_backend(supported)` 按 `niri → mutter → wlr_randr → xrandr → kscreen`
依次问谓词，第一个举手即答案、之后的谓词一次都不调用（探测不白花；wlroots 的探测可能真的去跑
一次 `wlr-randr`）。`compositor_is_*()` 与 `query_outputs()` 的派发都改为经由
`selected_backend()`，逐次探测成本与改前完全相同；顺序理由逐条写在头文件里。
`tests/unit/test_display_backend.cpp` 7 例用假谓词钉死顺序（含"wlroots 必须赢过 XWayland 镜像"
与"探测在胜者处停止"），无需任何合成器。

### 7.7 ✅ 上游 Linux 触控语义偏差（2026-10-22，用户报告触发，非同步缺口）

用户报"多点触控好像有问题"。`src/platform/linux/input/inputtino_touch.cpp` 与上游逐字相同，
所以这不是本分支的移植回归，而是**上游 Linux 路径与 Windows 语义不一致**：客户端事件被直接当成
设备调用（`HOVER/DOWN/MOVE` → `place_finger`，`UP/CANCEL/HOVER_LEAVE` → `release_finger`），
`CANCEL_ALL` 只有一行 `// TODO`。

| 偏差 | 后果 |
|---|---|
| `CANCEL_ALL` 未处理 | 客户端取消手势后主机仍按着旧触点，下一根手指被当成第三根——捏合/双指滚动错乱 |
| `HOVER` 当成触点（`pressureOrDistance` 是"距离"却当压力写） | 支持 hover 的客户端留下幻影触点 |
| `LI_ROT_UNKNOWN`(65535) 与零压力不设缺省 | 每个触点自称横躺 90°、压力 0 |

**已修**：纯逻辑抽到 header-only 的 `src/platform/linux/input/touch_plan.h`
（`plan_for()` / `orientation_for()` / `pressure_for()` / `known_event()`），
`inputtino_touch.cpp` 执行动作并维护**每客户端**的 `active_touch_pointers`（`client_input_raw_t`
新增字段；设备是 MT-B 有状态的，只有客户端知道哪些 pointer 按着）。补了 Windows 有而上游 Linux
缺的两件事：未知事件类型打警告、触点表溢出（>16）时先取消全部再安置新触点。
`tests/unit/test_touch_plan.cpp` 14 例覆盖上述全部路径，不碰 uinput。

### 7.8 ✅ KWin 虚拟触屏的输出归属（2026-10-22 用户报告触发；2026-11-21 补上对象就绪等待，`da7ba028`）

§7.7 修好事件语义后用户仍报"什么都点不动"。这一轮证据链指向**合成器**而不是我们的事件：

| 证据 | 结论 |
|---|---|
| `/tmp/touchprobe` 直接注入合成设备，`libinput debug-events` 显示 `TOUCH_DOWN/MOTION/UP` 正常 | 内核到 libinput 这一段是好的 |
| XWayland 的指针在注入后跟着动 | libinput 已被消费 |
| 自写 Wayland 客户端（xdpyinfo 式的 `wlobserve`）绑 `wl_touch` 并全屏，注入后**收不到任何 `wl_touch` 事件** | 事件在 KWin 的投递决策里被丢掉 |

根因在 KWin 的源码里（`src/backends/libinput/connection.cpp`）：

- `applyScreenToDevice()` 给每个触屏设备猜一个 output：先按物理尺寸匹配，**猜不到就落到内屏**，
  内屏也没有才落到第一个 output。笔记本上"内屏"往往正是我们**没有**在串流、而且被禁用的那块。
- `LIBINPUT_EVENT_TOUCH_DOWN` 分支在 `device->output()` 为空时直接丢弃，只留一行
  "Touch down received for device with no output assigned"。
- 即使有 output，`mapToWorkspace=false` 会把 0..1 坐标限制在**单个** output 内。

Windows 没有这两层：绝对触控天然覆盖整个虚拟桌面。于是本分支加了
`src/platform/linux/kwin_input_device.{h,cpp}`：在触屏设备创建后、以及每次显示配置变更后（虚拟屏
出现、物理屏退场），通过 `org.kde.KWin.InputDevice` 的 D-Bus 属性设

- `outputName` —— 优先取正在串流的连接器，否则取任一 enabled 输出（有 `mapToWorkspace` 时
  这个名字只用于让 `device->output()` 非空，位置仍按工作区计算）；
- `mapToWorkspace = true` —— 与 Windows 的"绝对触控覆盖整个虚拟桌面"对齐。

全部 best-effort：没有 KWin、没有会话总线、旧版 KWin 不认这个属性，都只是跳过，不影响会话。

**验证**：`tests/unit/test_kwin_input_device.cpp` 7 例覆盖判定与匹配（含"笔设备不能被误配"），
外加 1 个 live 冒烟用例——在本机真有 `event30` 时读 /sys、问总线、写属性并断言成功（回读
`outputName="DP-2"`）；真机确认设置前收不到触控、设置后立即可用。但该 live 用例依赖"设备节点
此刻已被 KWin 发布"，它通过**不能**证明运行时一定成功——见下面的已知缺陷。

**⚠ 已知缺陷（2026-11-19 现场发现，未修）**：对象路径是按**内核事件节点猜**的
（`src/platform/linux/kwin_input_device.cpp:178` 的 `"/org/kde/KWin/InputDevice/" + event_node`），
而 KWin 要等 libinput 报 `deviceAdded` 之后才发布这个对象。设备刚被 inputtino 建出来的那一刻对象
往往还不存在，于是 apply 静默失败：

```
13:01:17.809 Debug: KWin touch mapping: could not configure event31:
             mapToWorkspace: No such object path '/org/kde/KWin/InputDevice/event31'
```

（同一时刻 `busctl --user tree org.kde.KWin` 只列到 `event0`…`event30`——`event30` 还是上一次
会话留下的旧对象，说明这张表由 KWin 自己维护、与 `/sys/class/input` 无强绑定。）
后果：该会话的触屏没有输出归属，KWin 按 `device->output()` 为空直接丢弃 `TOUCH_DOWN`，症状与
本节开头那条一样，而且**只有一行 debug，用户看不到任何报错**。
修法两条：①对象不存在时按短间隔重试若干次（或订阅 KWin 的设备增删信号），而不是一次失败就放弃；
②`find_event_nodes()` 不要只按 `/sys/class/input` 的设备名匹配，应改为先问 KWin 自己发布的设备
列表再拿 `sysName` 对照，彻底去掉"猜路径"。

**边界**：属性不写进 `kwinrc`，KWin 重启后会回到猜测值，直到下一次会话或显示配置变更重新设置；
非 KDE 合成器没有这个 API（niri / wlroots / X11 走各自的绝对坐标路径，未观察到同类问题）；
笔设备不在此列（KWin 对 tablet 的映射不同，真机未复现问题）。

**诚实边界**：本机没有 Moonlight 客户端可做端到端手势验证（uinput 节点是 `0600 root:root`，
合成器靠 logind `TakeDevice` 打开，探针只能证明设备声明了 BTN_TOUCH + `INPUT_PROP_DIRECT` +
16 槽位）。真机两指手势的确认在用户侧。

**2026-11-21 已修**（`da7ba028`，`src/platform/linux/kwin_input_device.{h,cpp}`）：

- 不再猜路径：`resolve_object_path()` 先试 `<event node>`，失败后枚举
  `/org/kde/KWin/InputDevice` 的子对象、用 `sysName` 属性对照（`nodes_from_introspection()`
  解析 `Introspect` 回复，纯函数、有单测）。
- 对象尚未发布时按 2 s / 50 ms 预算重试（`kObjectWaitBudget`、`kObjectWaitStep`），
  写入被明确拒绝则不重试；`map_state_e { applied, object_missing, refused }` 区分三种结果。
- 预算耗尽仍无对象时打 **warning**，不再只有一行 debug。

验证：`tests/unit/test_kwin_input_device.cpp` 增两例（正常解析、畸形 XML 返回空），
`KwinInputDevice*` 10 例 9 通过 1 跳过（`LiveAppliesToARealDevice` 需真实串流）；
`test_sunshine` 基线不变。KDE 真机手势确认仍在用户侧。

---

## 八、2026-11-11 上游同步（`0219abe2..6d41627e`，25 个提交）

同步点：`6d41627e`（`feat(endpoint): support authenticated UDP endpoint refresh (#1227)`），
252 文件 / +18947 −2168。本节只记录**这次同步里与 Linux 有关**的结论。

### 8.1 ✅ 冲突解决（5 个文件）

- `src/display_device/vdd_utils.cpp`：上游在 Windows 半边内联了 `get_client_physical_size()` 的
  `size_map` 并新增 `"huge"`、把 `"large"` 改成 40.7×22.9；本分支早已把该表抽成共享的
  `client_physical_size_for_class()`，因此删掉上游内联副本、把两个新数值并入共享表。
  WebUI 侧上游仍只暴露 small/medium/large（`views/Pin.vue`），本分支保持"只加后端映射"以免
  出现上游没有的 UI 选项。
- `src/display_device/session.{h,cpp}`：上游独立引入了 `current_vdd_identifier` +
  `current_vdd_device_id`，注释写明「friendly names cannot establish ownership」——与本分支
  review 修复里的 `current_vdd_owner_id` 是同一语义。取上游的两字段模型，删掉本分支那个；
  共享↔独占切换的重建由上游 `identity_changed` 逻辑接管，本分支原来的
  `if (reuse_vdd && !hdr_capabilities_changed)` 分支随之删除。
- `src/confighttp/diagnostics.cpp`：并集——注册上游新的 `/api/mat/status`，保留本分支
  「`/api/vdd/status` 去门控」的实现（上游仍是 Windows-only）。
- `src/main.cpp`：MAT 采集头留在 `#ifdef _WIN32` 块内，非 Windows 半边保留 `clipboard_host.h`。
- `tests/unit/test_config_runtime.cpp`：上游只写了 Windows 桩（`VDD_NAME`/`ZAKO_NAME`/
  `enum_available_devices_checked`），Linux 半边的 `parsed_config.cpp` 还要
  `find_one_of_the_available_devices()`，补 `#else` 桩（Windows 分支字节不变）。

### 8.2 ✅ OpenSSL 4 适配（工具链变化，非上游引入）

本机 OpenSSL 于 2026-10-24 升到 **4.1.0**，`src/crypto.cpp` 因此编不过、两个 beast TLS 用例也红了：

- `ASN1_BIT_STRING` 变不完整类型 → `signature()` 改用 `ASN1_STRING_get0_data/_length`。
- `X509_get_subject_name()` 返回 `const X509_NAME *` → 自建 `X509_NAME` 再
  `X509_set_subject_name/issuer_name`。
- **CN 回退被彻底移除**（`openssl verify -verify_hostname localhost` 对 CN-only 自签证书报
  `error 62 … hostname mismatch`，只比链则 OK）→ `gen_creds()` 在 CN 形如主机名时补
  `subjectAltName: DNS:<cn>`。注意 SAN 必须是 GeneralNames 序列，直接用
  `X509_EXTENSION_create_by_NID(..., IA5STRING)` 会产出畸形证书
  （`ossl_x509v3_cache_extensions:invalid certificate`）。
- 副作用：`BeastHttp.ClientVerifiesTlsHostnameAndUsesExplicitTrustAnchors` 与
  `…CaClientCertificatePolicyAndServerHostnameVerificationWorkTogether` 恢复通过——它们此前红
  正是因为证书没有 SAN。

### 8.3 ✅ Boost 组件 target 兜底

上游新测试 `vdd_mode_list_unit_tests` 链接 `Boost::optional`，而 Arch 的 Boost CONFIG 包未请求该
组件时不导出 target → `cmake/dependencies/Boost_Sunshine.cmake` 里补上与本分支早先给
`Boost::format` 加的同形 imported-target 兜底。

### 8.4 本次同步带来的新缺口

只有 §5.6（DS5 触觉投递端）与 §5.7（MAT 实况采集）两项，均为**平台能力缺失**、当前行为是优雅降级。
其余上游新特性在 Linux 侧已自动落地：`#1227` 的认证 UDP endpoint refresh（随
`third-party/moonlight-common-c` `a7895e84` 到位，`endpoint_refresh` 测试在 Linux 通过）、
`#1206` 向客户端上报会话锁定状态、`#1205` HDR 校准隔离与锁屏重连恢复、`#1188` DPI 改向当前采集
（Linux 侧目标是 kmsgrab/wlgrab 的 `display_t`，逻辑在共享层）、`#1207` 的 `huge` 设备尺寸。

---

## 九、2026-11-19 上游同步（`6d41627e..d4508310`，76 个提交）

规模：**76 提交 / 1617 文件 / +231375 −43620**；三个子模块前进
`sunshine-control-panel` `4104f9f2`→`6867f53f`、`build-deps` `8e569811`→`1b6a3546`、
`moonlight-common-c` `a7895e84`→`61dcbc33`。合并提交 `94a370bb`，14 个冲突的逐条解法写在
commit body 里（要点：`src/crypto.cpp` 整体取上游——上游 `260f07a6` 自己做了 OpenSSL 4 适配，
我们那套 SAN 构造退场；`tests/unit/test_config_runtime.cpp` 取上游 257 行无桩版，我们 118 行
Linux 桩不再需要；`src/confighttp/diagnostics.cpp` 只把上游的 `/api/usbip-root/*` 与 usbip helper
关进 `#ifdef _WIN32`，`getVddStatus()` 与 `/api/vdd/status` 保持跨平台；`vdd_utils.cpp` 的 Windows
半边补出三参 `wait_for_mode_publication()` 以匹配共享调用点）。

### §9.1 新构建前置条件（Linux 从零构建会撞上，已写入 AGENTS.md）

1. **web UI 需要一个 sibling 检出**：`cmake/targets/web_ui.cmake:33` 把 `FOUNDATION_UI_DIR` 默认指向
   `${PROJECT_SOURCE_DIR}/../ds5-ui-m3e`，control-panel 子模块 `package.json:48` 写死
   `"foundation-ui": "file:../ds5-ui-m3e"`；上游 CI（`.github/workflows/main.yml:264-275`）把
   `AlkaidLab/foundation-ui` 按 `scripts/ci/foundation-ui.sha`（`b7a03fd3`）检出到
   `$GITHUB_WORKSPACE/../ds5-ui-m3e` 再 `npm ci`。缺它时 `ninja` 直接报
   `'…/ds5-ui-m3e/package.json', needed by 'web-ui.stamp', missing`。
2. **`Boost::random` 也是 header-only 依赖**：上游 `pairing_pending_unit_tests` 链接它，Arch 的 Boost
   CONFIG 包在未请求该组件时不导出 target → 我们把 `cmake/dependencies/Boost_Sunshine.cmake` 的兜底
   扩成 `foreach(_boost_header_only format optional random)`（原先只有 format/optional）。
3. **`build-deps` 只能是稀疏部分克隆**：该仓库 fs 上是 1.78GB 的 `pack`，完整 `fetch` 每次都被
   重置（`curl 35 Recv failure` / `SSL_read … unexpected eof`）；可行路径是
   `git fetch --depth=1 --filter=blob:none origin dist` + `promisor/partialclonefilter=blob:none`
   + `core.sparseCheckout` 只留 `dist/Linux-x86_64/`，再 `git checkout 1b6a3546`。

### §9.2 本分支在共享代码上必须补的三处（Linux-only，Windows 分支字节不变）

| 位置 | 症状 | 处理 |
| --- | --- | --- |
| `tests/CMakeLists.txt`（非 WIN32 分支） | `test_ds5_button_map.cpp` 找不到 `alkaidlab/ds5_core/ds5_core.h` —— ds5 core 是仓库内 vendored，但 test_sunshine 只在 `if (WIN32)` 里链接它 | `REMOVE_ITEM`，该文件已有独立 target `ds5_button_map_unit_tests` |
| 同上 | `Ds5TuningDescriptors.*`/`Ds5TuningStore.*` 16 例全红：`none of the submitted keys are implemented by the running path` | `REMOVE_ITEM test_ds5_tuning.cpp`；它依赖 `DS5_TUNING_TEST_NATIVE_PATH`，只有 `ds5_tuning_unit_tests`（`tests/CMakeLists.txt:359`）定义该宏，Linux 聚合套件里不可能绿 |
| `tests/unit/{config_runtime_stubs,pairing_pending_platform_stubs}.cpp` | `ZAKO_DEVICE_ID`/`ZAKO_NAME`、`system_tray::update_tray_require_pin()` 链接期 undefined（上游把它们定义在 `#ifdef _WIN32` 里 / 没链接托盘源） | 各补一个 `#else` / `#ifndef _WIN32` 空实现 |

### §9.3 缺口变化

- **§5.6 DS5 触觉（重判，仍 ⏸）**：上游 `e9c4d4b9 refactor(ds5)!` 删掉整个 .NET sidecar
  （`tools/sunshine-ds5-sidecar/` 全删），换成共享 `src/ds5/*` 协议/调参/触觉描述符 + Windows 原生
  USB/IP 客户端。共享层在 Linux 编译，`src/haptics/authored_ir.cpp` 进 `cmake/sources/host.cmake`
  → **Linux 现在有 authored-IR 分析侧**（`authored_ir_extended_unit_tests` 在 Linux 跑绿）；
  投递端仍缺，且上游把这条缺口写成显式能力位：`src/ds5/tuning_runtime.h:171 native_path_compiled()`
  非 Windows 返回 false ⇒ 只放行 analysis 键，native 键在调参页显示 UNAVAILABLE（设计好的降级）。
  本分支继续让 `src/platform/linux/input/inputtino.cpp:131 gamepad_is_ds5()` 返回 false。
- **§5.7 MAT 实况采集**：无变化（`src/spatial_transport/mat_live_session.h` 的 `prepare_live()`
  非 Windows 仍 `return {}`）。
- 其余上游新特性在 Linux 侧已自动落地：`#1303` clang/Windows CI、`8f282b54` 的 Boost.Asio/Beast
  分离编译、`6225dcbd` 借纹理开关移除、`b0f7bd55` 无头次模下的 VDD 主屏、`4ead3433` 不带源 id 0
  的枚举——都落在共享层或 Windows 分支。

### §9.4 测试基线

`ctest` **82 个套件 / 81 通过**（套件数从 31 涨到 82 全是上游逐个 `add_test` 带进来的）；
`test_sunshine` **1174 用例 / 1167 通过 / 6 跳过 / 1 失败**，唯一失败是环境依赖的
`NvhttpApps.StreamsLargeAssetOverTlsAndPreservesNotFoundAndBadArguments`（缺
`/usr/share/sunshine/box.png`），外加 headless 的 `EncoderVariants/EncoderTest: SetUpTestSuite`
（缺 `cap_sys_admin`）。

---

## 十、2026-11-21 上游同步（`d4508310..9e5dcb8f`，68 个提交，**已合并**）

2026-11-21 合并完成（merge commit `011a8ee8`），配套两个修复提交：`fef4aac4`（发送背压不再阻塞广播线程）、
`4a9f97d5`（DS5 体感速率随 tuning 档案可调）。区间规模 432 文件 +30221/−3046，`src/platform/linux/`
零上游改动。结论不变：**0 个新功能缺口**，同步期实际处理 **2 处编译硬断点、1 处行为缺口、3 个语义冲突
文件、1 处低成本可见差异**，并补了 1 组构建前置条件。

| 组 | 提交 | 自动继承 | 仅 Windows | 需 Linux 跟进 |
| --- | --- | --- | --- | --- |
| 流媒体 / HDR | 11 | 8 | 1（#1387 着色器） | 2（§10.1、§10.2） |
| 网络 / 遥测 / 设置 | 7 | 7 | 0 | 0 |
| 启动 / 崩溃 / 会话 | 7 | 5 | 2（#1328 #1346） | 1（#1328 改名，§10.1） |
| DualSense | 7 | 5 | 0 | 1（§10.4） |
| 安装器 / USB-IP / 构建 / Web | 36 | 11（含 web 源 8） | 约 20 | 0（3 个新测试目标在 Linux 上通过，无需门控） |

### §10.1 编译硬断点（已修）

| 提交 | 断点 | 做法 |
| --- | --- | --- |
| `c3b8d103` #1352 | 共享 `hdr_bitstream::insert()` 删除，改 `copy_with_metadata(codec, bitstream, units, out)`（`src/video_hdr_bitstream.h:88`），契约要求入参 span 不得指向 `out` | `src/video.cpp:2881` 的 Vivid T.35 拼接改为独立 unit 缓冲 + 独立输出帧；`tests/unit/test_video_hdr_bitstream.cpp:463` 同步移植到新 API |
| `3be88ffb` #1328 | `is_any_rdp_session_active()` → `is_current_session_rdp()` | 共享侧由上游改，Linux 桩 `src/display_device/vdd_utils.h:50` 跟着改名（语义恒 false） |

### §10.2 行为缺口（已修）

`d2d3c860` #1390 把广播层锁换成快照，但 `platf::send_batch()` / `send()` 在 Linux 侧仍是
`poll(-1)` 死等（HEAD 上为 `src/platform/linux/misc.cpp:614`、`:674`、`:779`），永不回报
`would_block`；配上 `c5b85aa7` #1388 的 10 s join 预算，"结束串流卡住"会退化成"10 秒后
`debug_trap`"。现三条发送路径（GSO 分段、`sendmmsg`、单包 `send`）遇到 `EAGAIN`/`EWOULDBLOCK`
即置 `send_info.would_block = true` 返回 false，入口处先清标志；契约见
`src/platform/datagram_send.h:50`/`:87` 与 `src/streaming/broadcast_send.h:71`/`:89`。

### §10.3 语义冲突（3 个文件，均按"保留 Linux 行为 + 接新契约"解决）

- `src/rtsp.cpp`：保留 per-client `image_available` 能力位，同时采纳上游的 `agent_state` / `note_offer`。
- `src/video.cpp`：保留 Linux 专属 HDR / Vivid / DV / `hw_analysis` 成员，丢弃上游已删的 sps/vps 局部量；
  帧率窗口取上游版本。
- `src/clipboard_bridge.cpp`：Linux clipboard host 的 inbound listener 与 `image_available` 门控保留，
  `agent_state` 决策取上游返回值。

### §10.4 低成本可见差异（已跟进）

`c40b6a46` #1354 后 Windows DS5 默认 250 Hz 且键 101 可调，Linux 固定 100 Hz、键 101 被判
UNAVAILABLE。现在：`src/ds5/tuning_runtime.h` 新增 `default_motion_report_rate_hz()`
（Windows 250 / Linux 100，保住 uhid 路径实测基线），描述符第 101 行与状态初值都用它；
`src/platform/linux/input/inputtino_gamepad.cpp` 发 `motion_event_state()` 时取运行时值；
`key_implemented()` 对键 101 在 native 守卫之前返回 true。Windows 侧行为不变。

### §10.5 本次同步带来的构建前置条件

1. **配置期硬依赖 `python3 ≥ 3.8`**（`cmake/targets/common.cmake:6`，生成
   `error_templates.generated.inc`，#1391）。
2. **foundation-ui 钉到 `3eac607c`**（`scripts/ci/foundation-ui.sha`）。该版本起 web 源码
   import `@material/web/*`，sibling 检出的旧 node_modules 不含这些包，必须重新
   `npm ci`；本机把 checker 放在 `.cache/foundation-ui` 并用 `-DFOUNDATION_UI_DIR=` 指过去
   （`.cache/` 已在 `.gitignore`）。
3. **Boost 组件**：共享 `src/vdd_client_identity.cpp:8` 用 `boost/uuid/name_generator_sha1.hpp`，
   `uuid` 需从 `if(WIN32)` 列表移到公共 `BOOST_COMPONENTS`（`cmake/dependencies/Boost_Sunshine.cmake`）。
4. **nlohmann 3.12 + GCC 14**：`std::optional<json>` 返回处必须显式构造，否则模板转换算符与
   optional 构造二义（`src/telemetry/events.cpp:755`、`error_report.cpp:246`/`:261`、`service.cpp:234`）。
5. 上游新增 `web_install_unit_tests` / `installer_dir_tests` / `installer_webview2_tests` 三个无条件
   测试目标；Linux 上三个都通过，**不需要**按 AGENTS.md 的 `if (WIN32)` 惯例排除。

### §10.6 同步后的测试基线

`ctest` 共 **102 个 suite**。`test_sunshine` **1531 例：1524 通过 / 6 跳过 / 1 环境失败**
（`NvhttpApps.StreamsLargeAssetOverTlsAndPreservesNotFoundAndBadArguments` 期望 200 得 404——
本机缺 `/usr/share/sunshine` 资产，AGENTS.md 已记；`EncoderVariants/EncoderTest` 的
`SetUpTestSuite` 仍因缺 `cap_sys_admin` 失败）。`ds5_tuning_unit_tests` 60/60。
一条环境相关：`ConfigHttpRoutes.ChunkedCoverUpload…` 写 `platf::appdata()/covers`，在
`$HOME` 只读的环境里报 400 "Failed to create file"，把 `XDG_CONFIG_HOME` 指到可写目录即通过
——不是回归。

### §10.7 既有缺口（非本次引入）

`src/sparxie/platform.cpp:538-545` 的 12 个空桩、HDR→SDR / HLG 整层缺失
（`src/platform/linux/kmsgrab.cpp:1069` 明确报 `Unsupported HDR EOTF: HLG`）、
`driver_failed` 遥测无 Linux 触发点、§5.1 PyroWave、§5.6 DS5 原生投递、§5.7 MAT。
以上全部并入 §十一 统一编号，本节的提交级结论不再重复。

---

## 十一、全量缺口清单（2026-11-21 复核，基线 `b4be7db3`）

口径：**"缺口"= 上游或本 fork Windows 树上已有、Linux 侧还没做到的功能与细节**。已落地的不列，
已评估收束的归 A-3，本质做不到的归 A-4。共 **34 项在册**：可做未做 **7**、等上游 **4**、
已收束 **6**、不可移植 **17**，另有 **5 项已在同步期或之后落地**（G01/G03/G04/G10/G11）；
另有 3 项已评估为"不是缺口"。**本节是 2026-11-21 的快照；2026-11-30 的第四层复核**（C 类静默失效、
D 类行为差异、G22）**见 §十三，计数以 §十三 为准。**

### A-1 真实可做、尚未做（7 项，均为按需/低优先，唯 G22 建议动手）

| 编号 | 项 | 代码位置 | 影响 | 建议 |
| --- | --- | --- | --- | --- |
| G02 | 游戏库扫描只剩 Steam | `src/app_scan/libraries.cpp:58-62 refuse_non_windows()`；scanner 另在 `:374`/`:424` 拦 epic/gog | 7 个 Windows 启动器（xbox/ea/ubisoft/battlenet/riot/hoyoplay/wegame）在 Linux 上并不存在 | 按需。要新增的是 Heroic/Lutris/Bottles 等 Linux 原生启动器（新 `Source` 值 + 新扫描器 + Web UI 列），不是机械移植 |
| G05 | `driver_failed` 遥测触发点缺失 | HEAD 无；#1341 的共享位在合并树 `vdd_utils.cpp:422/483/487`、`windows/input.cpp:294/325`、`mic_redirect.cpp:195/211` | 诊断少三类事件，不阻断 | 低优先 |
| G06 | HDR→SDR 转换层 | `src/video.cpp:3721` `runtime_status.conversion_path.clear()`；Windows `display_vram.cpp:2334/665` | SDR 客户端看 HDR 桌面会过曝/发灰 | 不做（D3D11 着色器阶段，Linux 无对等物） |
| G07 | HLG 分析源 | `kmsgrab.cpp:1069/1064`、`video.cpp:2807/3639/3735` | HLG 桌面完全无法启用，也没有亮度分析源 | 不做（上游 #1387 亦只做 Windows 方法 B） |
| G08 | DisplayID 扩展块 | `vdd_edid.h:24`（`kMaxDtdPixelClockHz=655350000.0`）、`:105`；`vdd_edid.cpp:75/197` | 超高刷/深色宽色域 EDID 表达受限 | 等真实需求 |
| G09 | 远端麦克风 S16 | `src/platform/linux/audio.cpp:752`（`PA_SAMPLE_S16LE` 单声道；null-sink 才是 float，`:47`） | 客人送 float 时多一次服务端转换 | 可做不值（无损） |
| G22 | **DV 首帧启动门控未覆盖 avcodec 路径** | 门控只在 `nvenc_encode_session_t`（`src/video.cpp:1275`）与 `amf_encode_session_t`（`:1425`）；Linux 唯一路径 `avcodec_encode_session_t`（`:786`）只有 stage/inject（`:2908-2911`、`:2949-2954`） | DV 会话可能发出首帧无 RPU 的 IDR——正是上游 #1498 要修的症状 | **建议修**：把"等首帧 RPU"抽成会话钩子，avcodec 路径同样等待（§十三 D） |

已完成、从本表移出的五项：G01 KWin 虚拟触屏对象竞态（`da7ba028`，§7.8）、G03 sparxie 平台层
取图/解码（`b4be7db3`，§6.31）、G04 DS5 体感速率（`4a9f97d5`）、G10 发送背压（`fef4aac4`）、
G11 两处编译硬断点（`011a8ee8`）。

### A-2 等上游或被上游阻塞（4 项）

| 编号 | 项 | 位置 | 阻塞点 |
| --- | --- | --- | --- |
| G12 | 剪贴板 file-offer | `src/clipboard_bridge.h:58 kKindFileOffer=4`、`clipboard_wire.h:54` | 上游 Windows 端也没有生产者，不是移植缺口 |
| G13 | PyroWave 编码后端 | `src/pyrowave/runtime.cpp:114`；RTSP 不广告 `src/rtsp.cpp:1358` | 等上游定义协议（§5.1） |
| G14 | DS5 原生触觉投递 | `src/platform/linux/input/inputtino.cpp:132/143` | third-party inputtino 无 PCM 接口（§5.6） |
| G15 | Dolby MAT 实况采集 | `src/mat_live_session.h:20` | Windows 独占采集栈（§5.7） |

### A-3 已评估收束（6 项）

| 编号 | 项 | 位置 | 收束理由 |
| --- | --- | --- | --- |
| G16 | frame_contract | `src/platform/common.h:859` 基类 false，唯一 override 在 `platform/windows/display.h:383` | §1.5 |
| G17 | 音频位深匹配 | Linux sink float32 vs Windows PolicyConfig | §1.7（本轮修正了 §1.7 对麦克风侧的表述） |
| G18 | DS5 sidecar | `src/platform/windows/ds5/{ds5_native_client,ds5_pad_audio,ds5_paced_reply}` | §2.7 |
| G19 | NVENC 直连 | `cmake/compile_definitions/linux.cmake:110-118` 只编 `nvenc/frame_budget` | §2.8 |
| G20 | Tauri 控制面板 | — | §2.9 |
| G21 | VAAPI 4:4:4 | `src/video.cpp:1917-1924`（vaapi 条目的 444 槽位仍是 `AV_PIX_FMT_NONE, AV_PIX_FMT_NONE`） | §2.11 |

### A-4 本质不可移植（17 项，逐条见 §三）

Zako Direct / **WGC 窗口级捕获** / **VDD 驱动直供/密封通道** / rtx_hdr·TrueHDR·DLSS NR / AMF /
HLG→DV P8.4 / ZakoVDD 硬件光标（Linux 用 KMS 光标平面，`kmsgrab.cpp:996-1024`）/
**nvprefs** / **DS5 原生 HID 客户端 + 耳机/麦克风** / **虚拟麦克风 UAC1 + 虚拟 USB 设备** /
**MAT 实况** / **触摸键盘**（Linux 无实现文件，配置不隐藏）/ 虚拟鼠标 UMDF /
**GUI Panel·launch splash·text_context 观察者** / 崩溃 minidump / 系统负载·GPU 利用率 /
服务包装器·UAC·GFE。

### A-5 已确认"不是缺口"（3 项）

vulkan_hdr_bridge（Linux Vulkan 路径不需要）、virtual_microphone（PA null-sink，`audio.cpp:706-770`）、
Big Screen 快捷方式（`src/default_apps.h:32-36`、`src/main.cpp:667-670`）。

### 文档勘误（本次一并修正）

1. §1.7 原写"麦克风混音侧同样是 float32"——错，实为 `audio.cpp:752` 的 `PA_SAMPLE_S16LE` 单声道。
2. §7.8 标题原为 ✅，正文却写"⚠ 已知缺陷（未修）"——本轮先改为 ⚠，随后 G01 落地又把
   标题与正文一起改成"已修 2026-11-21"，状态与证据对齐。
3. §2.11 的 `src/video.cpp:1764-1770` → `:1838-1844` → **`:1917-1924`**（2026-11-30 再核）；§10.5 的
   `kmsgrab.cpp:1031` → `:1069`；§10.2 的 `:610-624/:772-787` → `:614/:674/:779`。
4. 2026-11-30 复核又纠正三处：§三 曾把 WGC 写成"kmsgrab ✅"（kmsgrab 只能整屏，Linux 无窗口级
   采集）；§三 曾写"触摸键盘头文件非 Windows 即 no-op"（Linux 根本不编译该文件、配置也不隐藏）；
   §五 5.1 曾写"从未把 PyroWave 注册进编码器表"（共享注册代码在，是运行时可用性判断让它不广告）。

---

## 十二、2026-11-29 上游同步（`9e5dcb8f..ceef0a27`，80 个提交，**已合并**）

2026-11-29 合并完成（merge commit `4993c5d1`，tag `v0.9.6-linux-upstream-sync`），合并前先造了
树不变的合并提交 `65111599` 把真实同步点 `9e5dcb8f` 写进历史（上次的 `011a8ee8` 是单父 squash
合并，merge-base 还停在 `d4508310`，否则会有 56 个假冲突）。区间规模 468 文件 +35157/−16708，
control-panel 子模块 `7f4f6976 → dadbe0f3`，foundation-ui 钉 `c0cfbeb2`，
`src/platform/linux/` 零上游改动。**同步期没有引入新的 Linux 缺口**（新出现的 Windows 专属能力
见 §12.4），实际处理 **1 处编译硬断点、1 处语义冲突、1 处构建前提变化、1 个工具链缺席**。
注意 §12.1 的原措辞"0 个新的功能性缺口"在 2026-11-30 复核后不再成立：上游 #1498 的 DV 首帧
门控没覆盖 Linux 唯一使用的 avcodec 路径（G22），详见 §十三 13.4。

| 组 | 提交 | 自动继承 | 仅 Windows | 需 Linux 跟进 |
| --- | --- | --- | --- | --- |
| WebUI / 安装器 / 打包 / 构建 / CI | 约 41 | 15（含 web 源） | 26 | 1（foundation-ui 重拉，§12.2） |
| 流媒体 / HDR / NR / 音频 | 7 | 5 | 1（#1416 的 Windows 采集分支） | 1（§12.1 冲突） |
| 网络 / 会话 / 设置 / 剪贴板 | 8 | 8 | 0 | 0 |
| 虚拟屏 / VDD | 1 | 1 | 0 | 1（§12.1 冲突） |
| 应用封面 / 海报 / sparxie | 5 | 2 | 3（§12.4） | 0 |
| DS5 / USB / 输入 / USBIP | 5 | 3 | 2 | 0 |
| Windows 桥 / 反馈 / PyroWave / 面板 | 约 11 | 6 | 4 | 0 |

### §12.1 语义冲突（1 个文件）

`src/display_device/vdd_capability.cpp`：上游把能力查询拆成 `query_state()` / `query_detail()`，
Linux 侧我们直接问 VDD 助手（`vdd_utils::get_vdd_status()`）。解法是保留上游结构、把 Linux 分支
挂进 `query_detail()`——无条件 include `vdd_utils.h`，填 `detail.control_available` / `state`，
`driver_unreachable` 时按 `classify_unreachable(running, problem_code_valid, problem_code)` 报
`detail.unreachable`。Windows 半边取上游原文，字节不变。

### §12.2 构建断点与前提（已修）

| 项 | 症状 | 做法 |
| --- | --- | --- |
| `tests/CMakeLists.txt` `poster_unit_tests` | 三个目标文件报 `fatal error: boost/process/v1.hpp：没有那个文件或目录`（`src/platform/common.h:24`） | 链接 `Boost::process Boost::system`（与 #10.5 的 pyrowave 同一模式；Windows 侧系统级可寻，属于无害并集） |
| foundation-ui 钉到 `c0cfbeb2` | 新 exports（`./registry`、`./brand-assets`、`./device-icons`、`./help-tiles`）与两个 build script，旧 node_modules 解析失败 | `.cache/foundation-ui` fetch 该 sha 后重新 `npm ci`（`--cache $PWD/.cache/npm-cache`） |
| control-panel 子模块 | `7f4f6976 → dadbe0f3` | 只被 `cmake/targets/windows.cmake` 引用，Linux 构建不受影响；用 `git update-index --cacheinfo` 记录指针 |
| **CUDA 工具链一度缺席** | 合并验证时 `/opt/cuda` 已删、`nvcc` 不在 PATH、无 cuda 包，原 cache 的 `CMAKE_CUDA_COMPILER` 配置期即失效 | 先以 `SUNSHINE_ENABLE_CUDA=OFF` 重配完成合并验证（旧 cache 备份 `/tmp/CMakeCache.build.cuda.bak`）；工具链装回（cuda 13.5）后用 `SUNSHINE_ENABLE_CUDA=ON -DCMAKE_CUDA_ARCHITECTURES=86` 重编，两版 `ctest` 结果一致。OFF 版会排除 **NVFBC 与 NVENC 零拷贝直连**，普通 NVENC/VAAPI/KMS 路径照旧——正式包必须用 ON 版 |

### §12.3 顺带继承、无需改动

- `#1434` 默认 sink 运行时切换：逻辑在平台无关的 `src/audio_sink_switch.h` 模板里，Linux 的
  `server_t::set_sink` 已实现，`has_assigned_sink()` / `restore_sink_if_assigned()` 走基类默认
  （false），即"没有归属感知实现"的平路径。
- `#1416` 虚拟屏重建后的采集恢复：`src/streaming/display_recovery.h` 是模板 + 平台无关判据，
  上游提交自述 Linux 定向测试通过。
- `#1484` 海报缓存目录：`platf::appdata()/covers/cache/poster`，Linux 上即
  `~/.config/sunshine/covers/cache/poster`。
- `#1467` FEC 退避、`#1490` 双栈 IPv4 下的 ABR：纯共享逻辑。

### §12.4 本次新增的 Windows 专属能力（不算缺口，记一笔）

1. **host 生成的封面**（`src/generated_cover.{h,cpp}`，1540 行）：渲染器是 dwrite/d2d1/Windows
   Imaging Component，头文件自己写明"Windows owns the renderer. Other platforms keep their existing
   application art behaviour until their host renderer is added"——Linux 是显式 no-op，不是漏移植。
2. **`pin_prompt`** 与 USB wired streaming（`usb_stream_tunnel` 整个在 `if (WIN32)` 里）。
3. 安装器 / WebView2 / 卸载器主体、`--feedback` 收集、Windows 桥。

### §12.5 同步后的测试基线

`ctest` 共 **108 个 suite**，107 通过。`test_sunshine` **1588 例：1575 通过 / 12 跳过 / 1 环境失败**
（`NvhttpApps.StreamsLargeAssetOverTlsAndPreservesNotFoundAndBadArguments` 缺
`/usr/share/sunshine` 资产；`EncoderVariants/EncoderTest` 的 `SetUpTestSuite` 在 headless 下仍失败，
三个编码器用例 SKIP——`cap_sys_admin` 与无显示环境所致，与 CUDA 关闭无关）。
`tools/audit-windows-parity.py 9e5dcb8f..HEAD`：check2 29 个 Linux-only 源 0 unlisted / 0 leak；
check1 列出的 610 行全部是上游自己改在 Windows 区域内的行，无需处理。

### §12.6 结论

同步后 Linux 侧功能面**没有收窄**（CUDA 关闭是工具链缺席的结果，与本区间代码无关），
本区间也没有出现必须移植的新共享契约。但复核发现本区间 #1498 的修复**在 Linux 上部分失效**：
"等首帧 DV RPU"的门控只挂在 nvenc/amf 会话，Linux 唯一使用的 avcodec 会话没有挂钩——
记为 **G22**（§十一 A-1、§十三 D），是本次复核唯一建议动手修的项。唯一的环境事项是：每次上游改 foundation-ui pin 后要重跑 `npm ci`。
CUDA 工具链已装回（cuda 13.5，`/opt/cuda`），正式包按 AGENTS.md 的 `SUNSHINE_ENABLE_CUDA=ON`
配方构建，`-DSUNSHINE_ENABLE_CUDA=OFF` 只作为工具链缺席时的降级路径。

---

## 十三、2026-11-30 全量差异复核（对照 Windows 实现，代码为准）

方法：先看共享层里我们对上游的改动
（`git diff --stat origin/master...HEAD -- src ':(exclude)src/platform/windows' ':(exclude)src/platform/linux'`
= 48 文件 +7221/−474），再逐项对照 `src/platform/windows/**`、`cmake/compile_definitions/windows.cmake`
的编入集与 `#ifdef _WIN32` 内的共享分支。两轮独立审计（采集/编码/流媒体；输入/外设/音频/显示/
系统集成）＋对关键行号的人工抽查。**本节计数是权威口径，§十一 的 2026-11-21 快照已被覆盖。**

| 层 | 含义 | 数量 | 位置 |
| --- | --- | --- | --- |
| A 结构性缺口 | Windows 有、Linux 没有整条栈 | 17 | §三 |
| B 等价但机制不同 | 能力在，实现路线不同 | 8 类 | §13.1 |
| C 配置在但静默失效 | 最容易误判成"已移植" | 5 处（另有 4 处于 §14 改为诚实应答） | §13.2 |
| D 行为级细节差异 | 能用但精度/体验不同 | 6 条（G22/帧节奏/音频归属/HDR 判定于 §14 修复） | §13.3 |

### 13.1 B：等价但机制不同（不算缺口）

| 能力 | Windows | Linux |
| --- | --- | --- |
| 采集 | DXGI Duplication / WGC（可窗口） | KMS plane（`kmsgrab`）/ XShm（`x11grab.cpp:414` 整屏）/ wlr-dmabuf（`wayland.h:53` 整屏） |
| 编码 | NVENC SDK 13 / AMF / PyroWave GPU | FFmpeg NVENC / VAAPI / 共享 Vulkan 编码器（`src/video.cpp:2036`）/ 软件 |
| 音频 | WASAPI 虚拟声卡 | Pulse null-sink + monitor（`src/platform/linux/audio.cpp:379-500`） |
| 输入 | SendInput + ViGEm | uinput / uhid（inputtino） |
| 显示配置 | Windows CCD | kscreen / Mutter / niri / wlroots / RandR 五路（`src/platform/linux/display_device.cpp:2089`） |
| 虚拟显示 | ZakoVDD 驱动 | EDID + DRM connector + sysfs/debugfs 强制点亮 |
| 远程 USB 反向隧道 | usbip-win2 | `usbip` CLI + vhci（`src/remote_usb/remote_usb_host_controller.cpp:251-264`） |
| 托盘 | Windows shell | libnotify + StatusNotifier |

### 13.2 C：配置在、功能静默失效（建议显式标 unsupported，而不是静默剥离）

| # | 入口 | 位置 | 现象 |
| --- | --- | --- | --- |
| 1 | `pre_encode_filter` | `src/video.cpp:4531-4544` | 可存可读，串流时 warning 后置回 none |
| 2 | `audio.mat_live` | `src/spatial_transport/mat_live_session.h:25-45`、`src/config.cpp:535` | 解析但 `prepare_live()` 恒空 |
| 3 | `nvidia_vsync` | nvprefs 未编（`windows.cmake:77`） | `/api/config` 无该节点 |
| 4 | 触屏键盘设置 | `touch_keyboard_session` 未编 | 可设，永不弹 |
| 5 | DS5 调参页原生键 | `src/ds5/tuning_runtime.h:195-206` | UNAVAILABLE（上游设计好的降级，非缺陷） |

原先的 `image-enhancement`（现返回 `supported=false`）、`/api/system-load`（现读 `/proc` +
NVML）、doctor（usbip 真探测、音频端点带理由）、`usb_wired/pin_prompt`（启动时警告）已在
§14 改为诚实应答或真值。

### 13.3 D：行为级差异（按影响排序）

| # | 差异 | 证据 | 影响 |
| --- | --- | --- | --- |
| 1 | X11 无 HDR 开关 | `src/platform/linux/display_device.cpp:1819-1836` 明确拒绝 + 一次性 warning；XRandR 本身没有 HDR 属性可写 | 显式选显示器的 X11 会话能判 HDR（`x11_attr_t::is_hdr()`），"默认整屏"会话现在用 `x11_output_lookup` 取 root 原点所在 CRTC 的输出名再判（2026-11-30），但整条链都切不了 HDR |
| 2 | HDR 亮度分析（原 PQ-only） | 分析器现已按 `transfer` 走 PQ/HLG（§六 6.44）；硬件 hwframe 回读路径仍只走 PQ | 软件路径的 HLG 会话已能产出 Vivid/P8.4 元数据；硬件路径待补 |
| 3 | DS5 体感上报率 | `src/ds5/src/ds5/tuning_runtime.h:39-46`：Windows 250 Hz / Linux 100 Hz | 体感差异 |
| 4 | VDD HDR 恒 true | `src/display_device/vdd_utils.cpp:3353` | EDID 静态声明，无运行时开关 |
| 5 | 无 ICC/颜色配置持久化 | 颜色管理归合成器，`display_device` 五后端都无设置入口 | 客户端选的校准 profile 被忽略（不可行，已移入 §三 口径） |
| 6 | 触控笔 barrelRoll | 共享层有字段，inputtino `PenTablet::place_tool` 无 twist 轴 | 扭转轴丢失，需自建 uinput ABS_WHEEL 或 inputtino 上游补 API |

### 13.4 上游 2026-11-29 三个视频修复在 Linux 的落地

| 提交 | 落地 | Linux 是否生效 |
| --- | --- | --- |
| #1421 去掉每帧 NR 轮询 | ✅ 共享代码在 | 路径可达但**无源**：Linux 设备的 `nr_change_event()` 返回空，本来就没有可轮询的东西 |
| #1498 等首帧 DV RPU | ✅ 在 | ❌ **不覆盖 Linux 唯一使用的 FFmpeg 编码会话**（G22） |
| #1416 VDD 重建后恢复采集 | ✅ 在（`src/streaming/display_recovery.h`） | ⚠️ 会话保留/显示重选是共享代码、真生效；Windows 的 ZAKO→VDD 逻辑别名在 Linux 直接 `return name`（`src/video.cpp:2181`），因为 Linux 的 VDD 本来就是普通 DRM 输出名 |

### 13.5 本次复核推翻的旧结论（已就地修正）

1. §三 曾把 **WGC** 写成"kmsgrab ✅"——kmsgrab/XShm/wlr-dmabuf 都只能**整屏**，Linux 没有窗口级
   采集，也没有 portal/PipeWire 实现。
2. §三 曾写"触摸键盘头文件非 Windows 即 no-op，无需处理"——Linux **根本不编译**该文件
   （只在 `windows.cmake` 收集），配置也不隐藏，属于能力缺失而不是"无需处理"。
3. §五 5.1 曾写"从未把 PyroWave 注册进编码器表"——注册/派发代码在共享层，是
   `pyrowave::is_server_runtime_available()` 与 `#ifdef _WIN32` 的广告段让它不可协商；
   强行 ANNOUNCE 会得到 415（`src/rtsp.cpp:1976-1980`）。
4. §六 第 7 条（KWin 触屏 D-Bus 对象竞态）已由 `da7ba028` 修掉（§7.8），不再是待办。
5. §12.6 曾写"0 个新的功能性缺口"——#1498 在 Linux 上部分失效，记 G22。
6. `LINUX_MIGRATION_REPORT.md` §七 曾把 **text_context** 列为"纯数据通道 ✅"——主机端 HTTP
   观察接口在，但 Linux 没有 GUI agent，`bridge_t::gui_alive()` 恒 false，RTSP 不广告
   `remote_text_context`（`src/rtsp.cpp:1284`），实际不可用。
7. 显示设置的恢复**不是"重启后才发生"**：Linux 在流结束就 `revert_settings()`
   （定义 `src/platform/linux/display_device.cpp:2654`，调用 `:2443`），重启恢复只是崩溃兜底；
   `src/remote_usb/virtual_touchscreen_device.*` 不在任何 cmake 清单里，是死文件。

---

## 十四、2026-11-30 P0/P1 落地记录与剩余排期

> 本节记录 §十三 之后实际做掉的部分，并把剩余项按 P2 排期。计数以本节为准：A 17 / C 5 / D 6。

### 14.1 已落地（P0，提交在新版 `v0.9.7` 之前）

| 项 | 结果 |
|---|---|
| **G22** DV 首帧门控 | `encode_avcodec()` 在 `stage()` 前加门控：hold 丢帧、idr/timed_out 强制 I 帧、首个 RPU 缺失关闭 DV 回退 base layer |
| 系统负载 | `system_load_linux.cpp`：`/proc/stat`、`/proc/meminfo`、NVML `dlopen`（无驱动则 GPU 空） |
| doctor | usbip 真探测（PATH + `vhci_hcd`）；`audio_endpoints` = `checked=false` + 理由；VDD 版本/Windows build 明确不适用 |
| 能力声明 | `image-enhancement` API 增加 `supported=false`；`keep_sink_default`/`mat_live`/`usb_wired`/`wgc_disable_secure_desktop`/`pin_prompt` 启动警告 |
| 清点工具 | `tools/audit-windows-inventory.py`（Windows 58 源 / Linux 29 源 / 共享 227 源；`--strict` 可做回归门） |

### 14.2 已落地（P1）

| 项 | 结果 |
|---|---|
| 音频默认设备归属 | `restore_sink_if_assigned()`/`has_assigned_sink()` 按默认 sink 判定，用户改选则保留，还原后释放所有权 |
| 帧节奏 | `frame_pacing.{h,cpp}` 组调度（首帧时间戳锚定、绝对相位、错过作废）+ 7 个捕获循环改造 + 6 个单测 |
| HDR 判定 | `drm_hdr_probe.{h,cpp}` 按输出名解析 connector 的 `HDR_OUTPUT_METADATA`，kmsgrab 复用；`wlgrab`/`x11grab` 覆盖 `is_hdr()` |
| HDR 亮度分析 HLG | 分析器按 `frame.transfer` 选 PQ/HLG：ARIB STD-B67 反 OETF + BT.2100 OOTF（`D` 取 `min(峰值,10000)`），直方图键统一在 PQ 域；门控改 `hdr_luminance_transfer_analyzable`，avcodec DV 门控与 nvenc/amf 同步为 8.1+PQ / 8.4+HLG（§六 6.44） |

### 14.3 剩余（P1 未收束）

- **X11 HDR 开关**：`display_device.cpp:1819-1836` 仍是拒绝 + 警告；XRandR 没有 HDR 属性，
  需要 KMS connector 直写或等合成器接口，属显示后端协议空白（§六第 2 条）。
- **barrelRoll**：inputtino 的笔设备没有 twist 轴；可行路径是自建 uinput ABS_WHEEL 或给
  inputtino 提 PR，属外部依赖。
- **ICC**：颜色管理归合成器，判定为不可行（已移入 §三 口径）。

### 14.4 P2 结构性缺口（需要独立工程期，排期见任务树）

| 优先级 | 缺口 | 方案与成本 |
|---|---|---|
| 1 | 窗口级采集（WGC 对应物） | **X11 已落地**（`capture_target=window` + `window_title`，按标题匹配 `_NET_CLIENT_LIST`，裁剪 root 区域，窗口移动/关闭触发 reinit；标题打分在 `src/platform/linux/window_title_match.h`）。Wayland 剩余：ScreenCast portal + PipeWire + libspa 帧循环。约 2–3 周。**2026-11-30 spike**：`tools/portal_probe.cpp`（只读）在本机实测 `org.freedesktop.portal.ScreenCast` **version=6**，`AvailableSourceTypes=0x7`（monitor/window/virtual）、`AvailableCursorModes=0x7`（hidden/embedded/metadata），`CreateSession/SelectSources/Start/OpenPipeWireRemote` 全在——portal 侧没有结构性障碍。**会话生命周期已实测通过**（`tools/portal_session_probe.cpp`，同一台机器、portal 1.22.1-2.1）：
`CreateSession` 返回 `code=0`、`session_handle=/org/freedesktop/portal/desktop/session/<caller>/<token>`，随后 `Session.Close` 成功，整个往返 <100 ms。**踩到的坑**（三条，都要写进实现）：
(1) `a{sv}` 必须一次拼完：`sd_bus_message_append (m, "{sv}", key, "s", value)`。先 `append("s", key)` 再 `append("v", "s", value)` 会在第二步静默失败（返回 -ENXIO），字典变空，portal 随即在 `xdp-session.c:296: assertion failed: (session->token != NULL)` 处 abort 并自动重启——这是客户端 marshalling 的 bug，不是 portal 的缺陷（用 `dbus-daemon` 起独立总线 + 桩服务复现过）。两个 token 都必须给：`handle_token` 定 Request 路径，`session_handle_token` 定 Session 路径。
(2) `org.freedesktop.portal.Request.Response` 是**单播**信号（destination=调用方唯一名），`dbus-monitor`/`busctl monitor` 看不到，调试必须在同一连接上 add_match；同理 `busctl` 一退出就触发 peer-disconnect，会话随即被 portal 关闭，别用它判断会话是否存在。
(3) Request/Session 路径要**先算后订阅**：`src/platform/linux/portal_paths.h` 提供
`request_path()`/`session_path()`（纯函数，7 例单测），`tools/portal_session_probe.cpp` 已用它与
portal 实际返回值核对（`matches=yes`）——`Response` 是单播且可能早于 CreateSession 的回复到达。
(4) **客户端已入库**：`src/platform/linux/portal_screencast.{h,cpp}` 封装
`open → capabilities → create_session → select_sources → close`（每次调用独立 `handle_token`、
先算 Request 路径再订阅、`Response` 等 10 s 超时；无 libsystemd 时退化为不可用）。本机真 portal
实测 `caps version=6 sources=7 cursors=7`、`CreateSession` + `Session.Close` 通过；
`SelectSources` 由 `tests/portal/stub_portal.cpp`（私有总线上按调用者 sender 回 `Response` 的桩）
在 ctest `portal_client_integration` 里无头验证。**2026-11-30 再进一步**：`screencast_t` 增加
`start()`/`open_pipewire_remote()`（桩验证节点 42、1920×1080、fd 跨总线可读），
`portal_capture.{h,cpp}` 用 `pw_context_connect_fd` 消费帧（`SUNSHINE_HAVE_PIPEWIRE` 保护），
`tools/test-pipewire-capture.sh` + `pipewire_capture_integration` 在私有 pipewire+wireplumber 上
实测取到帧。**2026-11-30 同轮接线**：`src/platform/linux/portal_display.{h,cpp}` 做成
`platf::display_t`，Wayland 会话下 `capture_target=window` 时 `misc.cpp` 优先走 portal（失败回落整屏），
帧搬运规则是 `portal_capture.h:copy_frame_rows()` + 6 例单测。**仍缺**：`Start` 的选择框只能用户手动
点（源选择由 portal UI 决定），以及真实 KWin/niri 会话上的端到端复测——无头环境只能覆盖到"链路各段
单独通过"。 |
| 2 | NVENC SDK 直连 | dlopen `libnvidia-encode.so`，vendor `nvEncodeAPI.h`，接 RFI/async teardown/YUV444，`src/nvenc/linux`。约 1–2 周。**2026-11-30**：`tools/nvenc_probe.cpp` 已证实 13.1 API + CUDA 上下文 + H.264/HEVC 4:4:4 在本机可用（AV1 不支持），并**已真实编码出一帧 H.264 packet**（159 字节 IDR）；同日晚些时候 `src/nvenc/linux/nvenc_cuda.{h,cpp}`（`nvenc_base` 子类：dlopen 双库、独立 CUDA 上下文、NV12/P010/YUV444 线性注册面）已进 Linux 构建，`nvenc_encoder_probe` / ctest `nvenc_encoder_integration` 用生产类实测 4 帧（2740/434/429/429 字节）+ 动态码率 + RFI 拒绝后强制 IDR。剩下：平台 encode device（帧→`input_surface()` 拷贝 + 色彩转换）与 `video.cpp` 接线（Linux 的 `encoder_t nvenc` 目前仍是 avcodec `hevc_nvenc`）。`use_external_context()` 已实测可用：上下文由调用方持有且比编码器活得久时（含直接建在 ffmpeg hwframe 池的上下文上）创建/编码/销毁全程干净；早期三次 `corrupted size vs. prev_size` 是实验代码先释放上下文、后析构 encoder 的顺序错误。**已接线（2026-11-30 晚）**：`src/nvenc/linux/nvenc_device.{h,cpp}`（`platf::nvenc_encode_device_t`：主机内存 BGRA/BGR24 → swscale → NV12/P010/YUV444P/YUV444P16 → `cuMemcpy2D` 上传注册面），`video.cpp` 的 Linux `encoder_t nvenc` 改用 `encoder_platform_formats_nvenc(system, nv12, p010, ayuv, yuv444p16)`，kmsgrab/wlgrab/x11grab/portal 的显示后端均 override `make_nvenc_encode_device()`；probe 实测 NV12/H.264 与 P010/HEVC 设备链路通过。剩余：CUDA 纹理帧零拷贝需 `SUNSHINE_ENABLE_CUDA=ON` 构建复验；**10-bit/HDR 信令已验证（2026-12-05）**：P010/HEVC 编 PQ 与 HLG 各一帧，ffprobe 断言 bt2020nc / smpte2084（HLG 为 arib-std-b67）/ tv / yuv420p10le，10-bit 亮度落在 limited [64,940]；HDR10+ 与 HDR Vivid 动态元数据也已断言（prefix SEI 137 + 两条 T.35），颜色矩阵/范围两组（709 limited、601 full）与 4:4:4 10-bit（HEVC Rext）也已断言，门户令牌失效会自动清掉并重试、会话被门户关闭会结束串流而不是冻结，DV RPU 注入已在原生路径实测（+152 字节、NAL 62 前缀 0x19），剩真实杜比客户端点亮与 CUDA 纹理零拷贝。**已补（2026-12-05）**：颜色往返验证——`nvenc_encoder_probe` 的 `NVENC_PROBE_COLOR_DUMP` / `NVENC_PROBE_COLOR_RESIZE_DUMP` 钩子把四象限色块编码成 Annex B，`tools/test-nvenc-color.sh` 用 ffmpeg 解码按 BT.709 limited 公式断言（ctest `nvenc_color_integration`），直接路径与放大/缩小重建分支四点全部命中（235/128/128、63/102/240、173/42/26、32/240/118，容差 ±6）；顺带修掉 `convert()` 重建分支硬编码 `SWS_CS_ITU709` 且读未初始化基类 `colorspace` 的真 bug（现在用 `staged_colorspace` 保存协商结果） |
| 3 | 虚拟麦克风 | **等价物已存在**（§6.5：PulseAudio null-sink + 默认录音设备接管/还原）；2026-11-30 补齐
状态上报（`mic_status.h`），面板/doctor 不再回 unsupported。UAC1 设备语义与 USB identity 仍不可移植，
只有其行为等价物 |
| — | RTX HDR / TrueHDR / DLSS NR、DS5 音频面、MAT、minidump、GUI Panel/launch splash、触摸键盘、nvprefs、虚拟鼠标、VDD 驱动直供 | 判定为 Windows 专属或不可移植（§三），不做 |

### 14.5 验收矩阵（目标逐项 → 可复现证据）

一行一项，第三列是"跑什么能证明"——以 `test_sunshine` 内 gtest 套件名（`Suite.*`）或独立 ctest 名标注。`ctest` 名在 `build/` 下执行；报告章节指 `LINUX_MIGRATION_REPORT.md`。

| 目标项 | Windows 对应 | Linux 状态与证据 |
|---|---|---|
| P0 G22 启动门控 | `video.cpp` DV/启动 gate | 已落地；`test_sunshine` 的 `DolbyVisionInjector.ColdStartup*/StartupTimeout*` |
| P0 静默失效显式化（9 处） | Windows 专属功能 advertised | 已落地；`/api/hdr-enhanced/config` 回 `supported:false`，`strip_unusable_pre_encode_filter` 运行期告警（AGENTS 已记录）；`test_sunshine` |
| P0 doctor / system-load 真值 | NVML/系统计数器 | 已落地；`SystemLoad*` 用例 + `/api/runtime/system` 实测非零 |
| P0 能力清单脚本 | —（Windows 无等价物） | `tools/audit-windows-inventory.py --strict`、`tools/audit-windows-parity.py` 0 未登记 0 泄漏 |
| P1 音频归属恢复 | Windows sink 归属逻辑 | 已落地；`src/platform/linux/audio.cpp` 归属判断，REPORT §6.6 |
| P1 ICC 持久化 | Windows ICC 注入 | 判定不可移植（§三），已记录 |
| P1 帧节奏 group 补偿 | 时间戳相位 | 已落地；`FramePacing.*` 6 例 |
| P1 HDR 判定扩展 | 输出 HDR 探测 | 已落地（kmsgrab + `drm_hdr_probe`，PQ/HLG/SDR）；`HdrEotf.*` 4 例 + HLG 分析用例（`test_hdr_analyzer.cpp`） |
| P1 pen barrelRoll | `PenTablet` twist 轴 | **阻塞**：inputtino 的 `place_tool` 无 twist，需上游先暴露 |
| P1 Away Mode（`/sleep` 的 away 分支） | `SetThreadExecutionState` + `SC_MONITORPOWER` | 已落地（`src/platform/linux/away_mode.{h,cpp}`：logind `Inhibit("idle")` 持有 fd + KDE `kscreen-doctor --dpms off/on`；X11/niri 只抑制挂起并告警）；`AwayModePowerCommand.*` 2 例 + busctl 实测 Inhibit 返回 `h 5` |
| P2 窗口级采集 | WGC | X11：`x11_window_lookup_integration`；Wayland：`portal_client_integration`（3 场景）、`pipewire_capture_integration`、`portal_frame_copy_unit_tests`；真机会话待用户观察（§6.46 步骤） |
| P2 NVENC 原生 SDK | `src/nvenc/win` | 已接线；`nvenc_encoder_integration`、`nvenc_color_integration`（709/601/4:4:4/HDR 信令/动态元数据/DV）；剩 CUDA 纹理零拷贝与真硬件 DV 点亮 |
| P2 虚拟麦克风 | UAC1 虚拟麦克风 | 行为等价物（null-sink + 默认 source 接管）+ 状态上报；`MicStateWord.*` 4 例 |
| P3 不可移植项 | — | §三 逐条记录（RTX HDR/TrueHDR/DLSS NR、DS5 音频面、MAT、minidump、面板、触摸键盘、nvprefs、虚拟鼠标、VDD 驱动直供） |

**重启判据**：P2 每项开始前先在任务树建 spike 子任务，spike 结论（能/不能、帧率、崩溃面）
写回本节；不满足判据的项移入 §三，不再挂"待办"。

---

## 十五、2026-11-30 上游同步（`ceef0a27..132befce`，13 个提交，**已合并**）

2026-11-30 合并完成（merge commit `59dd6ac5`，tag `v0.9.19-linux-upstream-sync`），
**零冲突**。区间规模 77 文件 +9060/−4247，大头是 WebUI/i18n/安装器与面板构建号；
`src/platform/linux/` 依然是零上游改动。详细逐项记录见 `LINUX_MIGRATION_REPORT.md` §6.45。

| 组 | 提交 | 自动继承 | 仅 Windows | 需 Linux 跟进 |
| --- | --- | --- | --- | --- |
| 文件传输 / 剪贴板文件（#1385、#1488） | 1 | 1（共享宿主源全编，Windows 打开文件的特权逻辑在 `#ifdef _WIN32` 里） | 0 | 0，但 Linux 没有 GUI agent 产生 offer（见下） |
| 文件映射 WSS 启停与会话关闭（#1533、#1550） | 2 | 2 | 0 | 0 |
| 音频默认扬声器重试（#1530） | 1 | 0（Windows `platform/windows/audio.cpp`） | 1 | 0，共享头只加状态字段 |
| 会话认证 / 建号 / 捕获目标 / i18n / 面板 / 安装器（#1526、#1536、#1539、#1541、#1543、#1544、#1546、#1529、#1551） | 9 | 7（WebUI 静态资源、i18n、共享会话代码） | 2（安装器/面板） | 0 |

### §15.1 Linux 侧实际所得

- **客户端拉取宿主文件**：`src/file_transfer/*` 进共享宿主源，Linux 上 `POST /api/v1/file-transfer/offers`
  登记的文件由客户端经配对通道 Range 拉取，读写权限就是 sunshine 运行用户的权限；Windows 的
  SYSTEM→交互用户代持在本机不存在，也不需要。**注意**：offer 通常由 Windows 的 GUI agent 在用户
  复制文件时创建，Linux 没有这个 agent，所以路由可用但不会自动有内容——与 `/api/system-load` 那类
  "接口在、生产者无"同一口径，不要据此宣称 Linux 支持"复制文件到客户端"。
- **会话撤销**：`src/client_session_revocation.h` 与 nvhttp/pairing 的改动不依赖平台，Linux 自动获得；
  `tests/unit/test_pairing_policy.cpp` 也在 Linux 构建里。
- **文件映射 WSS**：启停改读共享配置、解绑/禁用时关闭已建立会话；`file_mapping` 模块 Linux 本来就在编，
  这两处是纯共享逻辑。

### §15.2 合并过程记录

- `git fetch origin master --tags` 时 `src_assets/common/sunshine-control-panel` 子模块 fetch 失败
  （`upload-pack: not our ref`），主仓库不受影响；随后在子模块里单独 `git fetch` 成功，面板 pin 跟到
  `32f829dd`（上游 #1529/#1541/#1551 连跳三次）。面板只进 Windows 安装包、`ninja sunshine` 不依赖，
  因此没有重跑 `npm ci`。
- 合并后第一次 `ctest` 报 `ConfigHttpRoutes.PreservesThePreSplitRouteInventory` 失败，属于
  **假回归**：`ninja sunshine` 不重建 `test_sunshine`，旧二进制注册旧路由而磁盘上的 fixture 已含新路由。
  重建后通过；后续验证共享路由改动时要显式 `ninja test_sunshine`。
- `ninja sunshine` 无 error；全量 ctest 117 套件 / 116 通过（`NvhttpApps` 缺 assets、
  `EncoderVariants` 需 `cap_sys_admin` 为已知环境项）；`audit-windows-parity.py` 37 源 0 未登记 0 泄漏；
  `audit-windows-inventory.py` 无"Windows 专属目录之外缺 Linux 账户"的源。

### §15.3 结论

本区间没有引入新的 Linux 缺口，也没有需要移植的新共享契约；唯一的"新产品"（宿主→客户端文件传输）
在 Linux 上是可用的文件读取实现，但缺少产生 offer 的 GUI agent，按"接口在、生产者无"记录，
不计为已对齐功能。

### §15.4 顺带落地：ScreenCast 恢复令牌（本身不在上游差集里）

合并之后补上的一块 Wayland 采集体验：门户的 `persist_mode` / `restore_token` 让 `Start` 不再每次弹选择器。
`screencast_t::select_sources()` 带令牌与 `persist_mode`，`start()` 返回 `start_result_t { streams, restore_token }`；
令牌由 `src/platform/linux/portal_token.{h,cpp}` 存到 `<appdata>/portal_restore_token_{monitor,window}`（文件名只用
我们自己的键生成，令牌校验长度与字符、临时文件 + rename 落盘）。无头验证：stub 门户回显客户端令牌，
`portal_client_probe` 断言往返一致；`tests/unit/test_portal_token.cpp` 覆盖校验与路径逃逸。限制：门户仍可能
重新弹框，且真实会话的"静默恢复"没有无头复现手段——仍按 §14.4 的口径，不称端到端已验证。

---

## 十六、2026-12-05 上游同步（`132befce..8ed90a9f`，51 个提交，**已合并**）

合并完成，tag `v0.9.31-linux-upstream-sync`；区间 151 文件 +10320/−694，零 `src/platform/linux/`
冲突（上游第一次改 Linux：UDP 发送路径与两个捕获后端的一行签名）。

### §16.1 Linux 侧实际所得

- **UDP 发送修复**（#1590 未绑定源地址时 `PKTINFO` 的 CMSG 位置、GSO 分支；#1565 `submitted_prefix`
  反馈）：`src/platform/linux/misc.cpp` 被上游直接改写，本分支自动继承——这是区间内对 Linux 最实的一笔。
- 共享层（配对、会话、路由、`/api/ui/home-layout`、文件映射目录身份校验、断开时是否结束应用）随合并自动生效，
  唯一新增的共享配置项 `stream.stop_and_terminate_on_last_video_session` 在 Linux 走 `proc::proc.terminate()`，
  可用。

### §16.2 新出现的 Windows 专属能力与 Linux 处置

| 能力 | 上游提交 | Linux 行为 | 处置 |
|---|---|---|---|
| 隐私屏：串流时关实体屏 / 显示海报 | #1580 | `physicalScreenMode=off\|artwork` 在 `nvhttp.cpp` 被降级为 400 `Unsupported or ambiguous physicalScreenMode`；`vdd_privacy_screen` 配置项原本会被静默忽略 | 启动时为 `vdd_privacy_screen` / `vdd_privacy_image` 各发一条 `warn_unsupported_platform_options()` 告警；`FoundationPhysicalScreenModes` 不进 Linux 的 serverinfo 广告 |
| remote-connect（EasyTier 直连配对） | #1608/#1614/#1618 | `src/remote_connect/` 全量进共享宿主源、路由存在、POSIX 撤权持久化也已实现；但 `runtime_t::start()` 非 Windows 返回 `installation_required_error`，`remote_connect_enabled` 默认取 `bundled_runtime_available`（Linux false） | 记为"接口在、平台后端无、失败明确"；显式打开该选项时启动告警一条 |
| 安装器/NSIS、面板 pin、启动画面、Windows 会话通知、PyroWave 版本 | 多个 | 不参与 Linux 构建 | 无动作 |

### §16.3 结论与仍缺

本区间**没有引入必须移植的 Linux 缺口**；严格说不算缺口的两个新能力（隐私屏、remote-connect）都满足
"要么明确报错、要么启动告警"的口径。真正还缺的一项目前挂在 §14.4：**隐私屏的 Linux 实现**
（用现有 display 后端关实体输出 + 还原），需要实机会话验证，且崩溃后可能留下黑屏，风险不在代码而在恢复路径。

### §16.4 验证数据

- `ninja sunshine` 无 error（CUDA ON，`-DCMAKE_CUDA_ARCHITECTURES=86`，`/opt/cuda` 13.x）。
- 全量 ctest **119 套件 / 118 通过**；唯一失败 `test_sunshine` 内两个已知环境项
  （`NvhttpApps` 缺 `/usr/share/sunshine/assets`、`EncoderVariants` SetUpTestSuite 需 `cap_sys_admin`）；
  `./tests/test_sunshine --gtest_filter=-NvhttpApps.*:EncoderVariants/*` → 1677 passed。
- `audit-windows-parity.py`：39 Linux-only 源，0 未登记 0 泄漏；`audit-windows-inventory.py --strict` 通过。
