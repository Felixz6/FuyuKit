import { defineConfig, mergeConfig } from 'vitest/config'
import viteConfig from './vite.config.ts'

const nodeExecArgv =
  typeof process.allowedNodeEnvironmentFlags?.has === 'function' &&
  process.allowedNodeEnvironmentFlags.has('--no-experimental-webstorage')
    ? ['--no-experimental-webstorage']
    : []

export default mergeConfig(
  viteConfig,
  defineConfig({
    test: {
      execArgv: nodeExecArgv,
    },
  }),
)
