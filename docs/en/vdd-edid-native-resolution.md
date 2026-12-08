# EDID native resolution

[Project home](../readme/README.en.md) · [Features and setup](features.md) · [简体中文](../zh-CN/vdd-edid-native-resolution.md)

Some games filter fullscreen choices using native EDID dimensions or aspect
ratio even when Windows exposes additional modes. This Windows setting can
improve compatibility. It requires a compatible ZakoVDD release implementing
the native-size option in `CREATEMONITOR`; a valid custom EDID takes precedence.

## Select and verify a native resolution

1. In the Windows WebUI, open **Display & video → Foundation Virtual Display → Advanced → EDID native resolution**.
2. Choose **Default (1920×1080)** or a configured **Advertised Resolution**, including a custom size. Adding a resolution does not automatically select it as native.
3. If you changed the advertised resolution or FPS lists, use **Apply** to reload Sunshine's mode list. For an EDID-only change, use **Save**.
4. Turn off **VDD keep-enabled mode** in the system tray and disable **VDD reuse** so Sunshine can remove and recreate the virtual monitor. Choose **Quit Session** in Moonlight and reconnect.
5. Restart the affected game and check its fullscreen resolution choices. The session/client still chooses the actual stream mode.

If VDD is the only display, Sunshine's normal session cleanup protects it from
removal. In that configuration, reconnecting alone cannot apply an EDID change:
the saved preference remains pending until the monitor is safely recreated.
Session-only EDID refresh is not supported in this case. These instructions do
not require or recommend forcibly destroying the only display.

Save alone does not reload the running host's advertised mode list. If a newly
added size has not been applied, Sunshine can still send its old list through
SETMODES; the driver correctly rejects a native size absent from its actual list
and uses the original EDID. This does not require restarting the Windows adapter.

## Selection limits

Default always preserves the original EDID. Explicit selections must remain in
the configured list and be representable as an EDID detailed timing at one of
the configured frame rates (rounded as for the session mode list). Invalid or
unencodable entries remain visible but disabled. Removing the selected entry
keeps it visible as unavailable and blocks saving until the user explicitly
selects Default or another valid size; it never silently selects a different size.

Dimensions are limited to 1..4095 and the pixel clock to the EDID detailed timing
field. Consequently a configured 5120x1440 mode is not selectable as this native
timing, and 4K with only 120/144 Hz available is not encodable. The virtual mode
list itself is not restricted by this UI setting.

## Saving and compatibility

The host persists `vdd_edid_native_resolution=default|WIDTHxHEIGHT` only in
Sunshine's configuration. When creating a monitor, it reads the saved preference
and passes an explicit size through `CREATEMONITOR`. Default omits the optional
size and preserves the original EDID. No EDID preference is written to the
driver XML or registry; a missing VDD XML does not prevent saving this choice.

Older API clients that omit the field retain the saved Sunshine preference if
it remains valid after saving. Missing, empty or null mode-list fields are
still removed by the full-configuration save. EDID validation uses the
startup defaults for those fields, since that is what Sunshine loads after
a restart. Submit the full mode lists to keep a custom size or refresh rate.
Startup command-line overrides
take precedence when creating a monitor, while Save updates the on-disk choice.
The API checks both explicit and retained preferences against the mode lists
after saving, including size and timing limits. Early validation rejects an unsupported request before either
configuration file is changed. If a concurrent save changes the retained EDID
preference after that check, the locked recheck can reject the request after the
legacy VDD XML has already been written; that XML is not rolled back. Explicitly
select Default or another supported native size before removing its size or
encodable refresh rate. Existing XML persistence of the
driver's general mode/GPU settings is independent of the EDID preference.
The existing XML save order and error handling are unchanged. XML rollback,
cross-file locking and mode-list persistence improvements are a separate change.

### API request format

`POST /api/config` saves a complete configuration. The EDID preference and
existing protected/client fields have preservation rules; other omitted
unprotected fields, such as `adapter_name`, are removed and may reset host/GPU
settings. Send the complete configuration to retain those fields.

Send `resolutions` and `fps` as strings. This is a list-field fragment of a
complete request:

```json
{"resolutions":"[1920x1080]","fps":"[60]"}
```

List fields use bracketed strings such as `"[]"`; JSON arrays are not supported.
This option does not change the legacy XML writer's handling of empty lists.

### Driver compatibility

Requires a signed ZakoVDD release supporting the optional native size in
`CREATEMONITOR`, bundled with Sunshine. Older drivers ignore the optional group.
The driver independently checks its actual mode list and chooses an encodable supported refresh nearest
60 Hz. A valid custom EDID takes precedence. Mode ordering and the IddCx
preferred index remain unchanged. Internal monitor recreation retains the
original create request, including its native-size preference.
