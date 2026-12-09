import { screen, within } from "@testing-library/dom"
import userEvent from "@testing-library/user-event"
import { settle } from "@ui-sdk/core/testing"
import { createAgent } from "@ui-sdk/web/agent"
import { afterEach, describe, expect, test, vi } from "vitest"

import type { CachedAnswer, CachedRecord } from "./api.ts"
import { mountApp } from "./app.ts"
import { filterCache, formatCached, isPositive, localRecords, readCacheFilters } from "./cache.ts"
import { type FakeServer, fakeServer } from "./test/server.ts"

function answer(
  name: string,
  type: string,
  records: CachedRecord[],
  { ttl = 300, age = 0, rcode = "NOERROR" } = {},
): CachedAnswer {
  return {
    name,
    type,
    rcode,
    records,
    ttl,
    remaining: ttl - age,
    cached: new Date(Date.now() - age * 1000).toISOString(),
  }
}

const a = (name: string, address: string, ttl = 300): CachedRecord => ({ name, type: "A", ttl, address })

const chain = answer("www.example.com", "A", [
  { name: "www.example.com", type: "CNAME", ttl: 600, target: "edge.example.net" },
  a("edge.example.net", "192.0.2.10", 60),
])
const https = answer("example.com", "HTTPS", [
  { name: "example.com", type: "HTTPS", ttl: 300, data: "\\# 3 000100" },
])
const missing = answer("nowhere.example.com", "A", [], { rcode: "NXDOMAIN", ttl: 30 })
const plain = answer("example.com", "A", [a("example.com", "93.184.215.14"), a("example.com", "93.184.215.15")])

// The fixtures above are built when the module loads, possibly seconds before a
// test runs on a busy machine: restamp them as cached just now, keeping their age.
const fresh = (cached: CachedAnswer): CachedAnswer => ({
  ...structuredClone(cached),
  cached: new Date(Date.now() - (cached.ttl - cached.remaining) * 1000).toISOString(),
})

const answers = () => [plain, https, missing, chain].map(fresh)

describe("helpers", () => {
  test("cached records are formatted as in the records table, or as hex", () => {
    expect(formatCached(chain.records[0])).toBe("edge.example.net")
    expect(formatCached(https.records[0])).toBe("\\# 3 000100")
  })

  test("positive answers have a record of the query type", () => {
    expect([plain, https, missing, chain].map(isPositive)).toEqual([true, true, false, true])
    const cnameOnly = answer("x.test", "A", [{ name: "x.test", type: "CNAME", ttl: 5, target: "y.test" }])
    expect(isPositive(cnameOnly)).toBe(false)
  })

  test("Make local takes the records at the answer's own name in /records form", () => {
    expect(localRecords(chain)).toEqual([
      { name: "www.example.com", type: "CNAME", ttl: 600, target: "edge.example.net" },
    ])
    expect(localRecords(plain)).toHaveLength(2)
    expect(localRecords(https)).toEqual([])
  })

  test("filters match part of the name and the type, and come from the route", () => {
    const names = (name: string, type: string | null) =>
      filterCache(answers(), { name, type }).map((x) => `${x.name}/${x.type}`)
    expect(names("WWW", null)).toEqual(["www.example.com/A"])
    expect(names("example", "A")).toEqual(["example.com/A", "nowhere.example.com/A", "www.example.com/A"])
    expect(readCacheFilters(new URLSearchParams("name=ex&type=https"))).toEqual({
      name: "ex",
      type: "HTTPS",
    })
  })
})

let unmount: (() => void) | undefined

afterEach(() => {
  unmount?.()
  unmount = undefined
  history.replaceState(null, "", location.pathname)
  vi.useRealTimers()
  vi.restoreAllMocks()
  vi.unstubAllGlobals()
})

function mount(hash = "#/cache") {
  history.replaceState(null, "", `${location.pathname}${hash}`)
  const root = document.createElement("div")
  document.body.append(root)
  unmount = mountApp(root)
}

async function cacheView(text: string) {
  const region = within(await screen.findByRole("region", { name: "Cache" }))
  await region.findByText(text)
  await settle()
  return region
}

function rows(): string[][] {
  const table = screen.getByRole("table", { name: "Cache" })
  return within(table)
    .getAllByRole("row")
    .slice(1)
    .map((row) =>
      within(row)
        .getAllByRole("cell")
        .slice(0, 5)
        .map((cell) => [...cell.querySelectorAll("li")].map((li) => li.textContent).join(" | ") || cell.textContent || ""),
    )
}

const keys = () => rows().map((row) => `${row[0]}/${row[1]}`)

async function revisit() {
  await new Promise((resolve) => setTimeout(resolve))
  let hidden = true
  vi.spyOn(document, "hidden", "get").mockImplementation(() => hidden)
  document.dispatchEvent(new Event("visibilitychange"))
  hidden = false
  document.dispatchEvent(new Event("visibilitychange"))
}

async function confirmation(name: string) {
  const element = await screen.findByRole("alertdialog", { name })
  await settle()
  return within(element)
}

test("the table shows each answer's rcode, records and remaining TTL", async () => {
  fakeServer({ cache: answers() })
  const timeout = vi.spyOn(globalThis, "setTimeout")
  mount()
  await cacheView("4 cached answers")

  const headers = within(screen.getByRole("table")).getAllByRole("columnheader")
  expect(headers.map((header) => header.textContent)).toEqual([
    "Name",
    "Type",
    "Rcode",
    "Records",
    "TTL",
    "Actions",
  ])
  expect(rows()).toEqual([
    ["example.com", "A", "NOERROR", "A 93.184.215.14 | A 93.184.215.15", "300"],
    ["example.com", "HTTPS", "NOERROR", "HTTPS \\# 3 000100", "300"],
    ["nowhere.example.com", "A", "NXDOMAIN", "—", "30"],
    ["www.example.com", "A", "NOERROR", "CNAME edge.example.net | edge.example.net A 192.0.2.10", "300"],
  ])
  expect(timeout.mock.calls.some(([, delay]) => delay === 5000)).toBe(true)
})

test("the TTL counts down every second, and a row goes when it reaches 0", async () => {
  let now = Date.now()
  vi.spyOn(Date, "now").mockImplementation(() => now)
  const interval = vi.spyOn(globalThis, "setInterval")
  fakeServer({ cache: [answer("short.test", "A", [a("short.test", "192.0.2.1")], { ttl: 2 }), fresh(plain)] })
  mount()
  const view = await cacheView("2 cached answers")
  expect(rows().map((row) => row[4])).toEqual(["300", "2"])
  const tick = interval.mock.calls.find(([, delay]) => delay === 1000)![0] as () => void

  now += 1000
  tick()
  expect(rows().map((row) => row[4])).toEqual(["299", "1"])
  now += 1000
  tick()
  expect(keys()).toEqual(["example.com/A"])
  expect(view.getByText("1 cached answer")).toBeTruthy()
})

test("refetching shows what the server cached meanwhile", async () => {
  const server: FakeServer = { cache: [structuredClone(plain)] }
  fakeServer(server)
  mount()
  const view = await cacheView("1 cached answer")
  server.cache!.push(structuredClone(chain))
  await revisit()
  await view.findByText("2 cached answers")
})

test("filters in the route apply, and typing a name is kept in the route", async () => {
  fakeServer({ cache: answers() })
  const user = userEvent.setup()
  mount("#/cache?type=a")
  const view = await cacheView("3 of 4 cached answers")
  expect(view.getByRole("combobox", { name: "Type" }).textContent).toContain("A")

  await user.type(view.getByRole("searchbox", { name: "Name" }), "www")
  await view.findByText("1 of 4 cached answers")
  expect(keys()).toEqual(["www.example.com/A"])
  expect(location.hash).toBe("#/cache?name=www&type=A")

  await user.clear(view.getByRole("searchbox", { name: "Name" }))
  await user.type(view.getByRole("searchbox", { name: "Name" }), "zzz")
  expect(await view.findByText("No cached answers match the filters.")).toBeTruthy()
})

test("at most 500 rows are shown, with a note to filter further", async () => {
  fakeServer({
    cache: Array.from({ length: 501 }, (_, i) =>
      answer(`n${String(i).padStart(3, "0")}.test`, "A", [a(`n${String(i).padStart(3, "0")}.test`, "192.0.2.1")]),
    ),
  })
  const user = userEvent.setup()
  mount()
  const view = await cacheView("501 cached answers")
  expect(rows()).toHaveLength(500)
  const note = view.getByText(/Showing 500 of 501/)
  expect(note.hidden).toBe(false)

  await user.type(view.getByRole("searchbox", { name: "Name" }), "n00")
  await view.findByText("10 of 501 cached answers")
  expect(note.hidden).toBe(true)
})

test("an empty cache says so, and Flush cache is disabled", async () => {
  fakeServer({})
  mount()
  const view = await cacheView("0 cached answers")
  expect(view.getByText(/The cache is empty/)).toBeTruthy()
  expect(view.getByRole("button", { name: "Flush cache" }).hasAttribute("disabled")).toBe(true)
})

test("Evict drops one answer on the server and in the table", async () => {
  const server: FakeServer = { cache: answers() }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  mount()
  const view = await cacheView("4 cached answers")

  await user.click(view.getByRole("button", { name: "Evict www.example.com A" }))
  await view.findByText("3 cached answers")
  expect(seen.some((r) => r.method === "DELETE" && r.path === "/cache?name=www.example.com&type=A")).toBe(true)
  expect(server.cache!.map((x) => x.name)).not.toContain("www.example.com")
})

test("Flush cache empties the whole cache whatever the filters, after confirming the count", async () => {
  const server: FakeServer = { cache: answers() }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  mount("#/cache?name=www")
  const view = await cacheView("1 of 4 cached answers")

  await user.click(view.getByRole("button", { name: "Flush cache" }))
  let ask = await confirmation("Flush the cache?")
  expect(ask.getByText(/all 4 cached answers/)).toBeTruthy()
  await user.click(ask.getByRole("button", { name: "Cancel" }))
  await vi.waitFor(() => expect(screen.queryByRole("alertdialog")).toBeNull())
  expect(server.cache).toHaveLength(4)

  await user.click(view.getByRole("button", { name: "Flush cache" }))
  ask = await confirmation("Flush the cache?")
  await user.click(ask.getByRole("button", { name: "Yes, delete" }))
  await view.findByText("0 cached answers")
  expect(server.cache).toEqual([])
  expect(seen.some((r) => r.method === "DELETE" && r.path === "/cache")).toBe(true)
})

test("Make local lists the records it adds, leaving out the rest of a CNAME chain", async () => {
  const server: FakeServer = { cache: answers(), records: [] }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  mount()
  const view = await cacheView("4 cached answers")
  expect(view.queryByRole("button", { name: "Make local nowhere.example.com A" })).toBeNull()

  await user.click(view.getByRole("button", { name: "Make local www.example.com A" }))
  const ask = await confirmation("Make www.example.com A local?")
  expect(ask.getByText(/www\.example\.com CNAME edge\.example\.net \(TTL 600\)/)).toBeTruthy()
  expect(ask.queryByText(/192\.0\.2\.10/)).toBeNull()
  await user.click(ask.getByRole("button", { name: "Yes, add" }))

  // The new record also shadows its empty ancestors, example.com among them (v3 §3.3).
  await view.findByText("1 cached answer")
  expect(keys()).toEqual(["nowhere.example.com/A"])
  expect(seen.find((r) => r.method === "POST")!.body).toEqual([
    { name: "www.example.com", type: "CNAME", ttl: 600, target: "edge.example.net" },
  ])
  expect(server.records).toEqual([
    { id: expect.any(String), name: "www.example.com", type: "CNAME", ttl: 600, target: "edge.example.net" },
  ])
})

test("Make local is disabled, with the reason, when no record can be stored", async () => {
  fakeServer({ cache: answers() })
  mount()
  const view = await cacheView("4 cached answers")
  const make = view.getByRole("button", { name: "Make local example.com HTTPS" })
  expect(make.getAttribute("aria-disabled")).toBe("true")
  expect(make.getAttribute("aria-describedby")).toBeTruthy()
  expect(document.getElementById(make.getAttribute("aria-describedby")!)!.textContent).toBe(
    "No record at example.com has a form microdns can store.",
  )
})

test("a server error from Make local is shown on the row", async () => {
  const server: FakeServer = {
    cache: answers(),
    records: [{ id: "r1", name: "example.com", type: "CNAME", ttl: 0, target: "other.test" }],
  }
  fakeServer(server)
  const user = userEvent.setup()
  mount()
  const view = await cacheView("4 cached answers")

  await user.click(view.getByRole("button", { name: "Make local example.com A" }))
  const ask = await confirmation("Make example.com A local?")
  expect(ask.getByText(/93\.184\.215\.14 \(TTL 300\)/)).toBeTruthy()
  expect(ask.getByText(/93\.184\.215\.15 \(TTL 300\)/)).toBeTruthy()
  await user.click(ask.getByRole("button", { name: "Yes, add" }))

  const row = view.getByRole("button", { name: "Evict example.com A" }).closest("tr")!
  expect(
    (await within(row).findByRole("alert")).textContent,
  ).toBe("Cannot make local: a CNAME at example.com cannot coexist with other records")
  expect(server.records).toHaveLength(1)
})

test("a disabled cache, or no upstream, says which and names the variable", async () => {
  const server: FakeServer = { health: { cache_size: 0 } }
  fakeServer(server)
  mount()
  const view = await cacheView("The cache is disabled. Set MICRODNS_CACHE_SIZE to turn it on.")
  expect(view.queryByRole("button", { name: "Flush cache" })).toBeNull()
  unmount!()

  server.health = { upstreams: [] }
  mount()
  await cacheView(
    "No upstream is configured, so nothing is forwarded or cached. Set MICRODNS_UPSTREAM to turn forwarding on.",
  )
})

test("a failed fetch shows an error, and Try again recovers", async () => {
  const server: FakeServer = { cache: answers(), fail: ["/cache"] }
  fakeServer(server)
  const user = userEvent.setup()
  mount()
  const region = within(await screen.findByRole("region", { name: "Cache" }))
  const alert = await region.findByRole("alert")
  expect(within(alert).getByRole("heading", { name: "Cannot load the cache" })).toBeTruthy()

  server.fail = []
  await user.click(within(alert).getByRole("button", { name: "Try again" }))
  await region.findByText("4 cached answers")
})

test("an agent can make a cached answer local", async () => {
  const server: FakeServer = { cache: answers(), records: [] }
  fakeServer(server)
  mount()
  const view = await cacheView("4 cached answers")
  let approve = false
  const agent = createAgent({ allow: (step) => !step.confirm || approve })

  const opened = await agent.act({ steps: [{ ref: "Make local example.com A", action: "press" }] })
  expect(opened.ok, opened.error?.message).toBe(true)
  await confirmation("Make example.com A local?")
  const refused = await agent.act({ steps: [{ ref: "Yes, add", action: "press" }] })
  expect(refused.ok).toBe(false)
  expect(server.records).toEqual([])

  approve = true
  const confirmed = await agent.act({ steps: [{ ref: "Yes, add", action: "press" }] })
  expect(confirmed.ok, confirmed.error?.message).toBe(true)

  await vi.waitFor(() =>
    expect(server.records!.map((r) => [r.name, r.type, r.ttl, "address" in r ? r.address : ""])).toEqual([
      ["example.com", "A", 300, "93.184.215.14"],
      ["example.com", "A", 300, "93.184.215.15"],
    ]),
  )
  // Adding records at example.com drops its cached answers of every type (v3 §3.3).
  await view.findByText("2 cached answers")
})
