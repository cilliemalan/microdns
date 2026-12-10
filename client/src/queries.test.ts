import { screen, within } from "@testing-library/dom"
import userEvent from "@testing-library/user-event"
import { settle } from "@ui-sdk/core/testing"
import { createAgent } from "@ui-sdk/web/agent"
import { afterEach, describe, expect, test, vi } from "vitest"

import type { QueryEntry } from "./api.ts"
import { mountApp } from "./app.ts"
import { filterQueries, mergeQueries, readQueryFilters } from "./queries.ts"
import { type FakeServer, fakeServer } from "./test/server.ts"

function entry(seq: number, name: string, type: string, source: QueryEntry["source"]): QueryEntry {
  return {
    seq,
    time: `2026-12-09T10:00:${String(seq % 60).padStart(2, "0")}.000Z`,
    client: "192.0.2.7:5353",
    proto: seq % 2 === 0 ? "tcp" : "udp",
    name,
    type,
    rcode: source === "local" ? "NOERROR" : "NXDOMAIN",
    answers: source === "local" ? 1 : 0,
    source,
  }
}

const queries: QueryEntry[] = [
  entry(1, "web.test", "A", "local"),
  entry(2, "example.com", "AAAA", "forwarded"),
  entry(3, "example.com", "HTTPS", "cached"),
  entry(4, "api.web.test", "A", "forwarded"),
]

describe("helpers", () => {
  test("new entries go on top, and only the newest are kept", () => {
    const merged = mergeQueries([queries[1], queries[0]], [queries[2], queries[3]], 3)
    expect(merged.map((e) => e.seq)).toEqual([4, 3, 2])
    expect(mergeQueries(merged, [queries[3]]).map((e) => e.seq)).toEqual([4, 3, 2])
  })

  test("filters match part of the name and the type", () => {
    const seqs = (name: string, type: string | null) =>
      filterQueries(queries, { name, type }).map((e) => e.seq)
    expect(seqs("WEB", null)).toEqual([1, 4])
    expect(seqs("web", "A")).toEqual([1, 4])
    expect(seqs("", "HTTPS")).toEqual([3])
  })

  test("the route's filters are read", () => {
    expect(readQueryFilters(new URLSearchParams("name=web&type=https"))).toEqual({
      name: "web",
      type: "HTTPS",
    })
    expect(readQueryFilters(new URLSearchParams("type="))).toEqual({ name: "", type: null })
  })
})

let unmount: (() => void) | undefined

afterEach(() => {
  unmount?.()
  unmount = undefined
  history.replaceState(null, "", location.pathname)
  vi.restoreAllMocks()
  vi.unstubAllGlobals()
})

function mount(hash = "#/queries") {
  history.replaceState(null, "", `${location.pathname}${hash}`)
  const root = document.createElement("div")
  document.body.append(root)
  unmount = mountApp(root)
}

async function queriesView(text: string) {
  const region = within(await screen.findByRole("region", { name: "Query log" }))
  await region.findByText(text)
  await settle()
  return region
}

function rows(): string[][] {
  const table = screen.getByRole("table", { name: "Query log" })
  return within(table)
    .getAllByRole("row")
    .slice(1)
    .map((row) =>
      within(row)
        .getAllByRole("cell")
        .slice(1, 8)
        .map((cell) => cell.textContent ?? ""),
    )
}

const names = () => rows().map((row) => row[2])

// Hides and shows the tab, which polls at once.
async function revisit() {
  await new Promise((resolve) => setTimeout(resolve))
  let hidden = true
  vi.spyOn(document, "hidden", "get").mockImplementation(() => hidden)
  document.dispatchEvent(new Event("visibilitychange"))
  hidden = false
  document.dispatchEvent(new Event("visibilitychange"))
}

async function dialog(name: string) {
  const element = await screen.findByRole("dialog", { name })
  await settle()
  return within(element)
}

async function confirmation(name: string) {
  const element = await screen.findByRole("alertdialog", { name })
  await settle()
  return within(element)
}

test("the table shows entries newest first, with the source as a badge", async () => {
  fakeServer({ queries: structuredClone(queries) })
  mount()
  await queriesView("4 queries")

  const headers = within(screen.getByRole("table")).getAllByRole("columnheader")
  expect(headers.map((header) => header.textContent)).toEqual([
    "Time",
    "Client",
    "Protocol",
    "Name",
    "Type",
    "Rcode",
    "Answers",
    "Source",
    "Actions",
  ])
  expect(rows()).toEqual([
    ["192.0.2.7:5353", "TCP", "api.web.test", "A", "NXDOMAIN", "0", "forwarded"],
    ["192.0.2.7:5353", "UDP", "example.com", "HTTPS", "NXDOMAIN", "0", "cached"],
    ["192.0.2.7:5353", "TCP", "example.com", "AAAA", "NXDOMAIN", "0", "forwarded"],
    ["192.0.2.7:5353", "UDP", "web.test", "A", "NOERROR", "1", "local"],
  ])
  const time = screen.getAllByRole("row")[1].querySelector("time")!
  expect(time.dateTime).toBe("2026-12-09T10:00:04.000Z")
})

test("fault rows show the badge, a dropped query as no reply, and no Add record…", async () => {
  fakeServer({
    queries: [
      { ...entry(1, "mail.test", "MX", "fault"), rcode: "SERVFAIL" },
      { ...entry(2, "spf.test", "TXT", "fault"), rcode: null },
    ],
  })
  mount()
  const view = await queriesView("2 queries")
  expect(rows()).toEqual([
    ["192.0.2.7:5353", "TCP", "spf.test", "TXT", "no reply", "0", "fault"],
    ["192.0.2.7:5353", "UDP", "mail.test", "MX", "SERVFAIL", "0", "fault"],
  ])
  expect(view.queryByRole("button", { name: /^Add record for/ })).toBeNull()
})

test("polling asks for entries after the newest seq and adds them on top", async () => {
  const server: FakeServer = { queries: structuredClone(queries.slice(0, 2)) }
  const seen = fakeServer(server)
  const timeout = vi.spyOn(globalThis, "setTimeout")
  mount()
  const view = await queriesView("2 queries")
  expect(timeout.mock.calls.some(([, delay]) => delay === 1000)).toBe(true)
  expect(seen.filter((r) => r.path.startsWith("/queries"))[0].path).toBe("/queries")

  server.queries!.push(...structuredClone(queries.slice(2)))
  await revisit()
  await view.findByText("4 queries")
  expect(seen.filter((r) => r.path.startsWith("/queries")).at(-1)!.path).toBe("/queries?after=2")
  expect(names()).toEqual(["api.web.test", "example.com", "example.com", "web.test"])
})

test("the page keeps the newest 1000 entries", async () => {
  const server: FakeServer = {
    queries: Array.from({ length: 1001 }, (_, i) => entry(i + 1, `n${i + 1}.test`, "A", "forwarded")),
  }
  fakeServer(server)
  mount()
  await queriesView("1000 queries")
  expect(names()[0]).toBe("n1001.test")
  expect(names().at(-1)).toBe("n2.test")
  // Rendering 1000 rows in jsdom takes seconds, more on a busy machine.
}, 30_000)

test("Pause stops polling until resumed, and resuming fetches what arrived", async () => {
  const server: FakeServer = { queries: structuredClone(queries.slice(0, 1)) }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  mount()
  const view = await queriesView("1 query")
  const pause = view.getByRole("button", { name: "Pause" })

  await user.click(pause)
  expect(pause.getAttribute("aria-pressed")).toBe("true")
  expect(view.getByText("1 query, paused")).toBeTruthy()
  const fetches = seen.filter((r) => r.path.startsWith("/queries")).length
  server.queries!.push(structuredClone(queries[1]))
  await revisit()
  await new Promise((resolve) => setTimeout(resolve, 50))
  expect(seen.filter((r) => r.path.startsWith("/queries")).length).toBe(fetches)
  expect(view.getByText("1 query, paused")).toBeTruthy()

  await user.click(pause)
  await view.findByText("2 queries")
  expect(names()).toEqual(["example.com", "web.test"])
})

test("filters in the route apply, and typing a name is kept in the route", async () => {
  fakeServer({ queries: structuredClone(queries) })
  const user = userEvent.setup()
  mount("#/queries?type=a")
  const view = await queriesView("2 of 4 queries")
  expect(names()).toEqual(["api.web.test", "web.test"])
  expect(view.getByRole("combobox", { name: "Type" }).textContent).toContain("A")

  await user.type(view.getByRole("searchbox", { name: "Name" }), "api")
  await view.findByText("1 of 4 queries")
  expect(location.hash).toBe("#/queries?name=api&type=A")
})

test("clicking a name filters by it", async () => {
  fakeServer({ queries: structuredClone(queries) })
  const user = userEvent.setup()
  mount()
  const view = await queriesView("4 queries")

  await user.click(view.getAllByRole("button", { name: "Filter by example.com" })[0])
  await view.findByText("2 of 4 queries")
  expect(names()).toEqual(["example.com", "example.com"])
  expect((view.getByRole("searchbox", { name: "Name" }) as HTMLInputElement).value).toBe(
    "example.com",
  )
  expect(location.hash).toBe("#/queries?name=example.com")
})

test("no match says the filters hide every entry; an empty log says so", async () => {
  const server: FakeServer = { queries: [] }
  fakeServer(server)
  mount("#/queries?name=nothing")
  const view = await queriesView("0 queries")
  expect(view.getByText(/No queries yet/)).toBeTruthy()
  expect(view.getByRole("button", { name: "Clear log" }).hasAttribute("disabled")).toBe(true)

  server.queries!.push(structuredClone(queries[0]))
  await revisit()
  await view.findByText("0 of 1 query")
  expect(view.getByText("No queries match the filters.")).toBeTruthy()
})

test("only non-local rows offer Add record…, which fills in the name and a supported type", async () => {
  fakeServer({ queries: structuredClone(queries) })
  const user = userEvent.setup()
  mount()
  const view = await queriesView("4 queries")
  expect(view.queryByRole("button", { name: "Add record for web.test A" })).toBeNull()

  await user.click(view.getByRole("button", { name: "Add record for example.com AAAA" }))
  let add = await dialog("Add record")
  expect((add.getByRole("textbox", { name: "Record name" }) as HTMLInputElement).value).toBe(
    "example.com",
  )
  expect(add.getByRole("combobox", { name: "Record type" }).textContent).toContain("AAAA")
  expect(add.getByRole("textbox", { name: "IPv6 address" })).toBeTruthy()
  await user.click(add.getByRole("button", { name: "Cancel" }))
  await vi.waitFor(() => expect(screen.queryByRole("dialog")).toBeNull())

  await user.click(view.getByRole("button", { name: "Add record for example.com HTTPS" }))
  add = await dialog("Add record")
  expect(add.getByRole("textbox", { name: "IPv4 address" })).toBeTruthy()
})

test("an invalid name from the log is refused in the dialog", async () => {
  fakeServer({ queries: [entry(1, "bad name.test", "A", "forwarded")] })
  const user = userEvent.setup()
  mount()
  const view = await queriesView("1 query")

  await user.click(view.getByRole("button", { name: "Add record for bad name.test A" }))
  const add = await dialog("Add record")
  await user.type(add.getByRole("textbox", { name: "IPv4 address" }), "192.0.2.1")
  await user.click(add.getByRole("button", { name: "Save" }))
  expect(await add.findByText("invalid name")).toBeTruthy()
})

test("Clear log asks first, then empties the server's log and the table", async () => {
  const server: FakeServer = { queries: structuredClone(queries) }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  mount()
  const view = await queriesView("4 queries")

  await user.click(view.getByRole("button", { name: "Clear log" }))
  const ask = await confirmation("Clear the query log?")
  expect(ask.getByText(/all 4 entries/)).toBeTruthy()
  await user.click(ask.getByRole("button", { name: "Cancel" }))
  await vi.waitFor(() => expect(screen.queryByRole("alertdialog")).toBeNull())
  expect(server.queries!.length).toBe(4)

  await user.click(view.getByRole("button", { name: "Clear log" }))
  await user.click((await confirmation("Clear the query log?")).getByRole("button", { name: "Yes, delete" }))
  await view.findByText("0 queries")
  expect(server.queries).toEqual([])
  expect(seen.some((r) => r.method === "DELETE" && r.path === "/queries")).toBe(true)

  server.queries!.push(entry(5, "new.test", "A", "forwarded"))
  await revisit()
  await view.findByText("1 query")
  expect(seen.filter((r) => r.path.startsWith("/queries?")).at(-1)!.path).toBe("/queries?after=4")
})

test("a disabled query log says so and offers no controls", async () => {
  fakeServer({ health: { query_log_size: 0 } })
  mount()
  const view = await queriesView(
    "The query log is disabled. Set MICRODNS_QUERY_LOG_SIZE to turn it on.",
  )
  expect(view.queryByRole("button", { name: "Pause" })).toBeNull()
  expect(view.queryByRole("button", { name: "Clear log" })).toBeNull()
})

test("a failed fetch shows an error, and Try again recovers", async () => {
  const server: FakeServer = { queries: structuredClone(queries), fail: ["/queries"] }
  fakeServer(server)
  const user = userEvent.setup()
  mount()
  const region = within(await screen.findByRole("region", { name: "Query log" }))
  const alert = await region.findByRole("alert")
  expect(within(alert).getByRole("heading", { name: "Cannot load the query log" })).toBeTruthy()

  expect(alert.textContent).toContain("microdns answered with an error (500): internal error")
  expect(alert.textContent).not.toContain("/queries")

  server.fail = []
  await user.click(within(alert).getByRole("button", { name: "Try again" }))
  await region.findByText("4 queries")
})

test("losing contact keeps the rows, says so, and recovers by itself", async () => {
  const server: FakeServer = { queries: structuredClone(queries) }
  fakeServer(server)
  mount()
  const view = await queriesView("4 queries")

  server.fail = ["/queries"]
  await revisit()
  const notice = await view.findByText(/^The list stopped updating at .*\. microdns answered with an error \(500\): internal error\./)
  expect(notice.textContent).toContain("Retrying automatically.")
  expect(names()).toEqual(["api.web.test", "example.com", "example.com", "web.test"])
  expect(view.queryByRole("alert")).toBeNull()

  server.fail = []
  server.queries!.push(entry(5, "back.test", "A", "forwarded"))
  await view.findByText("5 queries", undefined, { timeout: 4000 })
  expect(view.queryByText(/^The list stopped updating/)).toBeNull()
})

test("Try now retries at once after losing contact", async () => {
  const server: FakeServer = { queries: structuredClone(queries) }
  fakeServer(server)
  const user = userEvent.setup()
  mount()
  const view = await queriesView("4 queries")

  server.fail = ["/queries"]
  await revisit()
  await view.findByText(/^The list stopped updating/)
  await settle()

  server.fail = []
  server.queries!.push(entry(5, "back.test", "A", "forwarded"))
  await user.click(view.getByRole("button", { name: "Try now" }))
  await view.findByText("5 queries")
  expect(view.queryByText(/^The list stopped updating/)).toBeNull()
})

test("a server restart clears the table and its cursor", async () => {
  const server: FakeServer = { queries: structuredClone(queries) }
  const seen = fakeServer(server)
  mount()
  const view = await queriesView("4 queries")

  server.queries = [entry(1, "restarted.test", "A", "forwarded")]
  server.health = { started: "2026-12-09T11:00:00.000Z" }
  await revisit()
  await vi.waitFor(() => expect(names()).toEqual(["restarted.test"]))
  expect(seen.filter((r) => r.path.startsWith("/queries")).at(-1)!.path).toBe("/queries")
  expect(view).toBeTruthy()
})

test("an agent can add a record from the query log", async () => {
  const server: FakeServer = { queries: structuredClone(queries), records: [] }
  fakeServer(server)
  mount()
  await queriesView("4 queries")
  const agent = createAgent()

  const opened = await agent.act({
    steps: [{ ref: "Add record for example.com AAAA", action: "press" }],
  })
  expect(opened.ok, opened.error?.message).toBe(true)
  await dialog("Add record")
  const result = await agent.act({
    steps: [
      { ref: "IPv6 address", action: "setValue", args: ["fd00::7"] },
      { ref: "Save", action: "press" },
    ],
  })
  expect(result.ok, result.error?.message).toBe(true)
  await vi.waitFor(() =>
    expect(server.records).toEqual([
      { id: expect.any(String), name: "example.com", type: "AAAA", ttl: 0, address: "fd00::7" },
    ]),
  )
})

test("an agent can pause the log and filter by type", async () => {
  fakeServer({ queries: structuredClone(queries) })
  mount()
  const view = await queriesView("4 queries")
  const agent = createAgent()

  const result = await agent.act({
    steps: [
      { ref: "Pause", action: "toggle" },
      { ref: "Type", action: "setValue", args: ["AAAA"] },
    ],
  })
  expect(result.ok, result.error?.message).toBe(true)
  await view.findByText("1 of 4 queries, paused")
  expect(names()).toEqual(["example.com"])
})
