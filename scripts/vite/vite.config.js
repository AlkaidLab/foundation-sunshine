import fs from 'fs'
import { resolve } from 'path'
import { foundationSettings } from './foundationSettings.js'
import { foundationUiAliases } from './foundationUi.js'
import { foundationChunkGroups, foundationChunks } from './foundationChunks.js'
import { compressAssets } from './compressAssets.js'
import { defineConfig } from 'vite'
import { ViteEjsPlugin } from './vite-plugin-ejs.js'
import vue from '@vitejs/plugin-vue'
import { fileURLToPath, pathToFileURL } from 'url'
import process from 'process'

/**
 * Before actually building the pages with Vite, we do an intermediate build step using ejs
 * Importing this separately and joining them using ejs
 * allows us to split some repeating HTML that cannot be added
 * by Vue itself (e.g. style/script loading, common meta head tags, Widgetbot)
 * The local EJS transform handles this automatically.
 */
let assetsSrcPath = 'src_assets/common/assets/web'
let assetsDstPath = 'build/assets/web'

if (process.env.SUNSHINE_BUILD_HOMEBREW) {
  console.log('Building for homebrew, using default paths')
} else {
  if (process.env.SUNSHINE_SOURCE_ASSETS_DIR) {
    console.log('Using srcdir from Cmake: ' + resolve(process.env.SUNSHINE_SOURCE_ASSETS_DIR, 'common/assets/web'))
    assetsSrcPath = resolve(process.env.SUNSHINE_SOURCE_ASSETS_DIR, 'common/assets/web')
  }
  if (process.env.SUNSHINE_ASSETS_DIR) {
    console.log('Using destdir from Cmake: ' + resolve(process.env.SUNSHINE_ASSETS_DIR, 'assets/web'))
    assetsDstPath = resolve(process.env.SUNSHINE_ASSETS_DIR, 'assets/web')
  }
}

const header = fs.readFileSync(resolve(assetsSrcPath, 'template_header.html'))
// Only content-addressed build output may occupy the long-lived cache directory.
if (fs.existsSync(resolve(assetsSrcPath, 'public/assets/generated'))) {
  throw new Error('public/assets/generated is reserved for hashed build assets')
}
// the first frame of the sign-in page: an inline script (login-boot.js) with the bundled default record (login-boot-defaults.json, made by tools gen-login-boot-defaults from a real first start)
const bootDefaults = fs.existsSync(resolve(assetsSrcPath, 'login-boot-defaults.json')) ? fs.readFileSync(resolve(assetsSrcPath, 'login-boot-defaults.json'), 'utf8').trim() : 'null'
const bootScript = fs.readFileSync(resolve(assetsSrcPath, 'login-boot.js'), 'utf8').replace('/*DEFAULTS*/null', () => bootDefaults)

// https://vitejs.dev/config/
// foundation-ui is the shared Material 3 Expressive package (sibling checkout, see its README).
const foundationUi = process.env.FOUNDATION_UI_DIR || fileURLToPath(new URL('../../../ds5-ui-m3e', import.meta.url))

const { localeChunks } = await import(pathToFileURL(resolve(foundationUi, 'src/build/localeChunks.js')).href)

// Release builds keep their source maps OUT of the shipped files: with SOURCEMAP_DIR set the maps are built "hidden" (no reference in the bundle) and moved to that folder, which CI keeps as a private
// artifact; error reports carry minified positions, the private pipeline maps them back to source lines (foundation-ui src/build/privateSourcemaps.js, tools/map-stack.mjs). Unset: nothing changes.
const privateMapsDir = process.env.SOURCEMAP_DIR
const privateSourcemaps = privateMapsDir ? (await import(pathToFileURL(resolve(foundationUi, 'src', 'build', 'privateSourcemaps.js')).href)).privateSourcemaps : null

export default defineConfig({
  // vue-production-20261117 §With Build Tools; vue-i18n-opt-20261117 §Feature build flags.
  // SFC templates are compiled by plugin-vue. Keep the message compiler: locales are fetched as JSON.
  define: {
    __VUE_PROD_DEVTOOLS__: false,
    __VUE_PROD_HYDRATION_MISMATCH_DETAILS__: false,
    __VUE_I18N_LEGACY_API__: false,
    __INTLIFY_PROD_DEVTOOLS__: false,
  },
  resolve: {
    dedupe: ['vue'],
    alias: [
      { find: /^vue$/, replacement: 'vue/dist/vue.runtime.esm-bundler.js' },
      ...foundationUiAliases(foundationUi),
    ],
  },
  plugins: [foundationSettings(foundationUi), foundationChunks(foundationUi), localeChunks(foundationUi), vue({ template: { compilerOptions: { isCustomElement: (tag) => tag.startsWith('md-') } } }), ViteEjsPlugin({ header, bootScript }), compressAssets(), ...(privateSourcemaps ? [privateSourcemaps({ dir: privateMapsDir })] : [])],
  root: resolve(assetsSrcPath),
  preview: {
    port: 3000,
    host: '0.0.0.0',
    open: false,
  },
  build: {
    outDir: resolve(assetsDstPath),
    emptyOutDir: true,
    chunkSizeWarningLimit: 1000,
    // Vite 8 使用 rolldown 内核：多入口 HTML 必须放在 rolldownOptions.input
    // 放到 rollupOptions.input 会被忽略，导致除 index.html 外其它页面 404
    // Source: ds5-vite-build-20261031, Multi-Page App and build.rolldownOptions.
    rolldownOptions: {
      input: {
        apps: resolve(assetsSrcPath, 'apps.html'),
        downloads: resolve(assetsSrcPath, 'downloads.html'),
        config: resolve(assetsSrcPath, 'config.html'),
        dualsense: resolve(assetsSrcPath, 'dualsense.html'),
        index: resolve(assetsSrcPath, 'index.html'),
        login: resolve(assetsSrcPath, 'login.html'),
        password: resolve(assetsSrcPath, 'password.html'),
        pin: resolve(assetsSrcPath, 'pin.html'),
        troubleshooting: resolve(assetsSrcPath, 'troubleshooting.html'),
        welcome: resolve(assetsSrcPath, 'welcome.html'),
      },
      output: {
        codeSplitting: { groups: foundationChunkGroups(foundationUi, assetsSrcPath) },
        // 优化chunk命名
        chunkFileNames: 'assets/generated/[name]-[hash].js',
        // 优化入口文件命名（只影响 JS 文件）
        entryFileNames: 'assets/generated/[name]-[hash].js',
        // 优化资源文件命名
        assetFileNames: (assetInfo) => {
          const name = assetInfo.name || ''
          const ext = name.split('.').pop()
          
          if (/\.(css)$/.test(name)) {
            return 'assets/generated/[name]-[hash].[ext]'
          }
          if (/\.(woff2?|eot|ttf|otf)$/.test(name)) {
            return 'assets/generated/fonts/[name]-[hash].[ext]'
          }
          if (/\.(png|jpe?g|gif|svg|webp|avif)$/.test(name)) {
            return 'assets/generated/images/[name]-[hash].[ext]'
          }
          return 'assets/generated/[name]-[hash].[ext]'
        },
      },
    },
    // 启用CSS代码分割
    cssCodeSplit: true,
    // 启用源码映射（生产环境可选）
    sourcemap: false,
    // 优化依赖预构建
    commonjsOptions: {
      include: [/node_modules/],
    },
  },
  // 优化依赖预构建
  optimizeDeps: {
    include: ['vue', 'vue-i18n', 'marked', 'nanoid', 'vuedraggable-es'],
  },
})
