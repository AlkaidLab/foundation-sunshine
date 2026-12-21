import { localizedKeyLabel as sharedKeyLabel } from "foundation-ui/settings/dualsenseLabels.js"

// Keep shared labels for existing keys; host additions can be named before foundation-ui includes them.
export * from "foundation-ui/settings/dualsenseLabels.js"

export function localizedKeyLabel(descriptor, locale) {
  if (descriptor.key === "ds5.touchpad.backAsClick") {
    if (/^ko(?:[-_]|$)/i.test(String(locale || ""))) {
      return "Back/Select로 게임패드 터치패드 클릭"
    }
    return String(locale || "").startsWith("zh")
      ? "Back/Select 用作手柄触摸板点击"
      : "Use Back/Select for controller touchpad clicks"
  }
  return sharedKeyLabel(descriptor, locale)
}

export function localizedKeyDescription(descriptor, locale) {
  if (descriptor.key !== "ds5.touchpad.backAsClick") return ""
  if (/^ko(?:[-_]|$)/i.test(String(locale || ""))) {
    return "모든 가상 DS5 컨트롤러에 적용됩니다. Back/Select를 누르면 이 설정이 켜져 있을 때는 터치패드 클릭을, 꺼져 있을 때는 Create/Share 입력을 보냅니다."
  }
  return String(locale || "").startsWith("zh")
    ? "适用于所有虚拟 DS5 手柄。开启时，Back/Select 触发游戏手柄触摸板点击；关闭时触发 Create/Share。"
    : "Applies to all virtual DS5 controllers. When enabled, Back/Select sends a controller touchpad click; when disabled, it sends Create/Share."
}
