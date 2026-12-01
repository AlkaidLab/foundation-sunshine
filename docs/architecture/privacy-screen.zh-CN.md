# Windows 实体广告屏

## UU 远程公开了什么

网易把防窥分为两种显示方式。选择「关闭显示屏」时，Windows 主机停用物理输出，由虚拟屏承载桌面。选择「隐私屏保」时，物理输出继续工作，屏保图遮住本地桌面，控制端继续看到远程操作。屏保可从内置图中选择，也能换成自己的图片。Windows 本机默认按 Ctrl + Alt + P 可以临时解除防窥，随后系统锁屏，下次连接仍沿用之前的防窥设置。[网易 UU 远程帮助中心](https://uuyc.163.com/help/20241203/40221_1197692.html)

这份说明足以确认两端看到的画面和本机恢复操作。网易没有披露其捕获 API、屏保窗口的实现、是否使用输入过滤驱动，或屏保模式能拦截哪些类型的本地输入。

## Sunshine 的实现

独占熄屏时，Sunshine 停用实体显示输出，显示器按自身策略进入待机。要在面板上看到广告，显示器必须保持点亮并持续收到有效画面。选择广告模式后，虚拟屏输出桌面，实体屏输出海报。

| 环节 | 行为 |
| --- | --- |
| 启用条件 | 跟随主机时，由 Sunshine 的「实体屏显示广告图」、基地虚拟显示器、独占布局和整屏捕获设置决定。Moonlight V+ Qt 也可以为本次连接明确选择「熄灭实体屏」或「显示隐私图片」，由 Sunshine 准备独占虚拟屏串流。 |
| 分配输出 | 将 ZakoDisplay 设为主屏，保留原来点亮的实体输出。按活动显示路径核对目标设备 ID 和坐标，实体输出与串流区域必须分离。相同分辨率也可能属于不同的屏。 |
| 实体画面 | 在普通 Windows 桌面上为每个需要覆盖的区域创建不抢焦点的置顶窗口。按比例完整显示图片，竖屏和超宽屏有黑边。 |
| 远端画面 | 视频管线绑定本次准备好的虚拟输出，在重建捕获时重新核对设备，防止拔屏或手动切屏后捕获错误的显示器。 |
| 输入 | 普通桌面的键鼠钩子过滤本机物理键鼠，放行注入事件。使用虚拟 HID 鼠标的客户端在此模式下临时改走 `SendInput`，避免远端鼠标也被过滤。 |
| 恢复 | 广告屏随连接持有。最后一份视频连接或待连接票据释放后，清理窗口与钩子，走原有的显示设置恢复流程。图片无法加载、输出重叠或无法安装钩子时，拒绝启动这次受保护的串流。 |

只有虚拟屏的无头主机也可连接。已有应用窗口的位置由 Windows 管理。若应用仍停在广告图后面的扩展屏，远端可用 Alt + Tab 选中窗口，再用 Win + Shift + 左右方向键把窗口移到虚拟屏。

两端的分离来自独立显示输出。Windows 的 `WDA_EXCLUDEFROMCAPTURE` 只对特定系统捕获 API 生效，不宜用作多种捕获后端之间的隐私保证。[活动显示路径](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-querydisplayconfig) · [Windows 窗口捕获排除](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwindowdisplayaffinity)

本机可按 **Ctrl + Alt + Del** 进入 Windows 安全界面。检测到切换至安全桌面或实体屏覆盖失效时，主机结束会话并恢复显示。UAC、安全桌面、直接读取 HID 或手柄的程序及其他软件注入的输入均超出普通桌面键鼠过滤范围。广告窗口在显示布局就绪后绘制。开始连接、热插拔或切换桌面的短暂过渡中，实体屏可能先显示 Windows 自身的画面。[Windows 键盘钩子](https://learn.microsoft.com/en-us/windows/win32/winmsg/lowlevelkeyboardproc) · [注入事件标志](https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-kbdllhookstruct)

键鼠钩子使用独立的消息线程，图片解码和绘制都在另一条线程执行。Windows 若因回调超时静默移除低级钩子，广告图仍可能继续显示，而本机键鼠已恢复。[Windows 低级钩子超时行为](https://learn.microsoft.com/en-us/windows/win32/winmsg/lowlevelkeyboardproc)

## Qt 主机卡片

在 Moonlight V+ Qt 的主机卡片菜单里打开「主机实体屏」。每台主机单独记住选择，启动应用或恢复串流时生效。海报仍由主机上的「隐私屏广告图」指定。

| Qt 选择 | 连接请求 | 主机行为 |
| --- | --- | --- |
| 跟随主机设置（默认） | 省略 `physicalScreenMode` | 使用原有的显示器选择、布局和主机隐私屏设置。 |
| 熄灭实体屏 | `physicalScreenMode=off` | 串流虚拟屏，停用实体显示输出。 |
| 显示隐私图片 | `physicalScreenMode=artwork` | 串流虚拟屏，点亮实体屏显示主机选定的图片，过滤普通本地键鼠输入。 |

支持此扩展的 Windows 主机在 `/serverinfo` 中返回 `FoundationPhysicalScreenModes=1`。Qt 在发送明确的模式之前通过配对的 HTTPS 连接复核主机能力。如果主机降级，Qt 会提示回到主机卡片选择「跟随主机设置」。启动和恢复串流使用相同的参数。

明确选择实体屏行为时，Qt 使用虚拟屏作为采集目标，原先的显示器和布局偏好保留到切回「跟随主机设置」时再用。选择只作用于下次启动或恢复，Sunshine 的配置文件保留原值。多客户端共享同一台主机的显示输出，模式冲突会向新连接返回错误。

## 两端联调

协议回归由 Qt 的 `tests/file_mapping_transport` 覆盖。它通过本机 HTTPS 连接对启动和恢复分别检查三种模式。Sunshine 的 `dynamic_param_protocol_unit_tests` 覆盖参数解析、主机默认值和并发模式兼容性。

实际显示效果需要在装有 ZakoDisplay 的 Windows 主机和另一台 Moonlight 客户端上验证。把一个带时钟的窗口留在虚拟屏上，可以同时检查画面更新与输出隔离。

| 操作 | 主机和客户端应看到的结果 |
| --- | --- |
| Qt 记住主机 A「显示隐私图片」、主机 B「跟随主机设置」，重开客户端 | 两张卡片各自保留选择。连接 A 使用 A 的海报，连接 B 沿用 B 的配置。 |
| 断开串流，在 Qt 把「熄灭实体屏」改为「显示隐私图片」，恢复仍在运行的应用 | 恢复连接后实体屏点亮并显示海报，远端继续显示虚拟屏上的应用。 |
| 选择内置图连接，再改用主机上的自定义图片重新连接 | 所有活动实体屏完整显示指定图片。远端能看到时钟走动，也能点击、输入和拖动窗口。 |
| 在实体键盘输入，在实体鼠标上移动、点击和滚动 | 远端窗口收不到这些普通键鼠操作。客户端执行同样操作仍然有效。 |
| 使用两台实体屏，其中一台竖放或设置不同 DPI | 两台各自完整覆盖。广告窗口不出现在远端；游戏保持焦点。 |
| 在连接中切换采集目标、拔掉一台屏幕或改为镜像 | 客户端不会转而采集实体输出。无法维持覆盖时，会话结束，主机交还本机操作。 |
| 客户端断线但游戏继续运行，或取得连接票据后未建立视频 | 最后一个持有者离开或票据到期后，实体屏和本机键鼠恢复。 |
| 选择不存在的文件，或在串流中从本机按 Ctrl + Alt + Del | 前者应拒绝连接并恢复布局，后者可进入 Windows 安全界面并结束保护会话。 |

## 薇薇海报

Windows 安装包内置六张 1920 × 1080 的 JPEG 海报。角色参考来自项目的[薇薇图标](../../assets/brand/sunshine.png)。

| 预设 | 画面与文案 |
| --- | --- |
| [海上日出](../../src_assets/windows/assets/privacy-screen/sunrise.jpg) | 薇薇带掌机坐上晨班渡轮。「把游戏带去远方」 |
| [深夜电台](../../src_assets/windows/assets/privacy-screen/night-shift.jpg) | 薇薇在城市夜景前主持电台。「深夜也有好信号」 |
| [纸飞机](../../src_assets/windows/assets/privacy-screen/paper-plane.jpg) | 薇薇乘折纸飞机穿过云层。「下一站，开玩」 |
| [别打扰我串流 · 门牌](../../src_assets/windows/assets/privacy-screen/do-not-disturb/door-hanger.jpg) | 「别打扰我串流」门牌主题 |
| [别打扰我串流 · 像素小屋](../../src_assets/windows/assets/privacy-screen/do-not-disturb/pixel-den.jpg) | 「别打扰我串流」像素主题 |
| [别打扰我串流 · 街机漫画](../../src_assets/windows/assets/privacy-screen/do-not-disturb/arcade-comic.jpg) | 「别打扰我串流」街机主题 |
