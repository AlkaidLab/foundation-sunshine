// Lets the Node test runner resolve the pure modules of the shared package the way the build does (a Vite alias).
// Import this first and load the code under test with dynamic imports afterwards.
import { register } from 'node:module'
import { pathToFileURL } from 'node:url'
import { realpathSync } from 'node:fs'
import { resolve } from 'node:path'

const root = realpathSync(process.env.FOUNDATION_UI_DIR || resolve(import.meta.dirname, '../../../../../../../ds5-ui-m3e'))
const hook = `
const root = ${JSON.stringify(pathToFileURL(root + '/').href)}
import { patchFoundationModule } from ${JSON.stringify(new URL('../../../../../../scripts/vite/foundationSettings.js', import.meta.url).href)}
export async function load(url, context, next) {
  const result = await next(url, context)
  if (url === root + 'src/settings/meta.js' || url === root + 'src/search/index.js') {
    return { ...result, source: patchFoundationModule(url.slice(root.length + 4), result.source.toString()) }
  }
  return result
}
export async function resolve(specifier, context, next) {
  const c = /^foundation-ui\\/clients$/.test(specifier)
  if (c) return { url: new URL('src/clients/catalogue.js', root).href, shortCircuit: true }
  const m = /^foundation-ui\\/(vue\\/guide\\.js|settings\\/.+\\.js|nav\\/.+\\.js|about\\/.+\\.js|vue\\/deviceTiles\\.js|diagnostics\\/.+\\.js|search\\/.+\\.js|vue\\/(?:homeRecent|homeCatalogue|homeCatalogueTexts|homeSmart|webAccess|webAccessTexts|guideModel|guideTexts|useUnifiedSearch)\\.js)$/.exec(specifier)
  if (m) return { url: new URL('src/' + m[1], root).href, shortCircuit: true }
  return next(specifier, context)
}
`
register('data:text/javascript,' + encodeURIComponent(hook))
