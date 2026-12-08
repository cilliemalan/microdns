import { vi } from "vitest"

import type { Zone } from "../api.ts"

export interface FakeServer {
  key?: string
  zones?: Zone[]
  health?: { status: number; body: { status: string } }
  failZones?: boolean
}

export interface Seen {
  path: string
  authorization: string | null
}

function json(status: number, body: unknown): Response {
  return new Response(JSON.stringify(body), {
    status,
    headers: { "Content-Type": "application/json" },
  })
}

// Answers like microdns: /healthz is open, the rest needs `key` when it's set.
export function fakeServer(server: FakeServer): Seen[] {
  const seen: Seen[] = []
  vi.stubGlobal(
    "fetch",
    vi.fn(async (input: RequestInfo | URL, init?: RequestInit) => {
      const path = String(input)
      const authorization = new Headers(init?.headers).get("Authorization")
      seen.push({ path, authorization })
      if (path === "/healthz") {
        const health = server.health ?? { status: 200, body: { status: "ok" } }
        return json(health.status, health.body)
      }
      if (server.key !== undefined && authorization !== `Bearer ${server.key}`) {
        return json(401, { error: "missing or invalid API key" })
      }
      if (path === "/zones") {
        return server.failZones
          ? json(500, { error: "internal error" })
          : json(200, server.zones ?? [])
      }
      return json(404, { error: "not found" })
    }),
  )
  return seen
}
