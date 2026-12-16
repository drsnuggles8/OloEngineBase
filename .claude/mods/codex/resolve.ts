// Lets Node load the mods' TypeScript as written for Claude Code's mod engine.
//
// The mods import their siblings without an extension (`from './guards'`), which Claude Code's
// bundler resolves and Node's ESM loader does not. Importing this module first registers a
// resolve hook that retries a failed extensionless relative import with `.ts` appended. It must
// run before any mod module is linked, so the adapter and the tests import the mods dynamically
// after it.

import { registerHooks } from 'node:module'

const HAS_EXTENSION = /\.[cm]?[jt]sx?$/

registerHooks({
  resolve(specifier, context, nextResolve) {
    try {
      return nextResolve(specifier, context)
    } catch (error) {
      const isRelative = specifier.startsWith('./') || specifier.startsWith('../')
      if (!isRelative || HAS_EXTENSION.test(specifier)) {
        throw error
      }
      return nextResolve(`${specifier}.ts`, context)
    }
  },
})
