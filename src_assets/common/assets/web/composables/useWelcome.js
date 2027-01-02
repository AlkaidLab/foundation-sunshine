import { apiPostJson } from '../utils/apiFetch.js'

/**
 * 向主机提交新的 Web UI 账号，走会话认证体系的首次建号接口（POST /api/auth/setup）。
 * 成功时主机同时为当前浏览器建立会话。返回 `{ ok }`；`alreadyDone` 表示账号已存在
 * （当前浏览器应去登录页）；失败时 `error` 是翻译键。
 */
export async function postCredentials({ username, password }) {
  const body = { username: String(username || '').trim(), password: password || '' }
  // 与主机的 setup 接口同一规则：密码按 UTF-8 字节数计 12–128，过短或过长都在提交前被拦下
  const passwordBytes = new TextEncoder().encode(body.password).length
  if (passwordBytes < 12) return { ok: false, error: 'welcome.password_length' }
  if (passwordBytes > 128) return { ok: false, error: 'welcome.password_length_max' }
  try {
    await apiPostJson('/api/auth/setup', body)
    return { ok: true }
  } catch (err) {
    if (err?.status === 409) return { ok: false, alreadyDone: true }
    console.error('Failed to create the Web UI account:', err)
    return { ok: false, error: err?.status ? 'welcome.server_error' : 'welcome.network_error' }
  }
}
