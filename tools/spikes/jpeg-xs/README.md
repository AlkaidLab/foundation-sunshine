# JPEG XS 逐片发送与 PyroWave 的 4K 对照

2026-11-30，Windows，Ryzen 7 7840HS 与 Radeon 780M（驱动 32.0.32029.2010）。Sunshine `ee3752184`，PyroWave `cc91cbf63`，SVT-JPEG-XS `01daf58f8`。实验独立于 Sunshine 构建和会话协商。

在相同 JPEG XS 编码参数、码量和解码器下，仅把发送时点从整帧完成移到每片完成，首个图像包的中位数提前了 5.30 ms，整帧解码完成的中位数提前了 4.63 ms。下一步值得在真实链路验证编码、传输、解码的重叠收益。当前软件实现和测试条件尚不足以支持 4K120 单帧时限。

## 测量结果

不定速运行，三种模式各 128 帧。表内为中位数 / P95，单位 ms，均从编码提交前计时。每轮先预热 8 帧，正式数据来自两轮顺序相反的独立进程，P95 取合并样本的升序第 122 个值。

| 发送路径 | 首个图像数据报发送返回 | 接收端读到末包 | 完整解码到 CPU 像素 | 编码字节/帧 |
| --- | ---: | ---: | ---: | ---: |
| JPEG XS 等整帧 | 5.75 / 13.23 | 13.36 / 24.06 | 13.90 / 24.83 | 518,400 |
| JPEG XS 逐片 | 0.45 / 1.52 | 8.77 / 20.96 | 9.27 / 21.70 | 518,400 |
| PyroWave，D3D11 输入 | 6.29 / 9.89 | 12.45 / 18.32 | 17.89 / 24.23 | 518,328–518,392 |

JPEG XS 两组每帧均为 406 个数据报，对应输入的完整解码亮度平面哈希一致。PyroWave 每帧 463–479 个数据报。以 120 fps 折算，三组纯编码载荷均约 **498 Mbit/s**。加上本实验的 4 字节标记、UDP 和 IPv4 基本头后，JPEG XS 约 **510 Mbit/s**，PyroWave 约 **512 Mbit/s**。这些数值是满帧率预算，实际交付帧数见下表。此单一码率下，四张合成图的亮度 PSNR 中位数为 JPEG XS 28.49 dB、PyroWave 28.36 dB，未做主观画质评测。

另做 120 Hz 定时供帧，两轮各提供 240 个源帧时隙，每次只允许一帧在途。上一帧完成后选最新时隙，跳过过期时隙。时限按该源帧的计划生成时间至完整解码计算，包含接收线程启动和等待。末帧允许在供帧窗口结束后解完。

| 发送路径 | 完整解码 / 提供的时隙 | 在 8.33 ms 内解完 / 提供的时隙 |
| --- | ---: | ---: |
| JPEG XS 等整帧 | 335 / 480 | 0 / 480 |
| JPEG XS 逐片 | 374 / 480 | 15 / 480 |
| PyroWave，D3D11 输入 | 234 / 480 | 0 / 480 |

这组计数描述单帧在途时的交付能力。真实双机分摊 CPU/GPU 负载、允许多帧并行时，吞吐和时延都可能不同。两轮逐片组分别交付 207 和 167 帧，尾延迟也应在目标设备上复测。[逐帧原始数据](samples.csv)

## 实验边界

- 输入为四张循环使用的 3840×2160、8-bit YUV 4:2:0 图，含平移纹理、渐变和静止细线。JPEG XS 从已准备好的 CPU 平面开始，PyroWave 从预上传且已导入 Vulkan 的 D3D11 平面开始。两者都省略了桌面捕获与色彩转换，JPEG XS 也省略了从捕获纹理回读的成本。
- JPEG XS 使用帧内编码、0.5 bpp、16 行一片，编码和解码各 8 个线程。两个组都从同一 API 取出帧头和 135 个切片，都在每个 UDP 数据报到达时推进解码。整帧组只延后发送，无额外整帧复制。首包统计排除了单独的帧头。整个实验未启用 TDC 或第三版的切片同步元数据扩展。[SVT 逐片输出说明](https://github.com/OpenVisualCloud/SVT-JPEG-XS/blob/01daf58f85a5d1495011e2e151db574d5e857279/documentation/encoder/EncoderSnippets.md) · [JPEG XS 版本与修订](https://jpeg.org/jpegxs/workplan.html)
- PyroWave 使用同适配器 D3D11/Vulkan 共享纹理与时间线信号量，提交 GPU 编码、等待释放、计算原生包数并分包。客户端逐包推送，最后同步解码回 CPU。该回读进入解码耗时。两种编解码器的输入位置和解码实现不同，判断发送时点的因果收益应看 JPEG XS 的两行。
- 三组均使用实际 IPv4 UDP 回环，编码载荷每报最多 1,344 字节，另带 4 字节序号及结束标记。接收端逐包校验顺序、帧结束标记、总长度和计数。末包时间取自应用层收到数据的时刻。实验省略网卡、USB 隧道、网络包节奏、加密、FEC、正式 PYRF/RTP 封装及客户端呈现。JPEG XS 的标准 RTP 互通可按 RFC 9134 的 slice packetization mode 单独验证。[RFC 9134 §4.3](https://www.rfc-editor.org/rfc/rfc9134.html#section-4.3)

## 对 Sunshine 的含义

基线版本的 PyroWave 主机先等 GPU 完成，再计算整帧包数并生成包。主机传输层随后按整帧发布，Moonlight 的 PyroWave 接收端等重组完成才提交。[基线 GPU 等待与分包](https://github.com/AlkaidLab/foundation-sunshine/blob/ee37521844da7980c13847842c6312db1c0fec70/src/platform/windows/pyrowave/gpu_encoder.cpp#L408) · [基线传输层发布](https://github.com/AlkaidLab/foundation-sunshine/blob/ee37521844da7980c13847842c6312db1c0fec70/src/platform/windows/pyrowave/transport.cpp#L199) · [客户端完整性判断](https://github.com/qiin2333/moonlight-common-c/blob/61dcbc33165430637b8e5b9855e4c36c80898082/src/VideoDepacketizer.c#L1297)

下方的 PyroWave 对照验证了提前读取 GPU 数据块的时机。要测呈现收益，还需在同一对主机和客户端上，通过有线 LAN 或 Direct USB 对照渐进与整帧发送，分别记录首个图像包、完整解码、首次呈现和 8.33 ms 内交付的帧数。

## 复现

### PyroWave 渐进输出实现

Windows GPU 实现使用仓库固定版本的 PyroWave 渐进编码扩展，保留了原生序列头、块顺序和 PYRF 格式。第一批 GPU 工作按同一量化结果算出整帧长度、写出低频块，第二批填入细节。生产路径先发布已完整打包的 PYRF 前缀，随后提供含全部数据和校验包的完整帧。如果前缀已发出，广播线程从相应包位置继续。每帧单独记录前缀状态，广播线程可以同时服务其他会话。[扩展接口](https://github.com/AlkaidLab/pyrowave/blob/38b961aa3a63e86aeae0e52e381db1be9f2774b1/pyrowave_progressive.h) · [Sunshine 配置](../../../src/pyrowave/README.md)

在同一台 780M 上补做了 PyroWave 对照，两种模式均按最多 1,344 字节发送 UDP 载荷，在接收端收齐后调用原解码器。每组两轮各 96 帧，顺序为整帧、渐进、渐进、整帧。样本为 3840×2160 合成帧，预算 518,400 字节/帧。两组实际码量和完整解码亮度哈希逐帧一致。

| GPU 输出 | 首个图像包 P50 / P95 | 收齐整帧 P50 / P95 | 解码到 CPU P50 / P95 |
| --- | ---: | ---: | ---: |
| 整帧 | 5.94 / 8.61 ms | 10.38 / 13.33 ms | 15.31 / 19.53 ms |
| 渐进 | 5.46 / 7.55 ms | 9.91 / 12.65 ms | 14.57 / 17.33 ms |

渐进组首个图像包发送返回后立即读取 D3D11 共享 fence，两轮分别有 66/96 和 80/96 帧尚未到达整帧释放值。另用平坦画面、运动纹理和逐帧切换的四种码量预算，在同一次 GPU 编码上逐字节对照渐进输出与原生整帧分包输出。16 个正式样本均一致。这些时延来自 GPU、UDP 回环和解码器。正式 PYRF 打包、队列替换和丢包恢复由独立的传输测试覆盖。真实网络与屏幕呈现仍需在目标设备上测量。[PyroWave 逐帧数据](pyrowave-progressive.csv)

最终构建按 120 Hz 定时供帧，在每次仅一帧在途的条件下，两组都解完了 257/480 帧。两组在 8.33 ms 时限内的交付数均为 0。本机首包和解码尾延迟的改善，尚未带来这一场景下的交付帧数增长。

### 构建与运行

在 Windows 仓库根目录执行以下 PowerShell 命令。需要 Python 3、MSYS2 UCRT64 的 GCC/CMake/Ninja/NASM、可用的 Vulkan/D3D11 互操作 GPU，以及同一工具链配置好的 Sunshine 构建目录（示例使用 `build-tests`）。

```powershell
$env:Path = "C:/msys64/ucrt64/bin;$env:Path"
$work = Join-Path $env:TEMP ("sunshine-xs-" + [guid]::NewGuid().ToString("N"))
$svt = Join-Path $work "svt"
git clone https://github.com/OpenVisualCloud/SVT-JPEG-XS.git $svt
git -C $svt checkout 01daf58f85a5d1495011e2e151db574d5e857279
cmake --build build-tests --target pyrowave-c-api-static
./tools/spikes/jpeg-xs/build.ps1 -SvtSource $svt -WorkDir $work -SunshineBuild build-tests
python tools/spikes/jpeg-xs/run.py "$work/probe.exe" "$work/samples.csv"
python tools/spikes/jpeg-xs/run.py "$work/probe.exe" "$work/pyrowave.csv" --pyrowave --frames 96
& "$work/probe.exe" pyro-verify 16
```

脚本检查两组 JPEG XS 按输入相位匹配的字节数、数据报数和亮度哈希。不定速样本校验全幅亮度，定时样本每隔 509 个像素取一个值，减少校验对下一时隙的干扰。CSV 中 `source_to_decode_ms` 在不定速模式下为 `-1`。单独冒烟可运行 `probe.exe xs-stream 4`。加上 `paced` 后数量参数表示 120 Hz 的源帧时隙数。
