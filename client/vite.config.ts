import { defineConfig } from "vite"

// `pnpm dev` forwards API calls to a running microdns.
const api = process.env.MICRODNS_API ?? "http://localhost:8080"

export default defineConfig({
  build: {
    // The CMake build writes into its own build directory.
    outDir: process.env.MICRODNS_CLIENT_OUT_DIR ?? "dist",
    emptyOutDir: true,
  },
  server: {
    proxy: Object.fromEntries(
      ["/healthz", "/records", "/zones", "/queries", "/cache", "/faults"].map((path) => [path, api]),
    ),
  },
})
