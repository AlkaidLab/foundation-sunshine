# Configuration
Sunshine will work with the default settings for most users. In some cases you may want to configure Sunshine further.

The default location for the configuration file is listed below. You can use another location if you
choose, by passing in the full configuration file path as the first argument when you start Sunshine.

**Example**
```bash
sunshine ~/sunshine_config.conf
```

The default location of the `apps.json` is the same as the configuration file. You can use a custom
location by modifying the configuration file.

**Default Config Directory**

| OS      | Location                                        |
|---------|-------------------------------------------------|
| Linux   | @code{}~/.config/sunshine@endcode               |
| macOS   | @code{}~/.config/sunshine@endcode               |
| Windows | @code{}%ProgramFiles%\\Sunshine\\config@endcode |

Although it is recommended to use the configuration UI, it is possible manually configure Sunshine by
editing the `conf` file in a text editor. Use the examples as reference.

### Remote connection

Edit `remote_connect/remote-connect.json` in Sunshine's application data directory,
beside `remote-host-key.json`. Sunshine creates the file with restricted access. EasyTier is
disabled by default. Set a Sunshine Web UI username and password before enabling it.

The following example shows a new host with one saved node. Replace the example address with
your own secure-mode EasyTier server. On an existing host, keep the generated identity fields.

~~~json
{
  "version": 1,
  "providers": {
    "easytier": {
      "enabled": false,
      "virtual_ip": "",
      "network_name": "",
      "network_secret": "",
      "peer": "udp://server.example:11010",
      "profile": "",
      "custom_peer": "udp://server.example:11010",
      "custom_backup_peers": [],
      "saved_peers": ["udp://server.example:11010"],
      "peer_names": {"udp://server.example:11010": "Home node"},
      "disabled_clients": []
    }
  }
}
~~~

Sunshine generates `virtual_ip`, `network_name`, and `network_secret` for the host's network.
To turn off remote access, set `enabled` to `false` and keep those values. If the host key exists
and the network identity is missing, restore the configuration from a private backup. Sunshine
rejects incomplete identity changes, including attempts to clear these fields during a reload.

The Web UI accepts `host:port` for UDP and normalizes addresses when you save them. If you edit
the file by hand, Sunshine rejects addresses that are not already in canonical form. Use
`udp://host:port` or `tcp://host:port` with a lowercase scheme, a lowercase ASCII domain name
without a trailing dot (Punycode for internationalized names), and a port from 1 to 65535
without leading zeros. For IPv6, enclose the address in brackets. When in doubt, save the node
in the Web UI and copy the exact address from `saved_peers`.

Save up to 128 addresses in `saved_peers`. Optional names in `peer_names` appear only on the host.
Choose one saved address as the primary node in `custom_peer` and up to two other saved addresses
in `custom_backup_peers`. Bind at least one node before enabling EasyTier.

Keep the legacy fields `peer` and `profile`. When you change node bindings in the Web UI, Sunshine
copies the primary address to `peer` for older hosts. If you edit `custom_peer` by hand, update
`peer` to match, including when clearing the address. Restarting Sunshine or applying the file
leaves `peer` unchanged, so an older host could use the previous node after a rollback.

Sunshine imports `peer` when reading files that predate the node list. It writes version 2
when `disabled_clients` lists paused devices or a network reset is pending.

After editing, restart Sunshine or apply the saved settings with an authenticated WebUI POST to
`/api/remote-connect/apply` (JSON body `{}`). Changing the bound nodes restarts EasyTier and may
briefly disconnect remote clients. Renaming a node or editing an unbound node keeps the connection
running. Command-line overrides apply only to the current process. Back up the file privately and
keep it out of support logs. Sunshine stores the host key and device authorizations separately.

### Windows capture session

The GUI independently selects the active interactive user, preferring the console and falling back
to an active RDP user, and receives permission to read that user's local authentication token.

Capture uses the console by default. Set `session_binding = 0` in `sunshine.conf` to use automatic
selection, or `1` to explicitly select the console. Restart the Sunshine service after changing this
setting. A console without a signed-in user may show the Windows sign-in screen and does not
provide the desktop of a separate RDP session.

## [General](https://localhost:47990/config/#general)

### [locale](https://localhost:47990/config/#locale)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The locale used for Sunshine's user interface.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            en
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            locale = en
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="20">Choices</td>
        <td>bg</td>
        <td>Bulgarian</td>
    </tr>
    <tr>
        <td>cs</td>
        <td>Czech</td>
    </tr>
    <tr>
        <td>de</td>
        <td>German</td>
    </tr>
    <tr>
        <td>en</td>
        <td>English</td>
    </tr>
    <tr>
        <td>en_GB</td>
        <td>English (UK)</td>
    </tr>
    <tr>
        <td>en_US</td>
        <td>English (United States)</td>
    </tr>
    <tr>
        <td>es</td>
        <td>Spanish</td>
    </tr>
    <tr>
        <td>fr</td>
        <td>French</td>
    </tr>
    <tr>
        <td>it</td>
        <td>Italian</td>
    </tr>
    <tr>
        <td>ja</td>
        <td>Japanese</td>
    </tr>
    <tr>
        <td>pt</td>
        <td>Portuguese</td>
    </tr>
    <tr>
        <td>ru</td>
        <td>Russian</td>
    </tr>
    <tr>
        <td>sv</td>
        <td>Swedish</td>
    </tr>
    <tr>
        <td>tr</td>
        <td>Turkish</td>
    </tr>
    <tr>
        <td>zh</td>
        <td>Chinese (Simplified)</td>
    </tr>
    <tr>
        <td>zh_TW</td>
        <td>Chinese (Traditional)</td>
    </tr>
</table>

### [sunshine_name](https://localhost:47990/config/#sunshine_name)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The name displayed by Moonlight.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">PC hostname</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            sunshine_name = Sunshine
            @endcode</td>
    </tr>
</table>

### [min_log_level](https://localhost:47990/config/#min_log_level)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The minimum log level printed to standard out.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            info
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            min_log_level = info
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="7">Choices</td>
        <td>verbose</td>
        <td>All logging message.
            @attention{This may negatively affect streaming performance.}</td>
    </tr>
    <tr>
        <td>debug</td>
        <td>Debug log messages and higher.
            @attention{This may negatively affect streaming performance.}</td>
    </tr>
    <tr>
        <td>info</td>
        <td>Informational log messages and higher.</td>
    </tr>
    <tr>
        <td>warning</td>
        <td>Warning log messages and higher.</td>
    </tr>
    <tr>
        <td>error</td>
        <td>Error log messages and higher.</td>
    </tr>
    <tr>
        <td>fatal</td>
        <td>Only fatal log messages.</td>
    </tr>
    <tr>
        <td>none</td>
        <td>No log messages.</td>
    </tr>
</table>

### global_prep_cmd

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            A list of commands to be run before/after all applications.
            If any of the prep-commands fail, starting the application is aborted.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            []
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            global_prep_cmd = [{"do":"nircmd.exe setdisplay 1280 720 32 144","undo":"nircmd.exe setdisplay 2560 1440 32 144"}]
            @endcode</td>
    </tr>
</table>

### [notify_pre_releases](https://localhost:47990/config/#notify_pre_releases)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Whether to be notified of new pre-release versions of Sunshine.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            notify_pre_releases = disabled
            @endcode</td>
    </tr>
</table>

### [pin_prompt](https://localhost:47990/config/#pin_prompt)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Where a pairing request asks for its PIN. <code>fullscreen</code> opens the control panel's full-screen
            PIN entry; <code>panel</code> opens the control panel on its own pairing page instead. The control panel
            reads the saved value each time a client asks to pair, so a change applies to the next request without
            restarting Sunshine. It applies to pairing requests handled by the Foundation Panel; when the host's own
            tray handles them because no Panel is running, the Web UI <code>/pin</code> page still opens.
        </td>
    </tr>
    <tr>
        <td>Choices</td>
        <td colspan="2">
            <table>
                <tr><td>fullscreen</td><td>Full-screen PIN entry</td></tr>
                <tr><td>panel</td><td>Enter the PIN on the control panel's pairing page</td></tr>
            </table>
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            fullscreen
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            pin_prompt = panel
            @endcode</td>
    </tr>
</table>

### [stop_on_last_video_session](https://localhost:47990/config/#stop_on_last_video_session)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            When enabled, Sunshine ends the application and restores the display when all clients disconnect.
            Internally, the action is triggered when the last video session ends; any remaining control-only
            sessions are closed as part of the same cleanup. Save and apply the setting for it to take effect.
            When disabled, the existing Resume behavior is kept.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            stop_on_last_video_session = disabled
            @endcode</td>
    </tr>
</table>

### widget_token

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Access token for the local Game Bar widget endpoints (<code>/api/widget/state</code> and
            <code>/api/widget/action</code>). These endpoints are loopback-only and require the
            <code>X-Sunshine-Token</code> request header to match this value. When left empty the
            widget endpoints stay disabled (404). This field is not editable from the Web UI;
            set it manually in <code>sunshine.conf</code> and restart Sunshine. Generate a random
            value (for example a UUID) when enabling it. See <code>gamebar-widget/README.md</code>
            for the widget-side setup.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            widget_token = 5f1e9a3c-2b7d-4e6a-9c1f-8a2b3d4e5f60
            @endcode</td>
    </tr>
</table>

### telemetry_consent

<table>
    <tr><td>Description</td><td>Usage statistics: counts of what is used and numbers about how streams perform, sent to the developers' own server (api.example.com). What is sent and what is never sent: <a href="privacy_telemetry.md">privacy_telemetry.md</a>. Changed in the control panel or the Web UI under About › Privacy; the change takes effect at once.</td></tr>
    <tr><td>Default</td><td><code>on</code></td></tr>
    <tr><td>Example</td><td><code>telemetry_consent = off</code></td></tr>
</table>

### telemetry_errors

<table>
    <tr><td>Description</td><td>Error reports: error records with personal details removed, and crash reports. A stored <code>telemetry_consent = off</code> from the earlier single choice also reads as off here until this key is set to <code>on</code>.</td></tr>
    <tr><td>Default</td><td><code>on</code></td></tr>
    <tr><td>Example</td><td><code>telemetry_errors = off</code></td></tr>
</table>

### telemetry_endpoint

<table>
    <tr><td>Description</td><td>The server the statistics and error reports go to (for a test server). Batches are posted to <code>&lt;endpoint&gt;/v1/events</code>.</td></tr>
    <tr><td>Default</td><td><code>https://api.example.com</code></td></tr>
    <tr><td>Example</td><td><code>telemetry_endpoint = http://127.0.0.1:8787</code></td></tr>
</table>

## [Input](https://localhost:47990/config/#input)

### [controller](https://localhost:47990/config/#controller)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Whether to allow controller input from the client.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            controller = enabled
            @endcode</td>
    </tr>
</table>

### [gamepad](https://localhost:47990/config/#gamepad)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The type of gamepad to emulate on the host.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            auto
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            gamepad = auto
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="6">Choices</td>
        <td>ds4</td>
        <td>DualShock 4 controller (PS4)
            @note{This option applies to Windows only.}</td>
    </tr>
    <tr>
        <td>ds5</td>
        <td>DualSense controller (PS5)
            @note{On Windows, this option requires the optional DualSense component. If the component is unavailable, Sunshine falls back to automatic gamepad selection. Saved changes apply to newly allocated controllers without restarting Sunshine.}</td>
    </tr>
    <tr>
        <td>switch</td>
        <td>Switch Pro controller
            @note{This option applies to Linux only.}</td>
    </tr>
    <tr>
        <td>x360</td>
        <td>Xbox 360 controller
            @note{This option applies to Windows only.}</td>
    </tr>
    <tr>
        <td>xone</td>
        <td>Xbox One controller
            @note{This option applies to Linux only.}</td>
    </tr>
</table>

### [ds4_back_as_touchpad_click](https://localhost:47990/config/#ds4_back_as_touchpad_click)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Allow Select/Back inputs to also trigger DS4 touchpad click. Useful for clients looking to
            emulate touchpad click on Xinput devices.
            @hint{Only applies when gamepad is set to ds4 manually. Unused in other gamepad modes.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            ds4_back_as_touchpad_click = enabled
            @endcode</td>
    </tr>
</table>

### [motion_as_ds4](https://localhost:47990/config/#motion_as_ds4)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            If a client reports that a connected gamepad has motion sensor support, emulate it on the
            host as a DS4 controller.
            <br>
            <br>
            When disabled, motion sensors will not be taken into account during gamepad type selection.
            @hint{Only applies when gamepad is set to auto.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            motion_as_ds4 = enabled
            @endcode</td>
    </tr>
</table>

### Windows DSU motion server

On Windows, set `enable_dsu_server` to `enabled` to provide CemuHook motion data to an emulator
running on the Sunshine host. The DSU server starts when Sunshine receives a motion sample
for an emulated DualShock 4 controller. In the emulator, use `127.0.0.1` and the configured
`dsu_server_port` (default UDP port `26760`). The server binds to IPv4 loopback because CemuHook
does not authenticate clients. Change setups that used the host's LAN address to use
`127.0.0.1`, and restart Sunshine after changing the DSU settings.

DSU exposes up to four motion-capable controllers. It assigns a slot on the first motion
sample and keeps that slot until the controller disconnects. Each connection gets a new
virtual MAC address. MAC-based clients need to rediscover the controller after it reconnects.

### [touchpad_as_ds4](https://localhost:47990/config/#touchpad_as_ds4)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            If a client reports that a connected gamepad has a touchpad, emulate it on the host
            as a DS4 controller.
            <br>
            <br>
            When disabled, touchpad presence will not be taken into account during gamepad type selection.
            @hint{Only applies when gamepad is set to auto.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            touchpad_as_ds4 = enabled
            @endcode</td>
    </tr>
</table>

### [back_button_timeout](https://localhost:47990/config/#back_button_timeout)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            If the Back/Select button is held down for the specified number of milliseconds,
            a Home/Guide button press is emulated.
            @tip{If back_button_timeout < 0, then the Home/Guide button will not be emulated.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            -1
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            back_button_timeout = 2000
            @endcode</td>
    </tr>
</table>

### [keyboard](https://localhost:47990/config/#keyboard)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Whether to allow keyboard input from the client.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            keyboard = enabled
            @endcode</td>
    </tr>
</table>

### [key_repeat_delay](https://localhost:47990/config/#key_repeat_delay)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The initial delay, in milliseconds, before repeating keys. Controls how fast keys will
            repeat themselves.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            500
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            key_repeat_delay = 500
            @endcode</td>
    </tr>
</table>

### [key_repeat_frequency](https://localhost:47990/config/#key_repeat_frequency)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How often keys repeat every second.
            @tip{This configurable option supports decimals.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            24.9
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            key_repeat_frequency = 24.9
            @endcode</td>
    </tr>
</table>

### [always_send_scancodes](https://localhost:47990/config/#always_send_scancodes)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Sending scancodes enhances compatibility with games and apps but may result in incorrect keyboard input
            from certain clients that aren't using a US English keyboard layout.
            <br>
            <br>
            Enable if keyboard input is not working at all in certain applications.
            <br>
            <br>
            Disable if keys on the client are generating the wrong input on the host.
            @caution{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            always_send_scancodes = enabled
            @endcode</td>
    </tr>
</table>

### [key_rightalt_to_key_win](https://localhost:47990/config/#key_rightalt_to_key_win)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">It may be possible that you cannot send the Windows Key from Moonlight directly. In those cases it may be useful to
            make Sunshine think the Right Alt key is the Windows key.
            </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            key_rightalt_to_key_win = enabled
            @endcode</td>
    </tr>
</table>

### [mouse](https://localhost:47990/config/#mouse)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Whether to allow mouse input from the client.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            mouse = enabled
            @endcode</td>
    </tr>
</table>

### [high_resolution_scrolling](https://localhost:47990/config/#high_resolution_scrolling)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            When enabled, Sunshine will pass through high resolution scroll events from Moonlight clients.
            <br>
            This can be useful to disable for older applications that scroll too fast with high resolution scroll
            events.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            high_resolution_scrolling = enabled
            @endcode</td>
    </tr>
</table>

### [native_pen_touch](https://localhost:47990/config/#native_pen_touch)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            When enabled, Sunshine will pass through native pen/touch events from Moonlight clients.
            <br>
            This can be useful to disable for older applications without native pen/touch support.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            native_pen_touch = enabled
            @endcode</td>
    </tr>
</table>

### [native_pen_touch](https://localhost:47990/config/#native_pen_touch)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Sometimes it may be useful to map keybindings. Wayland won't allow clients to capture the Win Key
            for example.
            @tip{See [virtual key codes](https://docs.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes)}
            @hint{keybindings needs to have a multiple of two elements.}
            @note{This option is not available in the UI. A PR would be welcome.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            [
              0x10, 0xA0,
              0x11, 0xA2,
              0x12, 0xA4
            ]
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            keybindings = [
              0x10, 0xA0,
              0x11, 0xA2,
              0x12, 0xA4,
              0x4A, 0x4B
            ]
            @endcode</td>
    </tr>
</table>

## [Audio/Video](https://localhost:47990/config/#audio-video)

### [audio_sink](https://localhost:47990/config/#audio_sink)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The name of the audio sink used for audio loopback.
            @tip{To find the name of the audio sink follow these instructions.
            <br>
            <br>
            **Linux + pulseaudio:**
            <br>
            @code{}
            pacmd list-sinks | grep "name:"
            @endcode
            <br>
            <br>
            **Linux + pipewire:**
            <br>
            @code{}
            pactl info | grep Source
            # in some causes you'd need to use the `Sink` device, if `Source` doesn't work, so try:
            pactl info | grep Sink
            @endcode
            <br>
            <br>
            **macOS:**
            <br>
            Sunshine can only access microphones on macOS due to system limitations.
            To stream system audio use
            [Soundflower](https://github.com/mattingalls/Soundflower) or
            [BlackHole](https://github.com/ExistentialAudio/BlackHole).
            <br>
            <br>
            **Windows:**
            <br>
            Enter the following command in command prompt or PowerShell.
            @code{}
            %ProgramFiles%\Sunshine\tools\audio-info.exe
            @endcode
            If you have multiple audio devices with identical names, use the Device ID instead.
            On Windows, an empty value captures the current default device and follows default-device
            changes during a stream. A selected device remains the capture endpoint even when the
            Windows default device changes.
            }
            @attention{If you want to mute the host speakers, use
            [virtual_sink](#virtual_sinkhttpslocalhost47990configvirtual_sink) instead.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Sunshine will select the default audio device.</td>
    </tr>
    <tr>
        <td>Example (Linux)</td>
        <td colspan="2">@code{}
            audio_sink = alsa_output.pci-0000_09_00.3.analog-stereo
            @endcode</td>
    </tr>
    <tr>
        <td>Example (macOS)</td>
        <td colspan="2">@code{}
            audio_sink = BlackHole 2ch
            @endcode</td>
    </tr>
    <tr>
        <td>Example (Windows)</td>
        <td colspan="2">@code{}
            audio_sink = Speakers (High Definition Audio Device)
            @endcode</td>
    </tr>
</table>

### [virtual_sink](https://localhost:47990/config/#virtual_sink)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The audio device that's virtual, like Steam Streaming Speakers. This allows Sunshine to stream audio,
            while muting the speakers.
            @tip{See [audio_sink](#audio_sinkhttpslocalhost47990configaudio_sink)!}
            @tip{These are some options for virtual sound devices.
            * Stream Streaming Speakers (Linux, macOS, Windows)
              * Steam must be installed.
              * Enable [install_steam_audio_drivers](#install_steam_audio_drivershttpslocalhost47990configinstall_steam_audio_drivers)
                or use Steam Remote Play at least once to install the drivers.
            * [Virtual Audio Cable](https://vb-audio.com/Cable) (macOS, Windows)
            }
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">n/a</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            virtual_sink = Steam Streaming Speakers
            @endcode</td>
    </tr>
</table>

### [keep_sink_default](https://localhost:47990/config/#keep_sink_default)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            On Windows, keep the selected audio output device as the system default during streaming.
            If another application changes the default playback device, Sunshine will try to select the
            configured or automatically selected sink again. When this setting is disabled, Sunshine
            leaves the default playback device selected by Windows during the stream.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Disabled</td>
    </tr>
</table>

### stream_audio

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Whether to stream audio or not. Disabling this can be useful for streaming headless displays as second monitors.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            stream_audio = disabled
            @endcode</td>
    </tr>
</table>

### microphone_redirect_backend

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Selects how Moonlight microphone PCM is exposed to Windows applications.
            `vb_cable` writes to the VB-CABLE render endpoint and applications capture its paired endpoint.
            `usbip_experimental` creates the host's own USB microphone ("Sunshine Virtual Microphone", USB Audio Class 1.0,
            48 kHz mono) on the in-box usbip-win2 path and feeds it the decoded client microphone stream; applications
            record it as a normal capture device and no VB-CABLE is needed. It does not use a render-to-capture loopback
            and never changes the Windows default audio devices. `auto` tries the USB microphone first and falls back to VB-CABLE.
            `disabled` rejects microphone redirection while leaving the Moonlight microphone feature setting intact.
            @note{The USB microphone needs the usbip-win2 host component (`usbip.exe` and its driver). See docs/virtual_microphone.md.}
            @note{This option is only supported on Windows.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            auto
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            microphone_redirect_backend = auto
            @endcode</td>
    </tr>
</table>

### stream_mic

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Whether Sunshine accepts microphone audio from compatible Moonlight clients and redirects it to the
            configured Windows microphone backend.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            stream_mic = disabled
            @endcode</td>
    </tr>
</table>

### install_steam_audio_drivers

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Installs the Steam Streaming Speakers driver (if Steam is installed) to support surround sound and muting
            host audio.
            @note{This option is only supported on Windows.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            install_steam_audio_drivers = enabled
            @endcode</td>
    </tr>
</table>

### [adapter_name](https://localhost:47990/config/#adapter_name)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Select the video card you want to stream.
            @tip{To find the appropriate values follow these instructions.
            <br>
            <br>
            **Linux + VA-API:**
            <br>
            Unlike with *amdvce* and *nvenc*, it doesn't matter if video encoding is done on a different GPU.
            @code{}
            ls /dev/dri/renderD*  # to find all devices capable of VAAPI
            # replace ``renderD129`` with the device from above to list the name and capabilities of the device
            vainfo --display drm --device /dev/dri/renderD129 | \
              grep -E "((VAProfileH264High|VAProfileHEVCMain|VAProfileHEVCMain10).*VAEntrypointEncSlice)|Driver version"
            @endcode
            To be supported by Sunshine, it needs to have at the very minimum:
            `VAProfileH264High   : VAEntrypointEncSlice`
            <br>
            <br>
            **Windows:**
            <br>
            Enter the following command in command prompt or PowerShell.
            @code{}
            %ProgramFiles%\Sunshine\tools\dxgi-info.exe
            @endcode
            For hybrid graphics systems, DXGI reports the outputs are connected to whichever graphics
            adapter that the application is configured to use, so it's not a reliable indicator of how the
            display is physically connected.
            }
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Sunshine will select the default video card.</td>
    </tr>
    <tr>
        <td>Example (Linux)</td>
        <td colspan="2">@code{}
            adapter_name = /dev/dri/renderD128
            @endcode</td>
    </tr>
    <tr>
        <td>Example (Windows)</td>
        <td colspan="2">@code{}
            adapter_name = Radeon RX 580 Series
            @endcode</td>
    </tr>
</table>

### output_name

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Select the display number you want to stream.
            @tip{To find the appropriate values follow these instructions.
            <br>
            <br>
            **Linux:**
            <br>
            During Sunshine startup, you should see the list of detected displays:
            @code{}
            Info: Detecting displays
            Info: Detected display: DVI-D-0 (id: 0) connected: false
            Info: Detected display: HDMI-0 (id: 1) connected: true
            Info: Detected display: DP-0 (id: 2) connected: true
            Info: Detected display: DP-1 (id: 3) connected: false
            Info: Detected display: DVI-D-1 (id: 4) connected: false
            @endcode
            You need to use the id value inside the parenthesis, e.g. `1`.
            <br>
            <br>
            **macOS:**
            <br>
            During Sunshine startup, you should see the list of detected displays:
            @code{}
            Info: Detecting displays
            Info: Detected display: Monitor-0 (id: 3) connected: true
            Info: Detected display: Monitor-1 (id: 2) connected: true
            @endcode
            You need to use the id value inside the parenthesis, e.g. `3`.
            <br>
            <br>
            **Windows:**
            <br>
            Enter the following command in command prompt or PowerShell.
            @code{}
            %ProgramFiles%\Sunshine\tools\dxgi-info.exe
            @endcode
            }
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Sunshine will select the default display.</td>
    </tr>
    <tr>
        <td>Example (Linux)</td>
        <td colspan="2">@code{}
            output_name = 0
            @endcode</td>
    </tr>
    <tr>
        <td>Example (macOS)</td>
        <td colspan="2">@code{}
            output_name = 3
            @endcode</td>
    </tr>
    <tr>
        <td>Example (Windows)</td>
        <td colspan="2">@code{}
            output_name  = \\.\DISPLAY1
            @endcode</td>
    </tr>
</table>

### dd_configuration_option

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Perform mandatory verification and additional configuration for the display device.
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            dd_configuration_option = ensure_only_display
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="5">Choices</td>
        <td>disabled</td>
        <td>Perform no additional configuration (disables all `dd_` configuration options).</td>
    </tr>
    <tr>
        <td>verify_only</td>
        <td>Verify that display is active only (this is a mandatory step without any extra steps to verify display state).</td>
    </tr>
    <tr>
        <td>ensure_active</td>
        <td>Activate the display if it's currently inactive.</td>
    </tr>
    <tr>
        <td>ensure_primary</td>
        <td>Activate the display if it's currently inactive and make it primary.</td>
    </tr>
    <tr>
        <td>ensure_only_display</td>
        <td>Activate the display if it's currently inactive and disable all others.</td>
    </tr>
</table>

### dd_resolution_option

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Perform additional resolution configuration for the display device.
            @note{"Optimize game settings" must be enabled in Moonlight for this option to work.}
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}auto@endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            dd_resolution_option = manual
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>disabled</td>
        <td>Perform no additional configuration.</td>
    </tr>
    <tr>
        <td>auto</td>
        <td>Change resolution to the requested resolution from the client.</td>
    </tr>
    <tr>
        <td>manual</td>
        <td>Change resolution to the user specified one (set via [dd_manual_resolution](#dd_manual_resolution)).</td>
    </tr>
</table>

### dd_manual_resolution

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Specify manual resolution to be used.
            @note{[dd_resolution_option](#dd_resolution_option) must be set to `manual`}
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">n/a</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            dd_manual_resolution = 1920x1080
            @endcode</td>
    </tr>
</table>

### dd_refresh_rate_option

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Perform additional refresh rate configuration for the display device.
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}auto@endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            dd_refresh_rate_option = manual
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>disabled</td>
        <td>Perform no additional configuration.</td>
    </tr>
    <tr>
        <td>auto</td>
        <td>Change refresh rate to the requested FPS value from the client.</td>
    </tr>
    <tr>
        <td>manual</td>
        <td>Change refresh rate to the user specified one (set via [dd_manual_refresh_rate](#dd_manual_refresh_rate)).</td>
    </tr>
</table>

### dd_manual_refresh_rate

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Specify manual refresh rate to be used.
            @note{[dd_refresh_rate_option](#dd_refresh_rate_option) must be set to `manual`}
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">n/a</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            dd_manual_resolution = 120
            dd_manual_resolution = 59.95
            @endcode</td>
    </tr>
</table>

### dd_hdr_option

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Perform additional HDR configuration for the display device.
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}auto@endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            dd_hdr_option = disabled
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="2">Choices</td>
        <td>disabled</td>
        <td>Perform no additional configuration.</td>
    </tr>
    <tr>
        <td>auto</td>
        <td>Change HDR to the requested state from the client if the display supports it.</td>
    </tr>
</table>

### dd_wa_hdr_toggle_delay

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            When using virtual display device (VDD) for streaming, it might incorrectly display HDR color. Sunshine can try to mitigate this issue, by turning HDR off and then on again.<br>
            If the value is set to 0, the workaround is disabled (default). If the value is between 0 and 3000 milliseconds, Sunshine will turn off HDR, wait for the specified amount of time and then turn HDR on again. The recommended delay time is around 500 milliseconds in most cases.<br>
            DO NOT use this workaround unless you actually have issues with HDR as it directly impacts stream start time!
            @note{This option works independently of [dd_hdr_option](#dd_hdr_option)}
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            0
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            dd_wa_hdr_toggle_delay = 500
            @endcode</td>
    </tr>
</table>

### dd_config_revert_delay

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Additional delay in milliseconds to wait before reverting configuration when the app has been closed or the last session terminated.
            Main purpose is to provide a smoother transition when quickly switching between apps.
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}3000@endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            dd_config_revert_delay = 1500
            @endcode</td>
    </tr>
</table>


### dd_config_revert_on_disconnect

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            When enabled, display configuration is reverted upon disconnect of all clients instead of app close or last session termination.
            This can be useful for returning to physical usage of the host machine without closing the active app.
            @warning{Some applications may not function properly when display configuration is changed while active.}
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}disabled@endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            dd_config_revert_on_disconnect = enabled
            @endcode</td>
    </tr>
</table>

### max_bitrate

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The maximum bitrate (in Kbps) that Sunshine will encode the stream at. If set to 0, it will always use the bitrate requested by Moonlight.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            0
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            max_bitrate = 5000
            @endcode</td>
    </tr>
</table>

## Network

### [upnp](https://localhost:47990/config/#upnp)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Sunshine will attempt to open ports for streaming over the internet.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            upnp = enabled
            @endcode</td>
    </tr>
</table>

### [address_family](https://localhost:47990/config/#address_family)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Set the address family that Sunshine will use.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            ipv4
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            address_family = both
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="2">Choices</td>
        <td>ipv4</td>
        <td>IPv4 only</td>
    </tr>
    <tr>
        <td>both</td>
        <td>IPv4+IPv6</td>
    </tr>
</table>

### bind_address

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Set the IP address to bind Sunshine to. This is useful when you have multiple network interfaces
            and want to restrict Sunshine to a specific one. If not set, Sunshine will bind to all available
            interfaces (0.0.0.0 for IPv4 or :: for IPv6).
            <br><br>
            <strong>Note:</strong> The address must be valid for the system and must match the address family
            being used. When using IPv6, you can specify an IPv6 address even with address_family set to "both".
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            (empty - bind to all interfaces)
            @endcode</td>
    </tr>
    <tr>
        <td>Example (IPv4)</td>
        <td colspan="2">@code{}
            bind_address = 192.168.1.100
            @endcode</td>
    </tr>
    <tr>
        <td>Example (IPv6)</td>
        <td colspan="2">@code{}
            bind_address = 2001:db8::1
            @endcode</td>
    </tr>
    <tr>
        <td>Example (Loopback)</td>
        <td colspan="2">@code{}
            bind_address = 127.0.0.1
            @endcode</td>
    </tr>
</table>

### port

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Set the family of ports used by Sunshine.
            Changing this value will offset other ports as shown in config UI.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            47989
            @endcode</td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">1029-65514</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            port = 47989
            @endcode</td>
    </tr>
</table>

### [origin_web_ui_allowed](https://localhost:47990/config/#origin_web_ui_allowed)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The origin of the remote endpoint address that is not denied for HTTPS Web UI.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            lan
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            origin_web_ui_allowed = lan
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>pc</td>
        <td>Only localhost may access the web ui</td>
    </tr>
    <tr>
        <td>lan</td>
        <td>Only LAN devices may access the web ui</td>
    </tr>
    <tr>
        <td>wan</td>
        <td>Anyone may access the web ui</td>
    </tr>
</table>

### [external_endpoints](https://localhost:47990/config/#external_endpoints)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The public addresses clients use from outside the network, written the way a host is added in Moonlight:
            a DNS name, an IPv4 address or an IPv6 address, each with an optional port. The port is the HTTP port the
            router exposes (the base port by default); the HTTPS pairing port is five below it. The external port need
            not equal the internal one. Separate several entries with commas. An IPv6 address with a port is written
            in brackets. At most 8 entries are used. The first entry goes into the pairing QR code, and the network
            check tests every entry. If empty, the legacy @ref external_ip "external_ip" value is used.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Automatic</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            external_endpoints = home.example.net:60000, 203.0.113.9, [2001:db8::1]:57989
            @endcode</td>
    </tr>
</table>

### [external_ip](https://localhost:47990/config/#external_ip)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The public address clients use outside the network: an IP address or a DNS host name (for example a dynamic DNS name).
            The value is validated; a malformed value is ignored with a warning. If it is not set, Sunshine uses the
            automatically discovered address and clients fall back to discovery.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Automatic</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            external_ip = 203.0.113.9
            external_ip = home.example.ddns.net
            @endcode</td>
    </tr>
</table>


### [stun_servers](https://localhost:47990/config/#stun_servers)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The STUN servers the network overview asks for the public IPv4 and IPv6 addresses and the NAT mapping
            behaviour (RFC 8489, RFC 5780). Up to 8 entries of a host name or an IP address with an optional port
            (3478 by default), separated by commas; an IPv6 address with a port is written in brackets. Leave it empty
            for the built-in list: with a zh-CN locale or a China time zone it asks Xiaomi, Bilibili, Douyu and Mango TV
            first, then Cloudflare; elsewhere Cloudflare, Google, then the mainland servers. `none` turns STUN off; the
            overview then shows only the interface addresses and the router check. These are third-party servers: they
            are contacted only when the network overview is opened, rechecked, or run by the doctor, never in the
            background, and the result is kept 10 minutes. The page lists the servers it asked.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Built-in list (see docs/api/network-overview.md)</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            stun_servers = stun.miwifi.com, stun.chat.bilibili.com:3478, stun.cloudflare.com
            @endcode</td>
    </tr>
</table>

### network_external_check

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            `enabled`: when you press "check" on the network page, a service on the internet connects from outside to each public address you entered and to the TCP ports of this host, and reads this
            host's GameStream `serverinfo` to compare its unique id with the one this host sends. That is the only way to show that the internet reaches this host: a computer cannot prove it by
            connecting to its own public address. Nothing is sent while you do not run the check, and an answer is kept for 10 minutes, so pressing the button again does not ask again. The exceptions are the answers that may be out of date in a minute: a port that was found closed or silent, and a refusal (the service saw another address than the one you entered) are kept 1 minute, and a service that asks to wait is not asked before the time it names (1 to 10 minutes).
            What leaves the computer is the address you entered, the ports of this host, its unique id and an install identifier that the service uses to limit how often one installation may ask:
            the install identifier of the statistics when statistics are on, otherwise a random value made once per run of the program (it is not kept and is new after a restart). The service only
            connects to the address the request came from, stores nothing, and answers per port. UDP cannot be tried this way and is always reported as not verified. The service has a daily budget:
            when it is used up, when it does not answer, or when it sees another address than your router's (a proxy on the router), the check says so and keeps the result of this computer alone;
            none of these is a failure of your host. Any value other than `enabled` turns it off.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">enabled</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            network_external_check = disabled
            @endcode</td>
    </tr>
</table>

### network_external_endpoint

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The base URL of the service of the outside check (see [network_external_check](#network_external_check)); the request goes to `<endpoint>/v1/reach-probe`. Empty uses the built-in service.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">empty (the built-in service)</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            network_external_endpoint = https://reach.example.net
            @endcode</td>
    </tr>
</table>

### network_bypass_proxy

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            `enabled`: the probes of the network check (the address discovery, the handshake with this host's own public address and the outside check) leave through the physical network adapter, not
            through the tunnel adapter of a proxy that has taken the default route. The check never reads the system proxy settings: it opens plain TCP and UDP sockets. If the physical adapter has no
            way out (a computer that reaches the internet only through the tunnel), the check says so and repeats the probe on the system route. A proxy that runs on the router cannot be bypassed from
            here; the check tells it apart. Any value other than `enabled` uses the system route.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">enabled</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            network_bypass_proxy = disabled
            @endcode</td>
    </tr>
</table>
### [lan_encryption_mode](https://localhost:47990/config/#lan_encryption_mode)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            This determines when encryption will be used when streaming over your local network.
            @warning{Encryption can reduce streaming performance, particularly on less powerful hosts and clients.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            0
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            lan_encryption_mode = 0
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>0</td>
        <td>encryption will not be used</td>
    </tr>
    <tr>
        <td>1</td>
        <td>encryption will be used if the client supports it</td>
    </tr>
    <tr>
        <td>2</td>
        <td>encryption is mandatory and unencrypted connections are rejected</td>
    </tr>
</table>

### [wan_encryption_mode](https://localhost:47990/config/#wan_encryption_mode)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            This determines when encryption will be used when streaming over the Internet.
            @warning{Encryption can reduce streaming performance, particularly on less powerful hosts and clients.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            1
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            wan_encryption_mode = 1
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>0</td>
        <td>encryption will not be used</td>
    </tr>
    <tr>
        <td>1</td>
        <td>encryption will be used if the client supports it</td>
    </tr>
    <tr>
        <td>2</td>
        <td>encryption is mandatory and unencrypted connections are rejected</td>
    </tr>
</table>

### [dscp_tagging](https://localhost:47990/config/#dscp_tagging)

Allow clients to request DSCP priority tags for audio and video packets. Enabled by default.
If a router handles tagged traffic poorly, disabling this option may reduce audio crackling or stuttering on Wi-Fi.
On Windows, disabling DSCP also disables local traffic prioritization for audio and video.
Control traffic is unaffected. Restart Sunshine after changing this setting.

```ini
dscp_tagging = disabled
```

### [ping_timeout](https://localhost:47990/config/#ping_timeout)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            How long to wait, in milliseconds, for data from Moonlight before shutting down the stream.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            10000
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            ping_timeout = 10000
            @endcode</td>
    </tr>
</table>

## [Config Files](https://localhost:47990/config/#files)

### [file_apps](https://localhost:47990/config/#file_apps)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The application configuration file path. The file contains a JSON formatted list of applications that
            can be started by Moonlight.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            apps.json
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            file_apps = apps.json
            @endcode</td>
    </tr>
</table>

### [credentials_file](https://localhost:47990/config/#credentials_file)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The file where user credentials for the UI are stored.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            sunshine_state.json
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            credentials_file = sunshine_state.json
            @endcode</td>
    </tr>
</table>

### [log_path](https://localhost:47990/config/#log_path)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The path where the Sunshine log is stored.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            sunshine.log
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            log_path = sunshine.log
            @endcode</td>
    </tr>
</table>

### [pkey](https://localhost:47990/config/#pkey)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The private key used for the web UI and Moonlight client pairing. For best compatibility,
            this should be an RSA-2048 private key.
            @warning{Not all Moonlight clients support ECDSA keys or RSA key lengths other than 2048 bits.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            credentials/cakey.pem
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            pkey = /dir/pkey.pem
            @endcode</td>
    </tr>
</table>

### [cert](https://localhost:47990/config/#cert)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The certificate used for the web UI and Moonlight client pairing. For best compatibility,
            this should have an RSA-2048 public key.
            @warning{Not all Moonlight clients support ECDSA keys or RSA key lengths other than 2048 bits.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            credentials/cacert.pem
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            cert = /dir/cert.pem
            @endcode</td>
    </tr>
</table>

### [file_state](https://localhost:47990/config/#file_state)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The file where current state of Sunshine is stored.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            sunshine_state.json
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            file_state = sunshine_state.json
            @endcode</td>
    </tr>
</table>

## [Advanced](https://localhost:47990/config/#advanced)

### [fec_percentage](https://localhost:47990/config/#fec_percentage)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Percentage of error correcting packets per data packet in each video frame.
            With automatic FEC disabled and the client following the host, setting this value to 0 disables video RS parity packets.
            @warning{Higher values can correct for more network packet loss,
            but at the cost of increasing bandwidth usage.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            20
            @endcode</td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">0-255</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            fec_percentage = 20
            @endcode</td>
    </tr>
</table>

### [qp](https://localhost:47990/config/#qp)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Quantization Parameter. Some devices don't support Constant Bit Rate. For those devices, QP is used instead.
            @warning{Higher value means more compression, but less quality.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            28
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            qp = 28
            @endcode</td>
    </tr>
</table>

### [min_threads](https://localhost:47990/config/#min_threads)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Minimum number of CPU threads used for encoding.
            @note{Increasing the value slightly reduces encoding efficiency, but the tradeoff is usually worth it to
            gain the use of more CPU cores for encoding. The ideal value is the lowest value that can reliably encode
            at your desired streaming settings on your hardware.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            2
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            min_threads = 2
            @endcode</td>
    </tr>
</table>

### [hevc_mode](https://localhost:47990/config/#hevc_mode)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Allows the client to request HEVC Main or HEVC Main10 video streams.
            @warning{HEVC is more CPU-intensive to encode, so enabling this may reduce performance when using software
            encoding.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            0
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            hevc_mode = 2
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="4">Choices</td>
        <td>0</td>
        <td>advertise support for HEVC based on encoder capabilities (recommended)</td>
    </tr>
    <tr>
        <td>1</td>
        <td>do not advertise support for HEVC</td>
    </tr>
    <tr>
        <td>2</td>
        <td>advertise support for HEVC Main profile</td>
    </tr>
    <tr>
        <td>3</td>
        <td>advertise support for HEVC Main and Main10 (HDR) profiles</td>
    </tr>
</table>

### [av1_mode](https://localhost:47990/config/#av1_mode)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Allows the client to request AV1 Main 8-bit or 10-bit video streams.
            @warning{AV1 is more CPU-intensive to encode, so enabling this may reduce performance when using software
            encoding.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            0
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            av1_mode = 2
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="4">Choices</td>
        <td>0</td>
        <td>advertise support for AV1 based on encoder capabilities (recommended)</td>
    </tr>
    <tr>
        <td>1</td>
        <td>do not advertise support for AV1</td>
    </tr>
    <tr>
        <td>2</td>
        <td>advertise support for AV1 Main 8-bit profile</td>
    </tr>
    <tr>
        <td>3</td>
        <td>advertise support for AV1 Main 8-bit and 10-bit (HDR) profiles</td>
    </tr>
</table>

### [capture](https://localhost:47990/config/#capture)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Force specific screen capture method.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Automatic.
            Sunshine will use the first capture method available in the order of the table above.</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            capture = kms
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="6">Choices</td>
        <td>nvfbc</td>
        <td>Use NVIDIA Frame Buffer Capture to capture direct to GPU memory. This is usually the fastest method for
            NVIDIA cards. NvFBC does not have native Wayland support and does not work with XWayland.
            @note{Applies to Linux only.}</td>
    </tr>
    <tr>
        <td>wlr</td>
        <td>Capture for wlroots based Wayland compositors via DMA-BUF.
            @note{Applies to Linux only.}</td>
    </tr>
    <tr>
        <td>kms</td>
        <td>DRM/KMS screen capture from the kernel. This requires that Sunshine has `cap_sys_admin` capability.
            @note{Applies to Linux only.}</td>
    </tr>
    <tr>
        <td>x11</td>
        <td>Uses XCB. This is the slowest and most CPU intensive so should be avoided if possible.
            @note{Applies to Linux only.}</td>
    </tr>
    <tr>
        <td>ddx</td>
        <td>Use DirectX Desktop Duplication API to capture the display. This is well-supported on Windows machines.
            @note{Applies to Windows only.}</td>
    </tr>
    <tr>
        <td>wgc</td>
        <td>(beta feature) Use Windows.Graphics.Capture to capture the display.
            @note{Applies to Windows only.}
            @attention{This capture method is not compatible with the Sunshine service.}</td>
    </tr>
</table>

### [encoder](https://localhost:47990/config/#encoder)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Force a specific encoder.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">Sunshine will use the first encoder that is available.</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            encoder = nvenc
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="5">Choices</td>
        <td>nvenc</td>
        <td>For NVIDIA graphics cards</td>
    </tr>
    <tr>
        <td>quicksync</td>
        <td>For Intel graphics cards</td>
    </tr>
    <tr>
        <td>amdvce</td>
        <td>For AMD graphics cards</td>
    </tr>
    <tr>
        <td>vaapi</td>
        <td>Use Linux VA-API (AMD, Intel)</td>
    </tr>
    <tr>
        <td>software</td>
        <td>Encoding occurs on the CPU</td>
    </tr>
</table>

## [NVIDIA NVENC Encoder](https://localhost:47990/config/#nvidia-nvenc-encoder)

### [nvenc_preset](https://localhost:47990/config/#nvenc_preset)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            NVENC encoder performance preset.
            Higher numbers improve compression (quality at given bitrate) at the cost of increased encoding latency.
            Recommended to change only when limited by network or decoder, otherwise similar effect can be accomplished
            by increasing bitrate.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            1
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_preset = 1
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="7">Choices</td>
        <td>1</td>
        <td>P1 (fastest, default)</td>
    </tr>
    <tr>
        <td>2</td>
        <td>P2</td>
    </tr>
    <tr>
        <td>3</td>
        <td>P3</td>
    </tr>
    <tr>
        <td>4</td>
        <td>P4</td>
    </tr>
    <tr>
        <td>5</td>
        <td>P5</td>
    </tr>
    <tr>
        <td>6</td>
        <td>P6</td>
    </tr>
    <tr>
        <td>7</td>
        <td>P7 (slowest)</td>
    </tr>
</table>

### [nvenc_twopass](https://localhost:47990/config/#nvenc_twopass)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Enable two-pass mode in NVENC encoder.
            This allows to detect more motion vectors, better distribute bitrate across the frame and more strictly
            adhere to bitrate limits. Disabling it is not recommended since this can lead to occasional bitrate
            overshoot and subsequent packet loss.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            quarter_res
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_twopass = quarter_res
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="4">Choices</td>
        <td>auto</td>
        <td>Native NVENC uses one pass for HEVC and AV1 with CBR or VBR from 120 fps (including 119.88 fps), and quarter_res otherwise. One pass may increase bitrate spikes.</td>
    </tr>
    <tr>
        <td>disabled</td>
        <td>One pass (fastest)</td>
    </tr>
    <tr>
        <td>quarter_res</td>
        <td>Two passes, first pass at quarter resolution (faster)</td>
    </tr>
    <tr>
        <td>full_res</td>
        <td>Two passes, first pass at full resolution (slower)</td>
    </tr>
</table>

### [nvenc_frame_budget_guard](https://localhost:47990/config/#nvenc_frame_budget_guard)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            At stream start, estimates encoding time from resolution and frame rate and may lower the preset.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
            @note{The effective preset of the latest session is reported in the @code{active_nvenc_frame_budget}@endcode
            field of the config API, and clamping is logged at warning level.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_frame_budget_guard = disabled
            @endcode</td>
    </tr>
</table>

### [nvenc_spatial_aq](https://localhost:47990/config/#nvenc_spatial_aq)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Enabled by default. Assigns higher QP values to flat regions of the video, improving perceived quality at
            constrained bitrates.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_spatial_aq = enabled
            @endcode</td>
    </tr>
</table>

### [nvenc_vbv_increase](https://localhost:47990/config/#nvenc_vbv_increase)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Single-frame VBV/HRD percentage increase.
            By default Sunshine uses single-frame VBV/HRD, which means any encoded video frame size is not expected to
            exceed requested bitrate divided by requested frame rate. Relaxing this restriction can be beneficial and
            act as low-latency variable bitrate, but may also lead to packet loss if the network doesn't have buffer
            headroom to handle bitrate spikes. Maximum accepted value is 400, which corresponds to 5x increased
            encoded video frame upper size limit.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
            @warning{Can lead to network packet loss.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            0
            @endcode</td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">0-400</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_vbv_increase = 0
            @endcode</td>
    </tr>
</table>

### [nvenc_realtime_hags](https://localhost:47990/config/#nvenc_realtime_hags)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Use realtime gpu scheduling priority in NVENC when hardware accelerated gpu scheduling (HAGS) is enabled
            in Windows. Currently, NVIDIA drivers may freeze in encoder when HAGS is enabled, realtime priority is used
            and VRAM utilization is close to maximum. Disabling this option lowers the priority to high, sidestepping
            the freeze at the cost of reduced capture performance when the GPU is heavily loaded.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_realtime_hags = enabled
            @endcode</td>
    </tr>
</table>

### [nvenc_split_encode](https://localhost:47990/config/#nvenc_split_encode)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Split the encoding of each video frame over multiple NVENC hardware units.
            Significantly reduces encoding latency with a marginal compression efficiency penalty.
            This option is ignored if your GPU has a singular NVENC unit.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            driver_decides
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_split_encode = driver_decides
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>disabled</td>
        <td>Disabled</td>
    </tr>
    <tr>
        <td>driver_decides</td>
        <td>NVIDIA driver makes the decision whether to enable it</td>
    </tr>
    <tr>
        <td>enabled</td>
        <td>Enabled</td>
    </tr>
    <tr>
        <td>two_strips</td>
        <td>Force 2-strip split frame encoding (requires 2+ NVENC engines)</td>
    </tr>
    <tr>
        <td>three_strips</td>
        <td>Force 3-strip split frame encoding (requires 3+ NVENC engines)</td>
    </tr>
    <tr>
        <td>four_strips</td>
        <td>Force 4-strip split frame encoding (requires 4+ NVENC engines)</td>
    </tr>
</table>

### [nvenc_lookahead_depth](https://localhost:47990/config/#nvenc_lookahead_depth)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Number of frames to look ahead during encoding.
            Lookahead improves encoding quality, especially in complex scenes, by providing better motion estimation
            and bitrate distribution. Higher values improve quality but increase encoding latency.
            Set to 0 to disable lookahead.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
            @note{Requires NVENC SDK 13.0 (1202) or newer.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            0
            @endcode</td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">0-32</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_lookahead_depth = 16
            @endcode</td>
    </tr>
</table>

### [nvenc_lookahead_level](https://localhost:47990/config/#nvenc_lookahead_level)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Lookahead quality level. Higher levels improve quality at the expense of performance.
            This option only takes effect when lookahead_depth is greater than 0.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
            @note{Requires NVENC SDK 13.0 (1202) or newer.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_lookahead_level = 2
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="6">Choices</td>
        <td>disabled</td>
        <td>Disabled (same as level 0)</td>
    </tr>
    <tr>
        <td>0</td>
        <td>Level 0 (lowest quality, fastest)</td>
    </tr>
    <tr>
        <td>1</td>
        <td>Level 1</td>
    </tr>
    <tr>
        <td>2</td>
        <td>Level 2</td>
    </tr>
    <tr>
        <td>3</td>
        <td>Level 3 (highest quality, slowest)</td>
    </tr>
    <tr>
        <td>autoselect</td>
        <td>Let NVIDIA driver auto-select the optimal level</td>
    </tr>
</table>

### [nvenc_rate_control](https://localhost:47990/config/#nvenc_rate_control)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Rate control mode for NVENC encoding. CBR (Constant Bitrate) provides fixed bitrate for low latency streaming. VBR (Variable Bitrate) allows bitrate to vary based on scene complexity, providing better quality for complex scenes at the cost of variable bitrate.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            cbr
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_rate_control = vbr
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="2">Choices</td>
        <td>cbr</td>
        <td>Constant Bitrate - Fixed bitrate, best for low latency streaming</td>
    </tr>
    <tr>
        <td>vbr</td>
        <td>Variable Bitrate - Variable bitrate, better quality for complex scenes</td>
    </tr>
</table>

### [nvenc_target_quality](https://localhost:47990/config/#nvenc_target_quality)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Target quality level for VBR mode. Lower values = higher quality. Set to 0 for automatic quality selection. Only used when rate control mode is VBR. Range: 0-51 for H.264/HEVC, 0-63 for AV1.
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            0
            @endcode</td>
    </tr>
    <tr>
        <td>Range</td>
        <td colspan="2">0-63</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_target_quality = 28
            @endcode</td>
    </tr>
</table>

### [nvenc_temporal_filter](https://localhost:47990/config/#nvenc_temporal_filter)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Temporal filtering strength applied before encoding.
            Temporal filter reduces noise and improves compression efficiency, especially for natural content.
            Higher levels provide better noise reduction but may introduce slight blurring.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
            @note{Requires NVENC SDK 13.0 (1202) or newer.}
            @warning{Requires frameIntervalP >= 5. Not compatible with zeroReorderDelay or stereo MVC.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_temporal_filter = 4
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>disabled</td>
        <td>Disabled (no temporal filtering)</td>
    </tr>
    <tr>
        <td>0</td>
        <td>Disabled (same as disabled)</td>
    </tr>
    <tr>
        <td>4</td>
        <td>Level 4 (maximum strength)</td>
    </tr>
</table>

### nvenc_manage_driver_settings

Windows / NVIDIA only. Allow Sunshine to manage its NVIDIA application power profile
and temporary global driver compatibility settings. Defaults to `enabled`.
Set to `disabled` to prevent new driver changes; Sunshine still restores changes it
already owns. The management switch and VSync policy are read again at the next
launch, so saving these options does not require restarting Sunshine. Explicit command-line overrides
retain priority over saved settings during these reloads.

### nvenc_vdd_force_vsync

Windows / NVIDIA only. Defaults to `disabled`. Temporarily force NVIDIA **global
vertical sync ON** for virtual-display streams to address reduced capture frame rates
observed in some DLSS Frame Generation games. Independent of the encoder, capture
backend, RTSS and frame-rate telemetry. Physical-display launches do not acquire this
setting.

Sunshine applies and verifies the setting before launching the game. If a game is
already running (including a resumed game), restart it after the virtual-display
session starts. The policy does not detect whether DLSS Frame Generation is enabled.
Games with explicit per-application driver overrides can ignore the global setting.

The global change may affect other games launched during the stream. The last
participating pending handshake or active session releases the setting, even when
the game or persistent VDD remains running. Original user overrides are restored;
inherited/predefined settings are restored by removing Sunshine's override. Changes
made by the user while streaming are preserved. Recovery data is flushed to a separate file and atomically replaces the prior
snapshot before committing driver settings. Failed writes leave the committed
snapshot intact. Restoration failures retain recovery data for a later retry.
Abandoned changes are recovered on the next managed startup. A failure is reported
in the log and the configuration status; it does not block streaming.

Web UI: **Audio / Video → Virtual display**. Desktop control panel: **Streaming →
Virtual display**. Hosts without NVIDIA hide the option unless an enabled preference
was saved; that preference remains visible but disabled after changing hardware. Detection failures are shown separately from confirmed
unsupported hardware. Status refreshes when the page regains focus, without
replacing unsaved settings.

```ini
nvenc_manage_driver_settings = enabled
nvenc_vdd_force_vsync = enabled
```

Compare capture/output FPS and end-to-end latency when testing. Full capture FPS
alone does not establish that the presentation latency is acceptable.

### [nvenc_latency_over_power](https://localhost:47990/config/#nvenc_latency_over_power)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Adaptive P-State algorithm which NVIDIA drivers employ doesn't work well with low latency streaming,
            so Sunshine requests high power mode explicitly.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
            @warning{Disabling this is not recommended since this can lead to significantly increased encoding latency.}
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_latency_over_power = enabled
            @endcode</td>
    </tr>
</table>

### [nvenc_opengl_vulkan_on_dxgi](https://localhost:47990/config/#nvenc_opengl_vulkan_on_dxgi)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Sunshine can't capture fullscreen OpenGL and Vulkan programs at full frame rate unless they present on
            top of DXGI. With this option enabled Sunshine changes global Vulkan/OpenGL present method to
            "Prefer layered on DXGI Swapchain". This is system-wide setting that is reverted on Sunshine program exit.
            @note{This option only applies when using NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
            @note{Applies to Windows only.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_opengl_vulkan_on_dxgi = enabled
            @endcode</td>
    </tr>
</table>

### [nvenc_h264_cavlc](https://localhost:47990/config/#nvenc_h264_cavlc)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Prefer CAVLC entropy coding over CABAC in H.264 when using NVENC.
            CAVLC is outdated and needs around 10% more bitrate for same quality, but provides slightly faster
            decoding when using software decoder.
            @note{This option only applies when using H.264 format with the
            NVENC [encoder](#encoderhttpslocalhost47990configencoder).}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_h264_cavlc = disabled
            @endcode</td>
    </tr>
</table>

### [nvenc_cuda_array_input](https://localhost:47990/config/#nvenc_cuda_array_input)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Feed 10-bit 4:4:4 frames to NVENC through a block-linear CUDA array instead of the pitch-linear
            device pointer.
            @note{Windows only. Requires a driver exposing NVENC 13.1 or newer; on older drivers Sunshine
            logs a message and keeps using the device pointer. Encoder probing always uses the device
            pointer, so this option only affects real streaming sessions.}
            @warning{Experimental. Some drivers produce ghosted output with the array path. Leave it
            disabled unless you are helping test the 4:4:4 path. If a stream misbehaves, disable
            `nvenc_cuda_array_input` and restart the stream.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            nvenc_cuda_array_input = disabled
            @endcode</td>
    </tr>
</table>

## [Intel QuickSync Encoder](https://localhost:47990/config/#intel-quicksync-encoder)

### [qsv_preset](https://localhost:47990/config/#qsv_preset)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The encoder preset to use.
            @note{This option only applies when using quicksync [encoder](#encoderhttpslocalhost47990configencoder).}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            medium
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            qsv_preset = medium
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="7">Choices</td>
        <td>veryfast</td>
        <td>fastest (lowest quality)</td>
    </tr>
    <tr>
        <td>faster</td>
        <td>faster (lower quality)</td>
    </tr>
    <tr>
        <td>fast</td>
        <td>fast (low quality)</td>
    </tr>
    <tr>
        <td>medium</td>
        <td>medium (default)</td>
    </tr>
    <tr>
        <td>slow</td>
        <td>slow (good quality)</td>
    </tr>
    <tr>
        <td>slower</td>
        <td>slower (better quality)</td>
    </tr>
    <tr>
        <td>veryslow</td>
        <td>slowest (best quality)</td>
    </tr>
</table>

### [qsv_coder](https://localhost:47990/config/#qsv_coder)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The entropy encoding to use.
            @note{This option only applies when using H.264 with the quicksync
            [encoder](#encoderhttpslocalhost47990configencoder).}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            auto
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            qsv_coder = auto
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>auto</td>
        <td>let ffmpeg decide</td>
    </tr>
    <tr>
        <td>cabac</td>
        <td>context adaptive binary arithmetic coding - higher quality</td>
    </tr>
    <tr>
        <td>cavlc</td>
        <td>context adaptive variable-length coding - faster decode</td>
    </tr>
</table>

### [qsv_slow_hevc](https://localhost:47990/config/#qsv_slow_hevc)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            This options enables use of HEVC on older Intel GPUs that only support low power encoding for H.264.
            @note{This option only applies when using quicksync [encoder](#encoderhttpslocalhost47990configencoder).}
            @caution{Streaming performance may be significantly reduced when this option is enabled.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            qsv_slow_hevc = disabled
            @endcode</td>
    </tr>
</table>

## [AMD AMF Encoder](https://localhost:47990/config/#amd-amf-encoder)

### [amd_vpe](https://localhost:47990/config/#amd_vpe)

Windows-only experimental preference for AMD VPE frame conversion, shared by SDR and HDR streams.
Defaults to `disabled`; enable with `amd_vpe = enabled` or the AMD AMF settings page, save and apply,
then start a new stream.
Requires AMF runtime 1.5.3 or newer and a device reporting VPE availability. Supports Rec.601/709
BGRA/RGBA SDR to NV12, and linear scRGB to PQ/HLG P010, including scaling and aspect-ratio padding.
HLG uses the capture display's nominal peak (1000-nit fallback) and BT.2100 system gamma in an extra
GPU prepass producing scene-linear Rec.2020; AMF performs the HLG OETF, scaling and YUV conversion.
HLG submits scene-linear input; the driver controls the subsequent processing/resampling order.
AMF's resampling and chroma filtering can differ from the shader backend; this is not a promise of identical pixels.
Rotation, non-shareable inputs and unsupported formats, layouts, HLG parameters or driver features
retain the existing shader path under the same switch.

Dynamic HDR statistics remain enabled at the existing cadence. For VPE HDR, they are decoded from a
private P010 copy of the actual converted output, including PQ/HLG, full/limited range and the active
picture rectangle. They reflect quantized 4:2:0 output rather than unscaled capture pixels. Padding is
excluded; analysis remains nonblocking and skips samples while a previous readback is pending.
If these analysis resources cannot be created, HDR sessions requiring dynamic metadata use the shader
backend instead. The default shader backend retains its existing scRGB/snapshot statistics.

The backend requests `VPE_PREFERRED`: the driver may still use compute for unsupported configurations.
Logs and the runtime conversion label report this preference, not proof of VPE execution. The experiment
waits for GPU completion and copies the converted GPU output into the encoder's existing texture; it
may increase latency. Its periodic timing includes synchronization and that copy. Ordinary D3D11 shader
timings are not reported as VPE execution time. Conversion failures disable the experiment for the stream
and restore the shader path; the configuration switch remains enabled for the next stream.

### [amd_usage](https://localhost:47990/config/#amd_usage)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The encoder usage profile is used to set the base set of encoding parameters.
            @note{This option only applies when using amdvce [encoder](#encoderhttpslocalhost47990configencoder).}
            @note{The other AMF options that follow will override a subset of the settings applied by your usage
            profile, but there are hidden parameters set in usage profiles that cannot be overridden elsewhere.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            ultralowlatency
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            amd_usage = ultralowlatency
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="5">Choices</td>
        <td>transcoding</td>
        <td>transcoding (slowest)</td>
    </tr>
    <tr>
        <td>webcam</td>
        <td>webcam (slow)</td>
    </tr>
    <tr>
        <td>lowlatency_high_quality</td>
        <td>low latency, high quality (fast)</td>
    </tr>
    <tr>
        <td>lowlatency</td>
        <td>low latency (faster)</td>
    </tr>
    <tr>
        <td>ultralowlatency</td>
        <td>ultra low latency (fastest)</td>
    </tr>
</table>

### [amd_hevc_gop_size](https://localhost:47990/config/#amd_hevc_gop_size)

Windows AMF HEVC keyframe interval, available under AMD AMF advanced settings.
The default `-1` leaves `HEVC_GOP_SIZE` unset so the driver selects its interval.
`0` disables periodic refresh while preserving client-requested IDRs; `1`–`1000`
sets a fixed interval in frames. Setting `60` restores the previous periodic
refresh policy. The same option applies to the standalone and AVCodec-compatible
AMF paths. Apply settings and start a new stream for changes to take effect.

An interval is a frame count, so its elapsed time depends on the actual encoded
frame rate. The encoder logs the driver's effective GOP after initialization.
Driver defaults and long-running picture recovery still require validation on
the affected hardware.

### [amd_rc](https://localhost:47990/config/#amd_rc)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The encoder rate control.
            @note{This option only applies when using amdvce [encoder](#encoderhttpslocalhost47990configencoder).}
            @warning{The `vbr_latency` option generally works best, but some bitrate overshoots may still occur.
            Enabling HRD allows all bitrate based rate controls to better constrain peak bitrate, but may result in
            encoding artifacts depending on your card.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            vbr_latency
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            amd_rc = vbr_latency
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="4">Choices</td>
        <td>cqp</td>
        <td>constant qp mode</td>
    </tr>
    <tr>
        <td>cbr</td>
        <td>constant bitrate</td>
    </tr>
    <tr>
        <td>vbr_latency</td>
        <td>variable bitrate, latency constrained</td>
    </tr>
    <tr>
        <td>vbr_peak</td>
        <td>variable bitrate, peak constrained</td>
    </tr>
</table>

### [amd_enforce_hrd](https://localhost:47990/config/#amd_enforce_hrd)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Enable Hypothetical Reference Decoder (HRD) enforcement to help constrain the target bitrate.
            @note{This option only applies when using amdvce [encoder](#encoderhttpslocalhost47990configencoder).}
            @warning{HRD is known to cause encoding artifacts or negatively affect encoding quality on certain cards.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            amd_enforce_hrd = disabled
            @endcode</td>
    </tr>
</table>

### [amd_quality](https://localhost:47990/config/#amd_quality)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The quality profile controls the tradeoff between speed and quality of encoding.
            @note{This option only applies when using amdvce [encoder](#encoderhttpslocalhost47990configencoder).}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            balanced
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            amd_quality = balanced
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>speed</td>
        <td>prefer speed</td>
    </tr>
    <tr>
        <td>balanced</td>
        <td>balanced</td>
    </tr>
    <tr>
        <td>quality</td>
        <td>prefer quality</td>
    </tr>
</table>

### [amd_preanalysis](https://localhost:47990/config/#amd_preanalysis)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Preanalysis can increase encoding quality at the cost of latency.
            @note{This option only applies when using amdvce [encoder](#encoderhttpslocalhost47990configencoder).}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            disabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            amd_preanalysis = disabled
            @endcode</td>
    </tr>
</table>

### [amd_vbaq](https://localhost:47990/config/#amd_vbaq)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Variance Based Adaptive Quantization (VBAQ) can increase subjective visual quality by prioritizing
            allocation of more bits to smooth areas compared to more textured areas.
            @note{This option only applies when using amdvce [encoder](#encoderhttpslocalhost47990configencoder).}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            amd_vbaq = enabled
            @endcode</td>
    </tr>
</table>

### [amd_coder](https://localhost:47990/config/#amd_coder)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The entropy encoding to use.
            @note{This option only applies when using H.264 with the amdvce
            [encoder](#encoderhttpslocalhost47990configencoder).}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            auto
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            amd_coder = auto
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>auto</td>
        <td>let ffmpeg decide</td>
    </tr>
    <tr>
        <td>cabac</td>
        <td>context adaptive binary arithmetic coding - faster decode</td>
    </tr>
    <tr>
        <td>cavlc</td>
        <td>context adaptive variable-length coding - higher quality</td>
    </tr>
</table>

## [VideoToolbox Encoder](https://localhost:47990/config/#videotoolbox-encoder)

### [vt_coder](https://localhost:47990/config/#vt_coder)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The entropy encoding to use.
            @note{This option only applies when using macOS.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            auto
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            vt_coder = auto
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="3">Choices</td>
        <td>auto</td>
        <td>let ffmpeg decide</td>
    </tr>
    <tr>
        <td>cabac</td>
        <td>context adaptive binary arithmetic coding - faster decode</td>
    </tr>
    <tr>
        <td>cavlc</td>
        <td>context adaptive variable-length coding - higher quality</td>
    </tr>
</table>

### [vt_software](https://localhost:47990/config/#vt_software)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Force Video Toolbox to use software encoding.
            @note{This option only applies when using macOS.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            auto
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            vt_software = auto
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="4">Choices</td>
        <td>auto</td>
        <td>let ffmpeg decide</td>
    </tr>
    <tr>
        <td>disabled</td>
        <td>disable software encoding</td>
    </tr>
    <tr>
        <td>allowed</td>
        <td>allow software encoding</td>
    </tr>
    <tr>
        <td>forced</td>
        <td>force software encoding</td>
    </tr>
</table>

### [vt_realtime](https://localhost:47990/config/#vt_realtime)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            Realtime encoding.
            @note{This option only applies when using macOS.}
            @warning{Disabling realtime encoding might result in a delayed frame encoding or frame drop.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            enabled
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            vt_realtime = enabled
            @endcode</td>
    </tr>
</table>

## [Software Encoder](https://localhost:47990/config/#software-encoder)

### [sw_preset](https://localhost:47990/config/#sw_preset)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The encoder preset to use.
            @note{This option only applies when using software [encoder](#encoderhttpslocalhost47990configencoder).}
            @note{From [FFmpeg](https://trac.ffmpeg.org/wiki/Encode/H.264#preset).
            <br>
            <br>
            A preset is a collection of options that will provide a certain encoding speed to compression ratio. A slower
            preset will provide better compression (compression is quality per filesize). This means that, for example, if
            you target a certain file size or constant bit rate, you will achieve better quality with a slower preset.
            Similarly, for constant quality encoding, you will simply save bitrate by choosing a slower preset.
            <br>
            <br>
            Use the slowest preset that you have patience for.}
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            superfast
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            sw_preset = superfast
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="9">Choices</td>
        <td>ultrafast</td>
        <td>fastest</td>
    </tr>
    <tr>
        <td>superfast</td>
        <td></td>
    </tr>
    <tr>
        <td>veryfast</td>
        <td></td>
    </tr>
    <tr>
        <td>faster</td>
        <td></td>
    </tr>
    <tr>
        <td>fast</td>
        <td></td>
    </tr>
    <tr>
        <td>medium</td>
        <td></td>
    </tr>
    <tr>
        <td>slow</td>
        <td></td>
    </tr>
    <tr>
        <td>slower</td>
        <td></td>
    </tr>
    <tr>
        <td>veryslow</td>
        <td>slowest</td>
    </tr>
</table>

### [sw_tune](https://localhost:47990/config/#sw_tune)

<table>
    <tr>
        <td>Description</td>
        <td colspan="2">
            The tuning preset to use.
            @note{This option only applies when using software [encoder](#encoderhttpslocalhost47990configencoder).}
            @note{From [FFmpeg](https://trac.ffmpeg.org/wiki/Encode/H.264#preset).
            <br>
            <br>
            You can optionally use -tune to change settings based upon the specifics of your input.
            }
        </td>
    </tr>
    <tr>
        <td>Default</td>
        <td colspan="2">@code{}
            zerolatency
            @endcode</td>
    </tr>
    <tr>
        <td>Example</td>
        <td colspan="2">@code{}
            sw_tune = zerolatency
            @endcode</td>
    </tr>
    <tr>
        <td rowspan="6">Choices</td>
        <td>film</td>
        <td>use for high quality movie content; lowers deblocking</td>
    </tr>
    <tr>
        <td>animation</td>
        <td>good for cartoons; uses higher deblocking and more reference frames</td>
    </tr>
    <tr>
        <td>grain</td>
        <td>preserves the grain structure in old, grainy film material</td>
    </tr>
    <tr>
        <td>stillimage</td>
        <td>good for slideshow-like content</td>
    </tr>
    <tr>
        <td>fastdecode</td>
        <td>allows faster decoding by disabling certain filters</td>
    </tr>
    <tr>
        <td>zerolatency</td>
        <td>good for fast encoding and low-latency streaming</td>
    </tr>
</table>

<div class="section_buttons">

| Previous          |                            Next |
|:------------------|--------------------------------:|
| [Legal](legal.md) | [App Examples](app_examples.md) |

</div>
