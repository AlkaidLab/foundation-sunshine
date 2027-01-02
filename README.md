<p align="center"><picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/show-dark.webp">
  <img src="assets/readme/show.webp" alt="Foundation Sunshine 展示图：衬线大标题，倾斜的控制面板和手机以及 HDR、帧率、主机延迟、DualSense 触觉增益、手机管理小组件，全部带白色贴纸描边。">
</picture></p>

<div align="center">

<p align="center"><a href="https://github.com/AlkaidLab/foundation-sunshine/releases/latest"><picture><source media="(prefers-color-scheme: dark) and (max-width: 600px)" srcset="assets/readme/p1-dark.webp"><source media="(max-width: 600px)" srcset="assets/readme/p1.webp"><source media="(prefers-color-scheme: dark)" srcset="assets/readme/d1-dark.webp"><img src="assets/readme/d1.webp" alt="下载被控端" height="56"></picture></a>&nbsp;&nbsp;<a href="#控制端moonlight"><picture><source media="(prefers-color-scheme: dark) and (max-width: 600px)" srcset="assets/readme/p2-dark.webp"><source media="(max-width: 600px)" srcset="assets/readme/p2.webp"><source media="(prefers-color-scheme: dark)" srcset="assets/readme/d2-dark.webp"><img src="assets/readme/d2.webp" alt="下载控制端" height="56"></picture></a>&nbsp;&nbsp;<a href="#快速开始"><picture><source media="(prefers-color-scheme: dark) and (max-width: 600px)" srcset="assets/readme/p3-dark.webp"><source media="(max-width: 600px)" srcset="assets/readme/p3.webp"><source media="(prefers-color-scheme: dark)" srcset="assets/readme/d3-dark.webp"><img src="assets/readme/d3.webp" alt="安装与首次连接" height="56"></picture></a></p>

[![Build](https://img.shields.io/github/actions/workflow/status/AlkaidLab/foundation-sunshine/main.yml?branch=master&label=Build)](https://github.com/AlkaidLab/foundation-sunshine/actions/workflows/main.yml) [![Latest release](https://img.shields.io/github/v/release/AlkaidLab/foundation-sunshine?include_prereleases&sort=date&label=Latest)](https://github.com/AlkaidLab/foundation-sunshine/releases) [![Downloads](https://img.shields.io/github/downloads/AlkaidLab/foundation-sunshine/total?label=Downloads)](https://github.com/AlkaidLab/foundation-sunshine/releases) [![GitHub Stars](https://img.shields.io/github/stars/AlkaidLab/foundation-sunshine?style=flat&label=Stars)](https://github.com/AlkaidLab/foundation-sunshine) [![License](https://img.shields.io/badge/License-GPL--3.0-blue)](https://github.com/AlkaidLab/foundation-sunshine/blob/master/LICENSE)

简体中文 · [English](docs/readme/README.en.md) · [Deutsch](docs/readme/README.de.md) · [Français](docs/readme/README.fr.md) · [日本語](docs/readme/README.ja.md)

[官网](https://www.alkaidlab.com/) · [国内官网](https://www.alkaidlab.cn/) · [QQ 交流群](https://qm.qq.com/q/vIVhpjDMic) · [问题反馈](https://github.com/AlkaidLab/foundation-sunshine/issues)

</div>

Foundation Sunshine 是基于 [Sunshine](https://github.com/SunshineStream/Sunshine) 的免费开源远程控制软件，**仅支持 Windows**（Linux 与 macOS 的构建路径继承自上游，但本仓库不维护、不提供发行包；那些平台请直接使用上游 Sunshine），配合 Moonlight VPlus 与 Enhanced 客户端远程使用电脑桌面、应用和游戏。

从动态 HDR、屏幕校准到低延迟捕获与硬件编码，Foundation 让远程画面和操作更贴近本地体验。环绕声与麦克风透传、DualSense 原生反馈、剪贴板和文件共享也能随连接使用；独立桌面 GUI 提供更优质的用户体验，将这些原本繁琐的设置、设备组件和游戏库集中管理。

<div align="center">

<p align="center"><picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/hero-band-dark.png">
  <img src="assets/readme/hero.png" width="560" alt="Foundation Sunshine：让游戏串流更优雅。低延迟、HDR、虚拟显示器。">
</picture></p>

</div>

[项目亮点](#项目亮点) · [功能与设置](docs/zh-CN/features.md) · [FAQ](docs/zh-CN/faq.md) · [开发文档](docs/zh-CN/development.md) · [贡献指南](docs/contributing.md)

## <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/h-shots-dark.webp"><img src="assets/readme/h-shots.webp" height="50" alt=""></picture>&nbsp;应用截图

<table>
<tr>
<td width="50%" align="center" valign="top">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/panel-library-dark.webp">
  <img src="assets/readme/panel-library.webp" width="380" alt="桌面控制面板：游戏库">
</picture><br>
<sub>桌面控制面板 · 游戏库</sub>
</td>
<td width="50%" align="center" valign="top">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/panel-appearance-dark.webp">
  <img src="assets/readme/panel-appearance.webp" width="380" alt="桌面控制面板：个性化">
</picture><br>
<sub>桌面控制面板 · 个性化</sub>
</td>
</tr>
<tr>
<td width="50%" align="center" valign="top">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/web-encoders-dark.webp">
  <img src="assets/readme/web-encoders.webp" width="380" alt="网页管理界面：编码与码率">
</picture><br>
<sub>网页管理界面 · 设置</sub>
</td>
<td width="50%" align="center" valign="top">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/web-home-dark.webp">
  <img src="assets/readme/web-home.webp" width="380" alt="网页管理界面：概览">
</picture><br>
<sub>网页管理界面 · 概览</sub>
</td>
</tr>
<tr>
<td width="50%" align="center" valign="top">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/panel-guide-dark.webp">
  <img src="assets/readme/panel-guide.webp" width="380" alt="桌面控制面板：新手引导完成页">
</picture><br>
<sub>桌面控制面板 · 新手引导</sub>
</td>
<td width="50%" align="center" valign="top">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/web-clients-dark.webp">
  <img src="assets/readme/web-clients.webp" width="380" alt="网页管理界面：客户端与配对">
</picture><br>
<sub>网页管理界面 · 客户端与配对</sub>
</td>
</tr>
</table>

<p align="center"><a href="docs/readme/SCREENSHOTS.md">更多截图 →</a></p>

## <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/h-highlights-dark.webp"><img src="assets/readme/h-highlights.webp" height="50" alt=""></picture>&nbsp;项目亮点

<p align="center"><a href="docs/zh-CN/features.md#hdr-与色彩"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/strip-1-dark.webp"><img src="assets/readme/strip-1.webp" width="380" alt="画面与显示：动态 HDR 与虚拟显示器"></picture></a>&nbsp;
<a href="docs/zh-CN/features.md#捕获-编码与性能"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/strip-2-dark.webp"><img src="assets/readme/strip-2.webp" width="380" alt="捕获与编码：低延迟捕获与硬件编码"></picture></a><br>
<a href="docs/zh-CN/features.md#音频与麦克风透传"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/strip-3-dark.webp"><img src="assets/readme/strip-3.webp" width="380" alt="音频与麦克风：环绕声与麦克风透传"></picture></a>&nbsp;
<a href="docs/zh-CN/features.md#桌面控制面板"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/strip-4-dark.webp"><img src="assets/readme/strip-4.webp" width="380" alt="桌面控制面板：游戏库、显示器与组件集中管理"></picture></a><br>
<a href="docs/zh-CN/features.md#dualsense-与虚拟手柄"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/strip-5-dark.webp"><img src="assets/readme/strip-5.webp" width="380" alt="输入与手柄：触控板、手写笔与原生 DualSense"></picture></a>&nbsp;
<a href="docs/zh-CN/features.md"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/strip-6-dark.webp"><img src="assets/readme/strip-6.webp" width="380" alt="桌面协作：剪贴板、文件共享与会话控制"></picture></a></p>

- **低延迟硬件鼠标：** 精准移动、快速转向、瞄准更接近本地体验，专为远程游戏输入打造；支持按游戏选择鼠标模式。
- **全格式 HDR 画面：** 场景自适应 HDR 逐帧分析画面亮度；HDR10+、HDR Vivid 动态元数据与 Dolby Vision（Profile 8.1 / 8.4）全链路支持，按屏幕实际亮度校准，SDR 游戏也能通过 RTX HDR 转为 HDR 输出；[ZakoDisplay](https://github.com/qiin2333/zako-vdd) 无需物理显示器即可提供 HDR 虚拟屏与多种屏幕组合。
- **原生 DualSense 专业体验：** 在被控电脑上呈现原生 PS5 手柄，自适应扳机、触觉反馈、陀螺仪、触控板和灯光完整可用，支持按游戏和设备保存调校方案，让远程游戏享受完整手柄体验。
- **iPad USB 有线串流：** iPad 通过 USB 线连接电脑完成发现、配对和串流，不依赖 Wi-Fi；支持 USB 外设转发和客户端麦克风回传，适合追求稳定连接的用户。
- **键盘、触控与手写笔全输入：** 键盘、鼠标、多指触控、精密触控板、手写笔与高精度滚轮完整可用，处理文档、表格这类办公操作也像在本地一样自然。
- **无显示器远程游戏：** 不接实体显示器也能使用电脑，支持 HDR 虚拟屏、自定义分辨率与刷新率，远程使用时可一键关闭实体屏幕，结束后自动恢复显示状态。
- **全景声与麦克风透传：** 最高 7.1.4 环绕声，支持 PCM / AC3 / E-AC3、MAT 空间音频（实验）与静音保活、音频丢包恢复；麦克风回传让游戏语音和通话随连接可用。
- **智能网络与连接：** 自动检查网络连接问题，帮助判断外网无法连接的原因；自适应码率与自动 FEC 在网络波动时动态调整，连接中还能随时手动调整画质，减少卡顿和画面中断。
- **多客户端同时串流：** 多台设备可同时连接同一台电脑，各自保留显示与画质配置，家人朋友可以各用各的（共用同一个 Windows 桌面）。
- **捕获与编码全能力：** NVIDIA NVENC、AMD AMF、Intel Quick Sync 硬件编码，Zako Direct 直取虚拟屏画面减少捕获拷贝；NVIDIA 画质增强（RTX HDR、DLSS NR）与 PyroWave、AMD VPE 实验路径持续扩充。
 - **办公与游戏都完整：** 游戏启动时显示名称和加载进度；远程休眠与 Away Mode（关屏即时唤醒；普通睡眠需网络唤醒）、远端命令与会话控制；双向剪贴板、文件与文件夹共享、USB 转发覆盖远程办公；独立桌面控制面板集中管理游戏库、显示器、设备组件与更新，提供日志诊断与可选 AI 辅助。

具体支持条件和启用步骤见[功能与设置](docs/zh-CN/features.md)，开发者们还藏了很多小巧思等着你们来发现~

## <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/h-download-dark.webp"><img src="assets/readme/h-download.webp" height="50" alt=""></picture>&nbsp;下载

也可以前往[官网](https://www.alkaidlab.com/)或[国内官网](https://www.alkaidlab.cn/)，按设备查找下载。

需要在两台设备上分别安装：**被控端（Sunshine）装在要被控制的电脑，控制端（Moonlight）装在你用来操作它的设备。**

### 被控端（Sunshine）

**装在要被控制的 Windows 电脑上。**

<p align="center"><a href="https://github.com/AlkaidLab/foundation-sunshine/releases/latest"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/dl-host-dark.webp"><img src="assets/readme/dl-host.webp" height="56" alt="下载被控端：Windows 安装包（Sunshine）"></picture></a></p>

如果 Foundation Sunshine 对你有帮助，欢迎 [⭐ 点个 Star](https://github.com/AlkaidLab/foundation-sunshine) 支持项目。

前往 [最新正式发行版](https://github.com/AlkaidLab/foundation-sunshine/releases/latest)，展开 **Assets**，下载文件名以 `WindowsInstaller.exe` 结尾的安装包。

- **首次使用：** 选择安装包，按向导完成安装。
- **需要便携部署（不推荐）：** 选择 `Portable-x64.zip`；文件名前面可能带有版本号，请确认你确实需要如多开等特殊需求时使用。
- **想体验新功能：** 查看 [预发布版本](https://github.com/AlkaidLab/foundation-sunshine/releases)，先阅读对应版本的已知问题。

开始前准备好 Windows 10 22H2 或更新版本，以及支持硬件视频编码的 AMD、Intel 或 NVIDIA 显卡。可用的画质、分辨率与帧率取决于显卡、驱动、网络和客户端。

本仓库只发布 Windows 版本：从源码构建时，非 Windows 平台会在 CMake 配置阶段直接报错退出；Linux / macOS 请使用上游 [Sunshine](https://github.com/LizardByte/Sunshine)。

### 控制端（Moonlight）

**装在你用来操作电脑的手机、平板或另一台电脑上。**

**推荐优先使用下列客户端。** Foundation 的 HDR、显示器管理、音频与输入增强需要控制端配合；其他客户端可能缺少相关功能，或因兼容性问题出现显示异常、连接错误。

这些客户端由基地成员用心打造，提供最优质的 Foundation Sunshine 体验，欢迎通过 **⭐ Star** 支持你使用的项目。

<p align="center"><a href="https://github.com/qiin2333/moonlight-qt/releases"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/dl-win-dark.webp"><img src="assets/readme/dl-win.webp" height="56" alt="Windows / Linux：Moonlight V+ for PC"></picture></a>&nbsp;&nbsp;<a href="https://github.com/skyhua0224/moonlight-macos-enhanced/releases"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/dl-mac-dark.webp"><img src="assets/readme/dl-mac.webp" height="56" alt="macOS：Moonlight macOS Enhanced"></picture></a><br><a href="https://github.com/qiin2333/moonlight-vplus/releases/latest"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/dl-android-dark.webp"><img src="assets/readme/dl-android.webp" height="56" alt="Android / Android TV：Moonlight V+"></picture></a>&nbsp;&nbsp;<a href="https://appgallery.huawei.com/app/detail?id=com.alkaidlab.sdream"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/dl-harmony-dark.webp"><img src="assets/readme/dl-harmony.webp" height="56" alt="鸿蒙：Moonlight V+"></picture></a></p>

macOS 也可使用 [Moonlight V+ for PC](https://github.com/qiin2333/moonlight-qt/releases)。

#### 合作客户端

- **VoidLink · iOS / iPadOS / Apple TV（推荐）：** [项目介绍](https://github.com/The-Fried-Fish/VoidLink-previously-moonlight-zwm#readme) · [中国区 App Store](https://apps.apple.com/cn/app/voidlink/id6747717070) · [美区／外区 App Store](https://apps.apple.com/us/app/voidlink-extreme/id6755103808)（商店分发收费）
- **王冠版 · Android：** [下载](https://github.com/WACrown/moonlight-android/releases) · [项目介绍](https://github.com/WACrown/moonlight-android#readme)
- **包子版 · 鸿蒙：** [项目与下载](https://gitee.com/smdsbz/moonlight-ohos)

#### 合作工具

- **皎月连：** [网络穿透工具](https://docs.qq.com/aio/DRFVhWERDaFhKd1ZE)

## <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/h-start-dark.webp"><img src="assets/readme/h-start.webp" height="50" alt=""></picture>&nbsp;快速开始

### <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/n1-dark.webp"><img src="assets/readme/n1.webp" height="40" alt="1"></picture>&nbsp;安装被控端（Sunshine）

1. 在要被控制的 Windows 电脑上打开[下载页](https://github.com/AlkaidLab/foundation-sunshine/releases/latest)。
2. 找到 **Assets**，下载以 `WindowsInstaller.exe` 结尾的文件，双击安装。安装器提供的组件可按需要勾选；准备使用虚拟屏时，保留 **Zako Display Driver** 选项。

   <picture>
     <source media="(prefers-color-scheme: dark)" srcset="assets/readme/step-installer-dark.webp">
     <img src="assets/readme/step-installer.webp" width="560" alt="安装器：选择组件">
   </picture>

3. 安装完成后打开 Foundation Sunshine 桌面控制面板，按新手向导选择语言、显卡和显示器。有物理屏幕时可先选择它；没有物理显示器时，先检查安装时是否已安装虚拟显示器驱动；需要补装时打开 GUI 的基地显示器设置，再选择基地显示器。

   <picture>
     <source media="(prefers-color-scheme: dark)" srcset="assets/readme/step-wizard-language-dark.webp">
     <img src="assets/readme/step-wizard-language.webp" width="560" alt="新手向导：选择语言">
   </picture>

   <picture>
     <source media="(prefers-color-scheme: dark)" srcset="assets/readme/step-wizard-display-dark.webp">
     <img src="assets/readme/step-wizard-display.webp" width="560" alt="新手向导：显卡与显示器">
   </picture>

4. （**可选，不推荐**）若你更喜欢 WebUI 体验，在这台电脑的浏览器打开 [https://localhost:47990](https://localhost:47990)。如果浏览器提示证书不受信任，确认地址是这台电脑的 `https://localhost:47990` 后，通过浏览器“高级”或“更多选项”中的继续访问选项打开。
5. 首次使用按页面提示创建用户名和密码，未来可以使用它们登录 WebUI 管理界面。

   <picture>
     <source media="(prefers-color-scheme: dark)" srcset="assets/readme/step-account-dark.webp">
     <img src="assets/readme/step-account.webp" width="560" alt="新手向导：设置 WebUI 面板账号">
   </picture>

### <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/n2-dark.webp"><img src="assets/readme/n2.webp" height="40" alt="2"></picture>&nbsp;安装控制端（Moonlight）

在手机、平板或另一台电脑上，按上面的[控制端（Moonlight）列表](#控制端moonlight)下载并安装客户端。这台设备用来观看画面、输入和操作。

- **Windows：** 在客户端发行页选择 Windows 安装程序；如果选择便携 ZIP（不推荐，请确认你确实需要如多开等特殊需求时使用），选择并解压再打开其中的程序，文件名前面可能带有版本号。
- **macOS：** 下载所选客户端的 DMG，打开后将应用拖到“应用程序”。V+ 预编译包仅适用于 Apple Silicon；Enhanced 可选通用包（universal），若你理解电脑所使用的架构，也可挑选对应版本。遇到首次打开拦截时，按对应项目的安装说明处理。
- **Linux：** 下载符合处理器与系统要求的 AppImage，授予可执行权限后运行。
- **Android：** 下载 APK，在下载完成提示或文件管理器中打开；按系统提示允许这次安装。
- **iOS / iPadOS、鸿蒙：** 打开对应商店链接并安装。

首次启动客户端时，如果系统询问本地网络权限，请允许访问。两台设备先连接同一局域网，被控电脑建议使用网线。

### <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/n3-dark.webp"><img src="assets/readme/n3.webp" height="40" alt="3"></picture>&nbsp;添加电脑并配对

1. 打开客户端，等待 Windows 电脑出现在列表里，然后点击它。
2. 如果没有出现，手动添加 IP：在 Windows 电脑按 `Win + R`，输入 `cmd` 并回车，再输入 `ipconfig`。找到当前使用的以太网或 WLAN 适配器下的 **IPv4 地址**，填到客户端的“添加电脑／添加主机”入口。
3. 客户端显示 PIN 后，回到 Windows 电脑的 Sunshine 管理界面，打开 **PIN 码** 页面。
4. 输入客户端显示的 PIN，点击 **发送**。看到配对成功提示后回到客户端。

   <picture>
     <source media="(prefers-color-scheme: dark)" srcset="assets/readme/web-pin-dark.webp">
     <img src="assets/readme/web-pin.webp" width="560" alt="网页管理界面：PIN 配对">
   </picture>

这里填的是 Windows 电脑的局域网地址，例如 `192.168.1.100`，不是 `localhost`，也不是浏览器管理页面的网址。示例 IP 需要替换成你电脑的实际地址。

### <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/n4-dark.webp"><img src="assets/readme/n4.webp" height="40" alt="4"></picture>&nbsp;设置第一次连接的画质

先在 **控制端（Moonlight）** 打开设置，找到视频或画质选项，再依次设置：

| 选项 | 第一次怎么选 | 含义 |
| --- | --- | --- |
| 分辨率 | 1920×1080（1080p） | 传送画面的大小；越高越清晰，也更费网络与设备性能 |
| 帧率 | 60 FPS | 每秒画面更新次数；120 FPS 需要屏幕和两端处理能力配合 |
| 码率 | 20 Mbps；网络不稳先降到 10 Mbps | 传输数据预算，影响压缩画质与网络负载 |
| 视频编码 | 自动；兼容性问题先选 H.264 | 画面的压缩方式；HEVC / AV1 需要相应解码能力 |
| HDR | 先关闭 | 默认 SDR，确认正常后再配置 HDR |
| 音频 | 立体声 / Opus | 先确认声音，再启用多声道或其他格式 |

设置名称因客户端不同略有区别。分辨率、帧率、码率在控制端调整；Sunshine 被控端首次保持自动编码与默认捕获即可。先不要同时开启高分辨率、高帧率和所有画质增强。

### <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/n5-dark.webp"><img src="assets/readme/n5.webp" height="40" alt="5"></picture>&nbsp;连接桌面

1. 在客户端打开已配对的电脑，选择 **Desktop**。
2. 出现 Windows 桌面后，试着移动鼠标、打开一个窗口，再播放一段音频，确认画面、操作和声音都正常。
3. 如果列表中没有 Desktop，在 Sunshine 的 **应用** 页面使用 **还原内置应用**，然后刷新客户端的应用列表。这个操作会恢复默认内置项目；如已定制这些项目，请先保留配置。

   <picture>
     <source media="(prefers-color-scheme: dark)" srcset="assets/readme/step-restore-dark.webp">
     <img src="assets/readme/step-restore.webp" width="560" alt="桌面控制面板：应用页的更多菜单，含还原内置应用">
   </picture>

先用默认画质完成这一步，再调整 HDR、分辨率或虚拟显示器。

### <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/n6-dark.webp"><img src="assets/readme/n6.webp" height="40" alt="6"></picture>&nbsp;添加游戏或应用（可选）

**批量扫描：** 在 Windows 上打开 Foundation Sunshine 桌面控制面板，进入 **应用**，点击 **扫描游戏平台库 (Steam/Epic/GOG)**。检查扫描结果，选择 **直接添加** 或 **全部添加**，然后刷新客户端列表。本地目录也可通过扫描窗口添加；浏览器管理页不能调用桌面端的本地扫描功能。

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/step-scan-dark.webp">
  <img src="assets/readme/step-scan.webp" width="560" alt="桌面控制面板：扫描结果">
</picture>

**手动添加：** 在 **应用 → 添加新应用** 中填写应用名称和 **主程序**，保存后刷新客户端列表。主程序可以填写程序路径；路径包含空格时，使用英文双引号，例如 `"D:\My Games\Game\game.exe"`。

客户端里也可以直接启动内置的 **Steam Big Picture**，再从 Steam 中选游戏。

## <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/h-features-dark.webp"><img src="assets/readme/h-features.webp" height="50" alt=""></picture>&nbsp;功能与设置

[视频 HDR 与色彩](docs/zh-CN/features.md#hdr-与色彩) · [基地虚拟显示器](docs/zh-CN/features.md#基地虚拟显示器-zakodisplay) · [画面捕获与编码](docs/zh-CN/features.md#捕获-编码与性能) · [手柄与 DualSense](docs/zh-CN/features.md#dualsense-与虚拟手柄) · [音频与麦克风透传](docs/zh-CN/features.md#音频与麦克风透传) · [独立桌面控制面板](docs/zh-CN/features.md#桌面控制面板)

## <picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/h-help-dark.webp"><img src="assets/readme/h-help.webp" height="50" alt=""></picture>&nbsp;帮助与参与

- [FAQ 与排障](docs/zh-CN/faq.md)：卡顿、丢帧、连接、声音和 DualSense 自动滚动等问题。
- [升级说明](docs/zh-CN/upgrading.md)：正式版、测试版、配置保留与更新后检查。
- [文档目录](docs/zh-CN/README.md)：按任务找到使用与开发指南。
- [官网](https://www.alkaidlab.com/) · [国内官网](https://www.alkaidlab.cn/) · [QQ 交流群](https://qm.qq.com/q/vIVhpjDMic)。
- [提交问题](https://github.com/AlkaidLab/foundation-sunshine/issues) · [讨论与建议](https://github.com/AlkaidLab/foundation-sunshine/discussions) · [贡献指南](docs/contributing.md)。

感谢 [LizardByte/Sunshine](https://github.com/LizardByte/Sunshine)（现由 [SunshineStream](https://github.com/SunshineStream) 维护）、[Moonlight](https://moonlight-stream.org/)、[ZakoDisplay](https://github.com/qiin2333/zako-vdd)，以及开发、测试和翻译贡献者。项目遵循 [GPL-3.0 许可证](https://github.com/AlkaidLab/foundation-sunshine/blob/master/LICENSE)。

觉得好用就点个 Star。才不是为了这个继续修 bug 的呢。


## 基地开发团队成员

| [![qiin2333](https://avatars.githubusercontent.com/u/2795904?s=80)](https://github.com/qiin2333) | [![Yundi339](https://avatars.githubusercontent.com/u/38252824?s=80)](https://github.com/Yundi339) | [![skyhua0224](https://avatars.githubusercontent.com/u/91328606?s=80)](https://github.com/skyhua0224) | [![ShadowLemoon](https://avatars.githubusercontent.com/u/119576779?s=80)](https://github.com/ShadowLemoon) |
| :---: | :---: | :---: | :---: |
| [qiin2333](https://github.com/qiin2333)<br>创始人 | [Yundi339](https://github.com/Yundi339) | [skyhua0224](https://github.com/skyhua0224) | [ShadowLemoon](https://github.com/ShadowLemoon) |

## 赞助

赞助完全自愿，Foundation Sunshine 始终免费开源，不赞助也能用上全部功能。

爱发电：[qiin2333](https://www.ifdian.net/a/qiin2333) · [Yundi339](https://www.ifdian.net/a/Yundi339) · [skyhua0224](https://ifdian.net/a/skyhua)

### 基础设施赞助

<a href="https://cubepath.com/"><picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/cubepath-dark.png">
  <img src="assets/readme/cubepath-light.png" alt="CubePath" width="168">
</picture></a>

感谢 CubePath 为 Foundation Sunshine 提供云基础设施赞助。 **Hosted on CubePath.**

## 其他贡献者

感谢所有参与 Foundation 和 Sunshine 上游开发、测试及维护的贡献者。

<!-- CONTRIBUTORS:START -->
<p align="center">
  <a href="https://github.com/ReenigneArcher"><img src="https://avatars.githubusercontent.com/u/42013603?v=4&amp;s=80" width="40" height="40" alt="ReenigneArcher" title="ReenigneArcher"></a>
  <a href="https://github.com/cgutman"><img src="https://avatars.githubusercontent.com/u/2695644?v=4&amp;s=80" width="40" height="40" alt="cgutman" title="cgutman"></a>
  <a href="https://github.com/apps/dependabot"><img src="https://avatars.githubusercontent.com/in/29110?v=4&amp;s=80" width="40" height="40" alt="dependabot[bot]" title="dependabot[bot]"></a>
  <a href="https://github.com/loki-47-6F-64"><img src="https://avatars.githubusercontent.com/u/3084139?v=4&amp;s=80" width="40" height="40" alt="loki-47-6F-64" title="loki-47-6F-64"></a>
  <a href="https://github.com/ns6089"><img src="https://avatars.githubusercontent.com/u/61738816?v=4&amp;s=80" width="40" height="40" alt="ns6089" title="ns6089"></a>
  <a href="https://github.com/LizardByte-bot"><img src="https://avatars.githubusercontent.com/u/108553330?v=4&amp;s=80" width="40" height="40" alt="LizardByte-bot" title="LizardByte-bot"></a>
  <a href="https://github.com/TheElixZammuto"><img src="https://avatars.githubusercontent.com/u/6505622?v=4&amp;s=80" width="40" height="40" alt="TheElixZammuto" title="TheElixZammuto"></a>
  <a href="https://github.com/psyke83"><img src="https://avatars.githubusercontent.com/u/749000?v=4&amp;s=80" width="40" height="40" alt="psyke83" title="psyke83"></a>
  <a href="https://github.com/istori1"><img src="https://avatars.githubusercontent.com/u/107304850?v=4&amp;s=80" width="40" height="40" alt="istori1" title="istori1"></a>
  <a href="https://github.com/Nonary"><img src="https://avatars.githubusercontent.com/u/27069224?v=4&amp;s=80" width="40" height="40" alt="Nonary" title="Nonary"></a>
  <a href="https://github.com/apps/github-actions"><img src="https://avatars.githubusercontent.com/in/15368?v=4&amp;s=80" width="40" height="40" alt="github-actions[bot]" title="github-actions[bot]"></a>
  <a href="https://github.com/PapyKahan"><img src="https://avatars.githubusercontent.com/u/9347985?v=4&amp;s=80" width="40" height="40" alt="PapyKahan" title="PapyKahan"></a>
  <a href="https://github.com/ABeltramo"><img src="https://avatars.githubusercontent.com/u/1122217?v=4&amp;s=80" width="40" height="40" alt="ABeltramo" title="ABeltramo"></a>
  <a href="https://github.com/FrogTheFrog"><img src="https://avatars.githubusercontent.com/u/22381748?v=4&amp;s=80" width="40" height="40" alt="FrogTheFrog" title="FrogTheFrog"></a>
  <a href="https://github.com/HomerSp"><img src="https://avatars.githubusercontent.com/u/487734?v=4&amp;s=80" width="40" height="40" alt="HomerSp" title="HomerSp"></a>
  <a href="https://github.com/kodemeister"><img src="https://avatars.githubusercontent.com/u/1043953?v=4&amp;s=80" width="40" height="40" alt="kodemeister" title="kodemeister"></a>
  <a href="https://github.com/brad-richardson"><img src="https://avatars.githubusercontent.com/u/5924884?v=4&amp;s=80" width="40" height="40" alt="brad-richardson" title="brad-richardson"></a>
  <a href="https://github.com/Doomsdayrs"><img src="https://avatars.githubusercontent.com/u/38189170?v=4&amp;s=80" width="40" height="40" alt="Doomsdayrs" title="Doomsdayrs"></a>
  <a href="https://github.com/gschintgen"><img src="https://avatars.githubusercontent.com/u/11065156?v=4&amp;s=80" width="40" height="40" alt="gschintgen" title="gschintgen"></a>
  <a href="https://github.com/Logical-sh"><img src="https://avatars.githubusercontent.com/u/5807486?v=4&amp;s=80" width="40" height="40" alt="Logical-sh" title="Logical-sh"></a>
  <a href="https://github.com/Hazer"><img src="https://avatars.githubusercontent.com/u/4046170?v=4&amp;s=80" width="40" height="40" alt="Hazer" title="Hazer"></a>
  <a href="https://github.com/diadatp"><img src="https://avatars.githubusercontent.com/u/4490283?v=4&amp;s=80" width="40" height="40" alt="diadatp" title="diadatp"></a>
  <a href="https://github.com/KuleRucket"><img src="https://avatars.githubusercontent.com/u/737724?v=4&amp;s=80" width="40" height="40" alt="KuleRucket" title="KuleRucket"></a>
  <a href="https://github.com/chewi"><img src="https://avatars.githubusercontent.com/u/35072?v=4&amp;s=80" width="40" height="40" alt="chewi" title="chewi"></a>
  <a href="https://github.com/guanzhangrtk"><img src="https://avatars.githubusercontent.com/u/44019025?v=4&amp;s=80" width="40" height="40" alt="guanzhangrtk" title="guanzhangrtk"></a>
  <a href="https://github.com/nowrep"><img src="https://avatars.githubusercontent.com/u/522831?v=4&amp;s=80" width="40" height="40" alt="nowrep" title="nowrep"></a>
  <a href="https://github.com/sitiom"><img src="https://avatars.githubusercontent.com/u/56180050?v=4&amp;s=80" width="40" height="40" alt="sitiom" title="sitiom"></a>
  <a href="https://github.com/luk1337"><img src="https://avatars.githubusercontent.com/u/6830979?v=4&amp;s=80" width="40" height="40" alt="luk1337" title="luk1337"></a>
  <a href="https://github.com/WatchKitty"><img src="https://avatars.githubusercontent.com/u/63351588?v=4&amp;s=80" width="40" height="40" alt="WatchKitty" title="WatchKitty"></a>
  <a href="https://github.com/JacekJagosz"><img src="https://avatars.githubusercontent.com/u/28653965?v=4&amp;s=80" width="40" height="40" alt="JacekJagosz" title="JacekJagosz"></a>
  <a href="https://github.com/jorys-paulin"><img src="https://avatars.githubusercontent.com/u/5084309?v=4&amp;s=80" width="40" height="40" alt="jorys-paulin" title="jorys-paulin"></a>
  <a href="https://github.com/tez011"><img src="https://avatars.githubusercontent.com/u/22161268?v=4&amp;s=80" width="40" height="40" alt="tez011" title="tez011"></a>
  <a href="https://github.com/KiralyCraft"><img src="https://avatars.githubusercontent.com/u/10259742?v=4&amp;s=80" width="40" height="40" alt="KiralyCraft" title="KiralyCraft"></a>
  <a href="https://github.com/pgrunzjr"><img src="https://avatars.githubusercontent.com/u/3165068?v=4&amp;s=80" width="40" height="40" alt="pgrunzjr" title="pgrunzjr"></a>
  <a href="https://github.com/thatsysadmin"><img src="https://avatars.githubusercontent.com/u/65380846?v=4&amp;s=80" width="40" height="40" alt="thatsysadmin" title="thatsysadmin"></a>
  <a href="https://github.com/WisdomCode"><img src="https://avatars.githubusercontent.com/u/26511487?v=4&amp;s=80" width="40" height="40" alt="WisdomCode" title="WisdomCode"></a>
  <a href="https://github.com/safijari"><img src="https://avatars.githubusercontent.com/u/5191844?v=4&amp;s=80" width="40" height="40" alt="safijari" title="safijari"></a>
  <a href="https://github.com/korverdev"><img src="https://avatars.githubusercontent.com/u/84342833?v=4&amp;s=80" width="40" height="40" alt="korverdev" title="korverdev"></a>
  <a href="https://github.com/johnjheejin"><img src="https://avatars.githubusercontent.com/u/11205554?v=4&amp;s=80" width="40" height="40" alt="johnjheejin" title="johnjheejin"></a>
  <a href="https://github.com/mariotaku"><img src="https://avatars.githubusercontent.com/u/830358?v=4&amp;s=80" width="40" height="40" alt="mariotaku" title="mariotaku"></a>
  <a href="https://github.com/tgurr"><img src="https://avatars.githubusercontent.com/u/414984?v=4&amp;s=80" width="40" height="40" alt="tgurr" title="tgurr"></a>
  <a href="https://github.com/exetico"><img src="https://avatars.githubusercontent.com/u/3549445?v=4&amp;s=80" width="40" height="40" alt="exetico" title="exetico"></a>
  <a href="https://github.com/BigBrainAFK"><img src="https://avatars.githubusercontent.com/u/7173033?v=4&amp;s=80" width="40" height="40" alt="BigBrainAFK" title="BigBrainAFK"></a>
  <a href="https://github.com/Arbitrate3280"><img src="https://avatars.githubusercontent.com/u/26132870?v=4&amp;s=80" width="40" height="40" alt="Arbitrate3280" title="Arbitrate3280"></a>
  <a href="https://github.com/arnerak"><img src="https://avatars.githubusercontent.com/u/29173710?v=4&amp;s=80" width="40" height="40" alt="arnerak" title="arnerak"></a>
  <a href="https://github.com/detiam"><img src="https://avatars.githubusercontent.com/u/44510779?v=4&amp;s=80" width="40" height="40" alt="detiam" title="detiam"></a>
  <a href="https://github.com/dkgkdfg65"><img src="https://avatars.githubusercontent.com/u/219107372?v=4&amp;s=80" width="40" height="40" alt="dkgkdfg65" title="dkgkdfg65"></a>
  <a href="https://github.com/lns103"><img src="https://avatars.githubusercontent.com/u/49310852?v=4&amp;s=80" width="40" height="40" alt="lns103" title="lns103"></a>
  <a href="https://github.com/okkiv"><img src="https://avatars.githubusercontent.com/u/68665660?v=4&amp;s=80" width="40" height="40" alt="okkiv" title="okkiv"></a>
  <a href="https://github.com/w0utert"><img src="https://avatars.githubusercontent.com/u/30574002?v=4&amp;s=80" width="40" height="40" alt="w0utert" title="w0utert"></a>
  <a href="https://github.com/MiroKaku"><img src="https://avatars.githubusercontent.com/u/50670906?v=4&amp;s=80" width="40" height="40" alt="MiroKaku" title="MiroKaku"></a>
  <a href="https://github.com/TimmyOVO"><img src="https://avatars.githubusercontent.com/u/47740511?v=4&amp;s=80" width="40" height="40" alt="TimmyOVO" title="TimmyOVO"></a>
  <a href="https://github.com/ReeceHumphreys"><img src="https://avatars.githubusercontent.com/u/14209515?v=4&amp;s=80" width="40" height="40" alt="ReeceHumphreys" title="ReeceHumphreys"></a>
  <a href="https://github.com/mcourteaux"><img src="https://avatars.githubusercontent.com/u/845012?v=4&amp;s=80" width="40" height="40" alt="mcourteaux" title="mcourteaux"></a>
  <a href="https://github.com/Doridian"><img src="https://avatars.githubusercontent.com/u/631409?v=4&amp;s=80" width="40" height="40" alt="Doridian" title="Doridian"></a>
  <a href="https://github.com/brownj85"><img src="https://avatars.githubusercontent.com/u/35931888?v=4&amp;s=80" width="40" height="40" alt="brownj85" title="brownj85"></a>
  <a href="https://github.com/felipejfc"><img src="https://avatars.githubusercontent.com/u/285782?v=4&amp;s=80" width="40" height="40" alt="felipejfc" title="felipejfc"></a>
  <a href="https://github.com/CLF184"><img src="https://avatars.githubusercontent.com/u/57824267?v=4&amp;s=80" width="40" height="40" alt="CLF184" title="CLF184"></a>
  <a href="https://github.com/briankendall"><img src="https://avatars.githubusercontent.com/u/7917884?v=4&amp;s=80" width="40" height="40" alt="briankendall" title="briankendall"></a>
  <a href="https://github.com/abusse"><img src="https://avatars.githubusercontent.com/u/1366888?v=4&amp;s=80" width="40" height="40" alt="abusse" title="abusse"></a>
  <a href="https://github.com/perroboc"><img src="https://avatars.githubusercontent.com/u/2722773?v=4&amp;s=80" width="40" height="40" alt="perroboc" title="perroboc"></a>
  <a href="https://github.com/andygrundman"><img src="https://avatars.githubusercontent.com/u/105828?v=4&amp;s=80" width="40" height="40" alt="andygrundman" title="andygrundman"></a>
  <a href="https://github.com/AsafMah"><img src="https://avatars.githubusercontent.com/u/6424271?v=4&amp;s=80" width="40" height="40" alt="AsafMah" title="AsafMah"></a>
  <a href="https://github.com/CrazyStevenz"><img src="https://avatars.githubusercontent.com/u/40207026?v=4&amp;s=80" width="40" height="40" alt="CrazyStevenz" title="CrazyStevenz"></a>
  <a href="https://github.com/TrueZhuangJia"><img src="https://avatars.githubusercontent.com/u/78474576?v=4&amp;s=80" width="40" height="40" alt="TrueZhuangJia" title="TrueZhuangJia"></a>
  <a href="https://github.com/xanderfrangos"><img src="https://avatars.githubusercontent.com/u/33106561?v=4&amp;s=80" width="40" height="40" alt="xanderfrangos" title="xanderfrangos"></a>
  <a href="https://github.com/zackelia"><img src="https://avatars.githubusercontent.com/u/31748637?v=4&amp;s=80" width="40" height="40" alt="zackelia" title="zackelia"></a>
  <a href="https://github.com/zanechua"><img src="https://avatars.githubusercontent.com/u/4265429?v=4&amp;s=80" width="40" height="40" alt="zanechua" title="zanechua"></a>
  <a href="https://github.com/KawaiiZapic"><img src="https://avatars.githubusercontent.com/u/45936772?v=4&amp;s=80" width="40" height="40" alt="KawaiiZapic" title="KawaiiZapic"></a>
  <a href="https://github.com/Chang-Jin-Lee"><img src="https://avatars.githubusercontent.com/u/54494793?v=4&amp;s=80" width="40" height="40" alt="Chang-Jin-Lee" title="Chang-Jin-Lee"></a>
  <a href="https://github.com/bushshrub"><img src="https://avatars.githubusercontent.com/u/9291792?v=4&amp;s=80" width="40" height="40" alt="bushshrub" title="bushshrub"></a>
  <a href="https://github.com/RickAndTired"><img src="https://avatars.githubusercontent.com/u/53553229?v=4&amp;s=80" width="40" height="40" alt="RickAndTired" title="RickAndTired"></a>
  <a href="https://github.com/rafaelsgirao"><img src="https://avatars.githubusercontent.com/u/7544832?v=4&amp;s=80" width="40" height="40" alt="rafaelsgirao" title="rafaelsgirao"></a>
  <a href="https://github.com/radugrecu97"><img src="https://avatars.githubusercontent.com/u/39441011?v=4&amp;s=80" width="40" height="40" alt="radugrecu97" title="radugrecu97"></a>
  <a href="https://github.com/PVermeer"><img src="https://avatars.githubusercontent.com/u/23457923?v=4&amp;s=80" width="40" height="40" alt="PVermeer" title="PVermeer"></a>
  <a href="https://github.com/devusb"><img src="https://avatars.githubusercontent.com/u/4951663?v=4&amp;s=80" width="40" height="40" alt="devusb" title="devusb"></a>
  <a href="https://github.com/LXY1226"><img src="https://avatars.githubusercontent.com/u/8820178?v=4&amp;s=80" width="40" height="40" alt="LXY1226" title="LXY1226"></a>
  <a href="https://github.com/sethicis"><img src="https://avatars.githubusercontent.com/u/4684016?v=4&amp;s=80" width="40" height="40" alt="sethicis" title="sethicis"></a>
  <a href="https://github.com/SnowSwordScholar"><img src="https://avatars.githubusercontent.com/u/73566969?v=4&amp;s=80" width="40" height="40" alt="SnowSwordScholar" title="SnowSwordScholar"></a>
  <a href="https://github.com/Max-Might"><img src="https://avatars.githubusercontent.com/u/119780?v=4&amp;s=80" width="40" height="40" alt="Max-Might" title="Max-Might"></a>
  <a href="https://github.com/zoeyjodon"><img src="https://avatars.githubusercontent.com/u/76182954?v=4&amp;s=80" width="40" height="40" alt="zoeyjodon" title="zoeyjodon"></a>
  <a href="https://github.com/skryvel"><img src="https://avatars.githubusercontent.com/u/120495777?v=4&amp;s=80" width="40" height="40" alt="skryvel" title="skryvel"></a>
  <a href="https://github.com/sirius128"><img src="https://avatars.githubusercontent.com/u/68372698?v=4&amp;s=80" width="40" height="40" alt="sirius128" title="sirius128"></a>
  <a href="https://github.com/qingm36"><img src="https://avatars.githubusercontent.com/u/76875055?v=4&amp;s=80" width="40" height="40" alt="qingm36" title="qingm36"></a>
  <a href="https://github.com/manteuffel723"><img src="https://avatars.githubusercontent.com/u/40317957?v=4&amp;s=80" width="40" height="40" alt="manteuffel723" title="manteuffel723"></a>
  <a href="https://github.com/jensaymoo"><img src="https://avatars.githubusercontent.com/u/45825226?v=4&amp;s=80" width="40" height="40" alt="jensaymoo" title="jensaymoo"></a>
  <a href="https://github.com/jcj83429"><img src="https://avatars.githubusercontent.com/u/5402600?v=4&amp;s=80" width="40" height="40" alt="jcj83429" title="jcj83429"></a>
  <a href="https://github.com/iMakeSoftware"><img src="https://avatars.githubusercontent.com/u/20089877?v=4&amp;s=80" width="40" height="40" alt="iMakeSoftware" title="iMakeSoftware"></a>
  <a href="https://github.com/exalented"><img src="https://avatars.githubusercontent.com/u/9328864?v=4&amp;s=80" width="40" height="40" alt="exalented" title="exalented"></a>
  <a href="https://github.com/everything411"><img src="https://avatars.githubusercontent.com/u/32010059?v=4&amp;s=80" width="40" height="40" alt="everything411" title="everything411"></a>
  <a href="https://github.com/brycerocky"><img src="https://avatars.githubusercontent.com/u/56776312?v=4&amp;s=80" width="40" height="40" alt="brycerocky" title="brycerocky"></a>
  <a href="https://github.com/aseligmann"><img src="https://avatars.githubusercontent.com/u/40468411?v=4&amp;s=80" width="40" height="40" alt="aseligmann" title="aseligmann"></a>
  <a href="https://github.com/ahmadalli"><img src="https://avatars.githubusercontent.com/u/2167301?v=4&amp;s=80" width="40" height="40" alt="ahmadalli" title="ahmadalli"></a>
  <a href="https://github.com/aetheryx"><img src="https://avatars.githubusercontent.com/u/25572140?v=4&amp;s=80" width="40" height="40" alt="aetheryx" title="aetheryx"></a>
  <a href="https://github.com/notentered"><img src="https://avatars.githubusercontent.com/u/1017032?v=4&amp;s=80" width="40" height="40" alt="notentered" title="notentered"></a>
  <a href="https://github.com/360sym"><img src="https://avatars.githubusercontent.com/u/63459534?v=4&amp;s=80" width="40" height="40" alt="360sym" title="360sym"></a>
  <a href="https://github.com/d-s-x"><img src="https://avatars.githubusercontent.com/u/5136335?v=4&amp;s=80" width="40" height="40" alt="d-s-x" title="d-s-x"></a>
  <a href="https://github.com/Xythus"><img src="https://avatars.githubusercontent.com/u/1338909?v=4&amp;s=80" width="40" height="40" alt="Xythus" title="Xythus"></a>
  <a href="https://github.com/Crashdummyy"><img src="https://avatars.githubusercontent.com/u/15139403?v=4&amp;s=80" width="40" height="40" alt="Crashdummyy" title="Crashdummyy"></a>
  <a href="https://github.com/cgarst"><img src="https://avatars.githubusercontent.com/u/125395?v=4&amp;s=80" width="40" height="40" alt="cgarst" title="cgarst"></a>
  <a href="https://github.com/apps/copilot-swe-agent"><img src="https://avatars.githubusercontent.com/in/1143301?v=4&amp;s=80" width="40" height="40" alt="Copilot" title="Copilot"></a>
  <a href="https://github.com/CodyManess"><img src="https://avatars.githubusercontent.com/u/47895180?v=4&amp;s=80" width="40" height="40" alt="CodyManess" title="CodyManess"></a>
  <a href="https://github.com/Clutchnp"><img src="https://avatars.githubusercontent.com/u/105556048?v=4&amp;s=80" width="40" height="40" alt="Clutchnp" title="Clutchnp"></a>
  <a href="https://github.com/cfalas"><img src="https://avatars.githubusercontent.com/u/34488895?v=4&amp;s=80" width="40" height="40" alt="cfalas" title="cfalas"></a>
  <a href="https://github.com/cfajardo"><img src="https://avatars.githubusercontent.com/u/104530852?v=4&amp;s=80" width="40" height="40" alt="cfajardo" title="cfajardo"></a>
  <a href="https://github.com/cazzoo"><img src="https://avatars.githubusercontent.com/u/1876754?v=4&amp;s=80" width="40" height="40" alt="cazzoo" title="cazzoo"></a>
  <a href="https://github.com/caveat-makes-software"><img src="https://avatars.githubusercontent.com/u/59033732?v=4&amp;s=80" width="40" height="40" alt="caveat-makes-software" title="caveat-makes-software"></a>
  <a href="https://github.com/cathyjf"><img src="https://avatars.githubusercontent.com/u/508485?v=4&amp;s=80" width="40" height="40" alt="cathyjf" title="cathyjf"></a>
  <a href="https://github.com/gamozolabs"><img src="https://avatars.githubusercontent.com/u/13505090?v=4&amp;s=80" width="40" height="40" alt="gamozolabs" title="gamozolabs"></a>
  <a href="https://github.com/BeeLeDev"><img src="https://avatars.githubusercontent.com/u/60373320?v=4&amp;s=80" width="40" height="40" alt="BeeLeDev" title="BeeLeDev"></a>
  <a href="https://github.com/angelnu"><img src="https://avatars.githubusercontent.com/u/4406403?v=4&amp;s=80" width="40" height="40" alt="angelnu" title="angelnu"></a>
  <a href="https://github.com/amarshall"><img src="https://avatars.githubusercontent.com/u/153175?v=4&amp;s=80" width="40" height="40" alt="amarshall" title="amarshall"></a>
  <a href="https://github.com/Aaron-Rumpler"><img src="https://avatars.githubusercontent.com/u/80610725?v=4&amp;s=80" width="40" height="40" alt="Aaron-Rumpler" title="Aaron-Rumpler"></a>
  <a href="https://github.com/kelvie"><img src="https://avatars.githubusercontent.com/u/5893?v=4&amp;s=80" width="40" height="40" alt="kelvie" title="kelvie"></a>
  <a href="https://github.com/KarlVogel"><img src="https://avatars.githubusercontent.com/u/4101575?v=4&amp;s=80" width="40" height="40" alt="KarlVogel" title="KarlVogel"></a>
  <a href="https://github.com/justindhillon"><img src="https://avatars.githubusercontent.com/u/145078271?v=4&amp;s=80" width="40" height="40" alt="justindhillon" title="justindhillon"></a>
  <a href="https://github.com/Tea23"><img src="https://avatars.githubusercontent.com/u/1298028?v=4&amp;s=80" width="40" height="40" alt="Tea23" title="Tea23"></a>
  <a href="https://github.com/jhgarner"><img src="https://avatars.githubusercontent.com/u/7400280?v=4&amp;s=80" width="40" height="40" alt="jhgarner" title="jhgarner"></a>
  <a href="https://github.com/insanemal"><img src="https://avatars.githubusercontent.com/u/215062?v=4&amp;s=80" width="40" height="40" alt="insanemal" title="insanemal"></a>
  <a href="https://github.com/Calinou"><img src="https://avatars.githubusercontent.com/u/180032?v=4&amp;s=80" width="40" height="40" alt="Calinou" title="Calinou"></a>
  <a href="https://github.com/hgaiser"><img src="https://avatars.githubusercontent.com/u/716138?v=4&amp;s=80" width="40" height="40" alt="hgaiser" title="hgaiser"></a>
  <a href="https://github.com/Han-cy830"><img src="https://avatars.githubusercontent.com/u/279452837?v=4&amp;s=80" width="40" height="40" alt="Han-cy830" title="Han-cy830"></a>
  <a href="https://github.com/hadicharara"><img src="https://avatars.githubusercontent.com/u/46264409?v=4&amp;s=80" width="40" height="40" alt="hadicharara" title="hadicharara"></a>
  <a href="https://github.com/c3m3gyanesh"><img src="https://avatars.githubusercontent.com/u/11159228?v=4&amp;s=80" width="40" height="40" alt="c3m3gyanesh" title="c3m3gyanesh"></a>
  <a href="https://github.com/himekifee"><img src="https://avatars.githubusercontent.com/u/65988663?v=4&amp;s=80" width="40" height="40" alt="himekifee" title="himekifee"></a>
  <a href="https://github.com/theofficialgman"><img src="https://avatars.githubusercontent.com/u/28281419?v=4&amp;s=80" width="40" height="40" alt="theofficialgman" title="theofficialgman"></a>
  <a href="https://github.com/ekchang"><img src="https://avatars.githubusercontent.com/u/10266208?v=4&amp;s=80" width="40" height="40" alt="ekchang" title="ekchang"></a>
  <a href="https://github.com/e-dong"><img src="https://avatars.githubusercontent.com/u/16567905?v=4&amp;s=80" width="40" height="40" alt="e-dong" title="e-dong"></a>
  <a href="https://github.com/Gara-Dorta"><img src="https://avatars.githubusercontent.com/u/1507774?v=4&amp;s=80" width="40" height="40" alt="Gara-Dorta" title="Gara-Dorta"></a>
  <a href="https://github.com/ehabajmal"><img src="https://avatars.githubusercontent.com/u/33014707?v=4&amp;s=80" width="40" height="40" alt="ehabajmal" title="ehabajmal"></a>
  <a href="https://github.com/Ainierheokami"><img src="https://avatars.githubusercontent.com/u/43627519?v=4&amp;s=80" width="40" height="40" alt="Ainierheokami" title="Ainierheokami"></a>
  <a href="https://github.com/toriyoni"><img src="https://avatars.githubusercontent.com/u/65063470?v=4&amp;s=80" width="40" height="40" alt="toriyoni" title="toriyoni"></a>
  <a href="https://github.com/wwwhuibei"><img src="https://avatars.githubusercontent.com/u/157893169?v=4&amp;s=80" width="40" height="40" alt="wwwhuibei" title="wwwhuibei"></a>
  <a href="https://github.com/miku3390"><img src="https://avatars.githubusercontent.com/u/255127430?v=4&amp;s=80" width="40" height="40" alt="miku3390" title="miku3390"></a>
  <a href="https://github.com/JahsehXL"><img src="https://avatars.githubusercontent.com/u/173983124?v=4&amp;s=80" width="40" height="40" alt="JahsehXL" title="JahsehXL"></a>
  <a href="https://github.com/carfeii"><img src="https://avatars.githubusercontent.com/u/277509339?v=4&amp;s=80" width="40" height="40" alt="carfeii" title="carfeii"></a>
  <a href="https://github.com/asdf-qwert"><img src="https://avatars.githubusercontent.com/u/1550507?v=4&amp;s=80" width="40" height="40" alt="asdf-qwert" title="asdf-qwert"></a>
  <a href="https://github.com/crwnet"><img src="https://avatars.githubusercontent.com/u/12474679?v=4&amp;s=80" width="40" height="40" alt="crwnet" title="crwnet"></a>
  <a href="https://github.com/jiangshuai377"><img src="https://avatars.githubusercontent.com/u/77150611?v=4&amp;s=80" width="40" height="40" alt="jiangshuai377" title="jiangshuai377"></a>
  <a href="https://github.com/Nanpkin"><img src="https://avatars.githubusercontent.com/u/63274913?v=4&amp;s=80" width="40" height="40" alt="Nanpkin" title="Nanpkin"></a>
</p>
<!-- CONTRIBUTORS:END -->

[查看贡献记录](https://github.com/AlkaidLab/foundation-sunshine/graphs/contributors)
