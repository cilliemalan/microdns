import { afterEach, beforeEach, expect, test, vi } from "vitest"

import type { CachedAnswer } from "../api.ts"
import { type FakeServer, fakeServer, started } from "./server.ts"

beforeEach(() => {
  vi.useFakeTimers({ toFake: ["Date"], now: Date.parse("2026-12-09T10:15:00.000Z") })
})

afterEach(() => {
  vi.useRealTimers()
  vi.unstubAllGlobals()
})

async function call(method: string, path: string, body?: unknown, key?: string) {
  const headers: Record<string, string> = {}
  if (key) {
    headers.Authorization = `Bearer ${key}`
  }
  const response = await fetch(path, {
    method,
    headers,
    ...(body === undefined ? {} : { body: JSON.stringify(body) }),
  })
  const text = await response.text()
  return { status: response.status, body: text ? JSON.parse(text) : undefined }
}

function answer(name: string, type: string, ttl: number, ageSeconds = 0): CachedAnswer {
  return {
    name,
    type,
    rcode: "NOERROR",
    records: [{ name, type: "A", ttl, address: "192.0.2.1" }],
    ttl,
    remaining: ttl,
    cached: new Date(Date.now() - ageSeconds * 1000).toISOString(),
  }
}

test("healthz reports the configuration, with 503 when DNS has stopped", async () => {
  const server: FakeServer = { key: "k" }
  fakeServer(server)

  expect(await call("GET", "/healthz")).toEqual({
    status: 200,
    body: { status: "ok", started, upstreams: ["1.1.1.1:53"], cache_size: 10000, query_log_size: 1000 },
  })
  server.health = { status: "dns stopped", upstreams: [] }
  const stopped = await call("GET", "/healthz")
  expect(stopped.status).toBe(503)
  expect(stopped.body).toMatchObject({ status: "dns stopped", started, upstreams: [], cache_size: 10000 })
})

test("the API needs the key, and every request is recorded", async () => {
  const seen = fakeServer({ key: "k" })

  expect((await call("GET", "/records")).status).toBe(401)
  expect((await call("GET", "/records", undefined, "k")).status).toBe(200)
  expect(seen.map((request) => [request.method, request.path, request.authorization])).toEqual([
    ["GET", "/records", null],
    ["GET", "/records", "Bearer k"],
  ])
})

test("records are added, listed, filtered and deleted", async () => {
  const server: FakeServer = {}
  fakeServer(server)

  const web = await call("POST", "/records", { name: "Web.Test.", type: "a", address: "10.0.0.1", owner: "o" })
  expect(web).toEqual({
    status: 201,
    body: { id: expect.any(String), name: "web.test", type: "A", ttl: 0, address: "10.0.0.1", owner: "o" },
  })
  expect((await call("POST", "/records", { name: "web.test", type: "A", address: "10.0.0.1", ttl: 9, owner: "o" })))
    .toEqual({ status: 200, body: web.body })
  const batch = await call("POST", "/records", [
    { name: "mail.test", type: "MX", preference: 10, exchange: "mx.test" },
    { name: "_s._tcp.test", type: "SRV", priority: 1, weight: 2, port: 3, target: "web.test" },
  ])
  expect(batch.status).toBe(201)
  expect(server.records).toHaveLength(3)

  expect((await call("GET", "/records?owner=o")).body).toEqual([web.body])
  expect((await call("GET", "/records?type=mx")).body).toHaveLength(1)
  expect((await call("GET", `/records/${web.body.id}`)).body).toEqual(web.body)

  expect((await call("DELETE", `/records/${web.body.id}`)).status).toBe(204)
  expect((await call("DELETE", `/records/${web.body.id}`)).status).toBe(404)
  expect((await call("DELETE", "/records")).status).toBe(400)
  expect(await call("DELETE", "/records?all=true")).toEqual({ status: 200, body: { deleted: 2 } })
})

test("invalid records and CNAME conflicts are refused and change nothing", async () => {
  const server: FakeServer = {}
  fakeServer(server)

  for (const body of [
    { name: "bad name", type: "A", address: "10.0.0.1" },
    { name: "a.test", type: "NS", target: "b.test" },
    { name: "a.test", type: "A", address: "10.0.0.256" },
    { name: "a.test", type: "A", address: "10.0.0.1", target: "b.test" },
    { name: "a.test", type: "MX", preference: 70000, exchange: "b.test" },
    { name: "a.test", type: "TXT" },
  ]) {
    const response = await call("POST", "/records", body)
    expect(response.status, JSON.stringify(body)).toBe(400)
    expect(response.body.error).toEqual(expect.any(String))
  }
  await call("POST", "/records", { name: "a.test", type: "CNAME", target: "b.test" })
  expect((await call("POST", "/records", [
    { name: "c.test", type: "A", address: "10.0.0.1" },
    { name: "a.test", type: "A", address: "10.0.0.1" },
  ])).status).toBe(409)
  expect((await call("POST", "/records", { name: "a.test", type: "CNAME", target: "c.test", owner: "x" })).status)
    .toBe(409)
  expect(server.records).toHaveLength(1)
})

test("PUT /records/{id} updates in place, with 400, 404 and 409", async () => {
  const server: FakeServer = {}
  fakeServer(server)
  const first = (await call("POST", "/records", { name: "a.test", type: "A", address: "10.0.0.1", owner: "o" })).body
  await call("POST", "/records", { name: "a.test", type: "A", address: "10.0.0.2" })

  expect(await call("PUT", `/records/${first.id}`, { name: "a.test", type: "A", address: "10.0.0.3", ttl: 60 }))
    .toEqual({ status: 200, body: { id: first.id, name: "a.test", type: "A", ttl: 60, address: "10.0.0.3" } })
  expect(server.records![0]).toEqual({ id: first.id, name: "a.test", type: "A", ttl: 60, address: "10.0.0.3" })

  expect((await call("PUT", `/records/${first.id}`, { name: "b.test", type: "A", address: "10.0.0.3" })).status)
    .toBe(400)
  expect((await call("PUT", `/records/${first.id}`, { name: "a.test", type: "A", address: "10.0.0.2" })).status)
    .toBe(409)
  expect((await call("PUT", "/records/999", { name: "a.test", type: "A", address: "10.0.0.4" })).status).toBe(404)
  expect(server.records!.map((record) => record.type === "A" && record.address)).toEqual(["10.0.0.3", "10.0.0.2"])
})

test("zones are listed sorted, added and deleted; config zones stay", async () => {
  const server: FakeServer = { zones: [{ name: "test", source: "config" }] }
  fakeServer(server)

  expect((await call("PUT", "/zones/example.test")).status).toBe(201)
  expect((await call("PUT", "/zones/example.test")).status).toBe(200)
  expect((await call("PUT", "/zones/bad%20name")).status).toBe(400)
  expect((await call("GET", "/zones")).body).toEqual([
    { name: "example.test", source: "api" },
    { name: "test", source: "config" },
  ])
  expect((await call("DELETE", "/zones/test")).status).toBe(409)
  expect((await call("DELETE", "/zones/example.test")).status).toBe(204)
  expect((await call("DELETE", "/zones/example.test")).status).toBe(404)
})

test("the query log lists after a seq, filters and clears; 404 when disabled", async () => {
  const entry = { time: started, client: "192.0.2.9:5353", proto: "udp", rcode: "NOERROR", answers: 1 } as const
  const server: FakeServer = {
    queries: [
      { ...entry, seq: 1, name: "a.test", type: "A", source: "local" },
      { ...entry, seq: 2, name: "b.test", type: "AAAA", source: "forwarded" },
      { ...entry, seq: 3, name: "a.test", type: "AAAA", source: "cached" },
    ],
  }
  fakeServer(server)

  expect((await call("GET", "/queries?after=1")).body.map((e: { seq: number }) => e.seq)).toEqual([2, 3])
  expect((await call("GET", "/queries?name=A.test.&type=aaaa")).body.map((e: { seq: number }) => e.seq)).toEqual([3])
  expect(await call("DELETE", "/queries")).toEqual({ status: 200, body: { deleted: 3 } })
  expect((await call("GET", "/queries")).body).toEqual([])

  server.health = { query_log_size: 0 }
  expect((await call("GET", "/queries")).status).toBe(404)
})

test("the cache lists sorted with a countdown, filters and evicts; 404 when disabled", async () => {
  const server: FakeServer = {
    cache: [answer("b.test", "A", 60), answer("a.test", "TXT", 300, 100), answer("a.test", "A", 30, 30)],
  }
  fakeServer(server)

  const listed = await call("GET", "/cache")
  expect(listed.body.map((a: CachedAnswer) => [a.name, a.type, a.remaining])).toEqual([
    ["a.test", "TXT", 200],
    ["b.test", "A", 60],
  ])
  vi.advanceTimersByTime(10_500)
  expect((await call("GET", "/cache?name=B.test.&type=a")).body.map((a: CachedAnswer) => a.remaining)).toEqual([50])

  expect(await call("DELETE", "/cache?type=A")).toEqual({ status: 200, body: { deleted: 1 } })
  expect(await call("DELETE", "/cache")).toEqual({ status: 200, body: { deleted: 1 } })

  server.health = { cache_size: 0 }
  expect((await call("GET", "/cache")).status).toBe(404)
  expect((await call("DELETE", "/cache")).status).toBe(404)
})

test("adding records and zones drops the cached answers they shadow", async () => {
  const server: FakeServer = {
    records: [{ id: "r1", name: "x.c.test", type: "A", ttl: 0, address: "10.0.0.1" }],
    cache: [
      answer("a.test", "A", 60),
      answer("a.test", "MX", 60),
      answer("d.b.test", "A", 60),
      answer("b.test", "A", 60),
      answer("e.c.test", "A", 60),
      answer("c.test", "A", 60),
      answer("z.zone.test", "A", 60),
      answer("other.test", "A", 60),
    ],
  }
  fakeServer(server)
  const names = () => server.cache!.map((a) => `${a.name}/${a.type}`)

  await call("POST", "/records", { name: "a.test", type: "TXT", text: "hi" })
  expect(names()).not.toContain("a.test/A")
  expect(names()).not.toContain("a.test/MX")

  // A wildcard shadows names below its parent; a new name makes empty ancestors.
  await call("POST", "/records", { name: "*.b.test", type: "A", address: "10.0.0.2" })
  await call("POST", "/records", { name: "y.e.c.test", type: "A", address: "10.0.0.3" })
  expect(names()).toEqual(["c.test/A", "z.zone.test/A", "other.test/A"])

  await call("PUT", "/zones/zone.test")
  expect(names()).toEqual(["c.test/A", "other.test/A"])
})

test("a configured failure answers 500 until it is cleared", async () => {
  const server: FakeServer = { fail: ["/zones"] }
  fakeServer(server)

  expect((await call("GET", "/zones")).status).toBe(500)
  expect((await call("GET", "/records")).status).toBe(200)
  server.fail = []
  expect((await call("GET", "/zones")).status).toBe(200)
})
