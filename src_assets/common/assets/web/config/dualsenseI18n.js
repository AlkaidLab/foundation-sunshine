import { localizedKeyLabel as sharedKeyLabel } from "foundation-ui/settings/dualsenseLabels.js"

// Keep shared labels for existing keys; host additions can be named before foundation-ui includes them.
export * from "foundation-ui/settings/dualsenseLabels.js"

export function localizedKeyLabel(descriptor, locale) {
  if (descriptor.key === "ds5.touchpad.backAsClick") {
    return String(locale || "").startsWith("zh")
      ? "Back/Select 用作手柄触摸板点击"
      : "Use Back/Select for controller touchpad clicks"
  }
  return sharedKeyLabel(descriptor, locale)
}

export function localizedKeyDescription(descriptor, locale) {
  if (descriptor.key !== "ds5.touchpad.backAsClick") return ""
  return String(locale || "").startsWith("zh")
    ? "适用于所有虚拟 DS5 手柄。开启时，Back/Select 触发游戏手柄触摸板点击；关闭时触发 Create/Share。"
    : "Applies to all virtual DS5 controllers. When enabled, Back/Select sends a controller touchpad click; when disabled, it sends Create/Share."
}
