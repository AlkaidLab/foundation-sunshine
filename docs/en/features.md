# Features and setup

[Project home](../readme/README.en.md) · [Documentation](README.md) · [简体中文](../zh-CN/features.md)

Complete the [first connection in the README](../readme/README.en.md#quick-start) before configuring these features. Each topic explains its purpose, activation, and verification together.

## Video and displays

### HDR and color

Phones, tablets, and TVs have different brightness capabilities. Foundation uses values reported by the client to set a luminance target for that session, preserving the PC's local HDR and color settings by default when using a physical display.

PQ / HLG output, per-frame scene analysis, HDR10+ and HDR Vivid dynamic information are supported. Dolby Vision provides Profile 8.1 / 8.4 negotiation and host metadata injection. Paired devices can have individual brightness settings. Virtual displays can use Windows HDR Calibration results, and physical-display ICC overrides can be restored after a session.

**Enable and check:**

1. Confirm the client, operating system, and display support HDR, then enable it in the client.
2. Select the display and HDR behavior in Sunshine's video settings. Install the virtual display driver first if using a Foundation display.
3. Prefer client-reported brightness in paired-device settings. Use manual brightness or an installed color profile when calibration is needed.
4. Enable scene-adaptive HDR, inspect host runtime status, and check the client's actual format and fallback information.

Host negotiation or injection status does not confirm display output. Dynamic HDR presentation also depends on the client, operating system, display, and encoding path.


### Dynamic resolution and HDR calibration

When the host resolution changes mid-stream, the encoder re-initializes at the new resolution and the client switches seamlessly; disabling the follow option restores upstream Sunshine behavior for clients without the extension.

HDR luminance can be saved per client: virtual displays can adopt Windows HDR Calibration results bound to the paired device, physical-display ICC overrides can be restored after a session, and each paired device remembers its own brightness target.

**Enable and check:**

1. Keep "Follow host resolution changes during the stream" enabled in display modes (default).
2. For virtual displays, run Windows HDR Calibration once, then bind the client on the runtime HDR calibration page and reconnect.
3. Change the host resolution mid-session and confirm the client image follows.


### Foundation virtual displays ZakoDisplay

**No physical monitor is required: create a virtual display and remotely use the PC desktop and games.** [ZakoDisplay](https://github.com/qiin2333/zako-vdd) supports HDR, custom resolution and refresh rate, session-based display creation and cleanup, and per-client display settings.

Choose a virtual-only display, keep the physical display with a virtual extension, make the target display primary, or activate only the selected display. Set portrait orientation for a phone, a suitable resolution for a tablet, or disable the physical displays during remote use.

**Enable and check:**

1. Open virtual display settings in the Foundation Windows desktop GUI and check the driver. If it was omitted during installation or needs repair, use this page to install or repair it.
2. Confirm it is available; reboot Windows if the status requests it.
3. Select the Foundation display in the setup wizard or display settings, then configure resolution, refresh rate, and display layout.
4. Connect from Moonlight, check the image size and Windows layout, and check local display restoration when the session ends.

An exclusive virtual-display stream can turn off the physical monitors or keep them lit to show artwork. For the latter, enable **Show artwork on physical displays** in Sunshine's Windows display settings. Use the one-click setup if the exclusive virtual display and whole-display capture settings are still pending. Under **Privacy screen artwork**, choose a Vivi poster or a local image on the host, then save and connect. Moonlight shows the virtual display while the physical monitors show the artwork. Ordinary local keyboard and mouse input is suppressed. Press **Ctrl + Alt + Del** on the host to reach the Windows security screen.

In Moonlight V+ Qt, right-click the host card and select **Host physical display**. **Use host setting** is the default. Choose **Turn off physical displays** or **Show privacy image** to apply that preference the next time you start or resume a stream on this host. Both choices stream the Foundation virtual display. Choose the artwork on the host.

Supporting clients can also control rotation, Windows scaling, and session resolution. Per-client display settings do not create isolated Windows desktops.

For games that restrict fullscreen choices using the monitor's native EDID, a compatible ZakoVDD driver supports selecting **EDID native resolution** in the WebUI under **Audio/Video → Virtual Display → Advanced**. The default remains 1080p; check the game's fullscreen menu after applying the choice and recreating the display. See the [EDID guide](vdd-edid-native-resolution.md) for supported sizes, session steps, and the limitation when VDD is the only display.


## Capture encoding and performance

Zako Direct takes frames directly from the virtual display. Supported paths borrow GPU frames to reduce capture-stage copies; copying is used when handoff is unavailable, and Desktop Duplication is a fallback if direct capture initialization fails.

Windows Graphics Capture (WGC), Desktop Duplication, and AMD Display Capture are also available. WGC can capture a specific application or frame-interpolation window. AMD Display Capture does not support virtual displays.

**Enable and check:**

1. For a Foundation virtual display, select **Zako Direct** in the capture-method setting.
2. For a single window, select WGC and the window target, then enter its title. WGC requires user mode rather than a SYSTEM service.
3. Select a video codec supported by the client decoder, then inspect the actual capture method and encoder in the logs. Return to automatic capture and default encoding when troubleshooting.

### NVIDIA image enhancements

RTX HDR converts SDR games to HDR output. DLSS NR is an optional pre-encoding image enhancement with live adjustment. Both use additional GPU time.

Install required components in the desktop GUI's image enhancement manager, then enable them per application. Confirm a normal connection before enabling each enhancement and comparing picture quality and latency. RTX HDR does not process native HDR or HLG input. Check availability in the GUI.


Encoding supports NVIDIA NVENC, AMD AMF, Intel Quick Sync, and software fallback, with available video formats depending on the GPU and client. Foundation optimizes capture and encoding, live video adjustments, and network adaptation. Check actual behavior using host status and client performance statistics.

### VRR and input activity boost

With variable refresh rate enabled, the stream frame rate follows the game's actual render rate, and idle frames stop being encoded. Input activity boost raises the encoding cadence for a short window after keyboard or mouse input so the picture follows instantly (enabled by default, 60 FPS target, 150 ms window). It only takes effect when its target raises the current minimum encoding cadence — a 60 FPS boost target with a 60 FPS VRR minimum stays idle.

**Enable and check:**

1. Enable "Variable refresh rate (VRR)" in advanced display settings.
2. Keep "Input activity boost" on when you want maximum responsiveness, and adjust the target FPS and window length if needed.
3. Confirm instant response during fast camera turns in a first-person game.


## Audio and microphone forwarding

Receive PC audio on your client and forward the client's microphone to the PC for voice chat or calls. Opus supports up to 7.1.4 channels; PCM, AC3, and E-AC3 currently support up to 5.1. Packet-loss recovery and continuous audio during silence address network disturbance and playback interruptions.

**Enable and check:**

1. Play audio on the host PC and confirm Windows audio works locally.
2. Select the host audio output in Sunshine. Start with **stereo / Opus** on the client.
3. Once it works, select channels and codecs matching the speakers or receiver. PCM uses more bandwidth; AC3 / E-AC3 passthrough depends on the client and receiving hardware.
4. For the remote microphone, check components and devices in the host device center, grant client microphone permission, enable forwarding, and test with a recording application on the PC.


### Native virtual USB microphone

The host ships its own Sunshine Virtual Microphone: the client's microphone appears in Windows as a regular recording device that games and calling apps can select directly, with no VB-CABLE required. The backend defaults to automatic — USB microphone first, VB-CABLE as fallback; the USB path needs the usbip-win2 component.

**Enable and check:**

1. Check component and backend status in the device center or microphone settings.
2. Enable microphone forwarding on the client and grant microphone permission.
3. Select Sunshine Virtual Microphone in a recording app on the host, or run the built-in microphone route test.


### MAT spatial audio (experimental)

When enabled, the host starts MAT capture automatically and delivers Windows spatial audio (such as Dolby Atmos) to supporting clients as MAT; clients without MAT support keep using regular audio.

**Enable and check:**

1. Enable MAT audio in the audio settings and grant the Windows permission when prompted.
2. After connecting, confirm the status shows MAT in use.
3. The client must support MAT; when it does not, audio is unchanged, so trying it is safe.


## Desktop control panel

Alongside Sunshine's WebUI, Foundation provides a Windows desktop GUI for device components, game libraries, runtime status, logs, and updates.

- **Devices and drivers:** Virtual displays have a dedicated settings page; the device center manages controller, microphone, virtual mouse, and USB transport components. Some components can be selected during host installation.
- **Game libraries:** Scan Steam, Epic, GOG, or local folders, add applications in batches, and manage covers.
- **Runtime management:** Inspect sessions and resource usage, manage host service operation, and check logs and updates.
- **Diagnostics and assistance:** Local log analysis, with optional model-backed log diagnosis, title cleanup, and cover assistance after configuring a model service.

Open it through the Foundation Sunshine shortcut on Windows. A browser WebUI supports regular configuration; driver installation and local scanning require the desktop GUI.


## Keyboard touch and controllers

Precision touchpads, client-side cursors, and text-input context require client support. Pen barrel roll is a protocol extension; owning a pen does not establish client compatibility.


### Low-latency hardware mouse

The host injects mouse input as a virtual hardware device, so games using Raw Input receive mouse events directly — aiming and camera turns skip the system pointer conversion path and feel more responsive.

**Enable and check:**

1. Install the virtual mouse driver from the desktop control panel's input components.
2. The global switch lives in Settings → Input → Virtual mouse driver; a per-app mouse mode (Auto / Virtual mouse / SendInput) is also available in application settings.
3. Confirm responsiveness in a mouse-driven game; if anything misbehaves, switch that game's mouse mode to SendInput first — Auto follows the global setting, which still uses the virtual mouse when it is enabled.

Without the driver or with the switch off, Foundation falls back to system input and keeps working. Windows only.


### Precision touchpad and native pen input

The client's full touchpad frame, including multi-finger gestures, can reach the host as a precision touchpad, and pen and touch can arrive as real pen and touch input instead of mouse movement. High-resolution scroll events are also forwarded for finer wheel control.

**Enable and check:**

1. Enable "Precision touchpad" and "Native pen/touch support" in Settings → Input.
2. Use a client that supports the extensions (Moonlight V+, VoidLink, and others).
3. Confirm touch and pen strokes with a drawing or gesture app on the host; disable the native switch for older apps that ignore pen and touch.

The precision touchpad requires Windows 11; pen barrel roll is a client protocol extension.


### DSU motion server

When enabled, the host runs a DSU (cemuhook) server that forwards the client controller's gyroscope and accelerometer data to emulators, so Yuzu, Ryujinx, and similar tools can read motion directly.

**Enable and check:**

1. Enable the DSU server in Settings → Input; the default port is 26760.
2. Enable DSU in the emulator's motion settings, using the host's LAN address and port 26760.
3. Move the controller and confirm motion inside the emulator.

The client controller needs its own gyroscope; "Emulate a DS4 when the client gamepad reports motion" is also available.


### DualSense and virtual controllers

Foundation Sunshine provides a DualSense device component. Install it in **Device center → Controllers** to expose a native DualSense on the host PC, allowing supported games to use adaptive triggers, audio haptics, lighting, and touchpad features as they would with a USB-connected controller. Feedback also requires a compatible client and connection method.

**Enable and check:**

1. Install the DualSense component in the device center and confirm it is available.
2. Choose a global controller type or a per-game DualSense override. Xbox 360 and DualShock 4 are also available.
3. Connect the physical controller to the client device, start the remote session, and check buttons and sticks first.
4. Test feedback in a game that supports the relevant features. Audio haptics need matching transport components; follow the device center prompts.

Type changes apply to newly created virtual controllers. For unwanted desktop or menu scrolling after installing the DS5 component, see the [FAQ](faq.md#windows-desktop-or-menus-scroll-after-installing-the-simulated-ds5-component).

The web UI also provides a DualSense tuning page: 107 parameters covering stick and trigger curves, motion filtering and orientation, haptic modes, lighting, audio routing, and input report rates, with per-client tuning profiles that apply immediately to controllers already streaming. Save separate profiles for different scenarios and let each device pick its own. Windows release builds ship 98 host-side parameters; see docs/ds5-tuning-profile/.


## USB wired streaming

iPad discovers, pairs, and streams over a USB cable with no Wi-Fi involved — a good fit when connection stability matters. USB peripheral forwarding and client microphone return work alongside the session.

**Enable and check:**

1. Set `usb_wired_streaming_enabled = enabled` in sunshine.conf, save, and restart Sunshine.
2. Install the VoidLink client on the iPad and connect it with a data cable (Apple Mobile Device Service required).
3. Choose the USB connection on VoidLink's host page; enter the PIN on the host when pairing for the first time.
4. Turn the iPad's Wi-Fi off and confirm streaming still works.

Android and PC USB streaming are marked as in development in the interface. Technical details live in docs/usb-stream-tunnel.md.


## Desktop integration and session control
Clipboard sync supports text and images in both directions. Files and folders can be copied between the host and Moonlight for Windows in both directions: only their names and sizes are sent when copied, and each file is transferred when pasted (on the host, files are read as the signed-in user; files a client copied are fetched from it chunk by chunk over the stream). Shared folders expose selected directories with paired-device permissions. Enable the capability and configure directories and permissions on the host, then use the client's clipboard or host-files entry. USB forwarding needs transport components and explicit device authorization.



Supporting clients can adjust bitrate, frame rate, and resolution during a connection. Adaptive bitrate and video loss protection use client feedback; they do not configure network reachability between the devices.

Complete the local connection first, then enable adaptive bitrate or adjust video settings. Start by lowering bitrate for an unstable network, record loss and latency, and adjust one setting at a time. Preset host commands, sleep, optional app cleanup after the last video session, and Webhook notifications are additional session settings.


### Network diagnostics and automatic FEC

The network overview checks host-client reachability automatically; the external check probes public addresses when you run it, helping explain why an internet connection fails and suggesting next steps.

Automatic FEC picks the video protection percentage from client loss feedback (off by default): enable it in Web UI → Configuration → Network and let clients use "follow host", or set a fixed percentage on the client, which always takes priority.

**Enable and check:**

1. Run the check from the control panel's network overview and follow its suggestions.
2. For cross-network use, enable automatic FEC or set a client-side percentage, then reconnect.
3. Compare stutter and interruptions on a weak network before and after.


### Game launch splash

Between starting a game and its window appearing, the streamed display shows the game's name and current stage instead of a black screen; enabled by default.

**Enable and check:**

1. Confirm "Launch splash" is on in Settings → General.
2. Start a slow-loading game and confirm the name and progress appear on the streamed display.


### Screen-off streaming and Away Mode

Screen-off streaming blanks every physical display during the session and restores the original layout afterwards; the display page offers one-click setup. Away Mode turns the display off when the client sends a sleep command while the system keeps running, then wakes instantly and exits automatically on the next stream request — ideal for an always-ready streaming host.

**Enable and check:**

1. Use the screen-off "one-click setup" on the display page; it applies after saving.
2. Choose "Away Mode (display off, instant wake)" as the sleep mode.
3. During a stream, confirm the physical screen is dark while the remote picture is live; after disconnecting, confirm the displays return, then sleep and reconnect to confirm instant wake.


## Other integrations and experimental features

- **Moonlight Web:** The desktop GUI can download, configure, and start a separate third-party browser client. Sunshine's management webpage is not itself a remote desktop client.
- **QR pairing:** An experimental LAN feature requiring a scanning client. New users should follow PIN pairing in the README.
- **PyroWave:** An experimental video path requiring a matching client (Moonlight V+ Android) and runtime components; progressive sending (`pyrowave_progressive`) can further reduce first-frame waits and needs per-GPU, per-link measurement.
- **AMD VPE (experimental):** On compatible AMD GPUs, VPE hardware is preferred for SDR / HDR frame conversion with an HLG prepass; unsupported configurations automatically fall back to the shader path.

See [development](development.md) for implementation and build entry points.
