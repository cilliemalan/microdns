import { screen, within } from "@testing-library/dom"
import userEvent from "@testing-library/user-event"
import { settle } from "@ui-sdk/core/testing"
import { afterEach, expect, test, vi } from "vitest"

import { mountApp } from "./app.ts"
import { type FakeServer, fakeServer } from "./test/server.ts"

let unmount: (() => void) | undefined

afterEach(() => {
  unmount?.()
  unmount = undefined
  history.replaceState(null, "", location.pathname)
  vi.restoreAllMocks()
  vi.unstubAllGlobals()
})

function mount(hash = ""): HTMLElement {
  history.replaceState(null, "", `${location.pathname}${hash}`)
  const root = document.createElement("div")
  document.body.append(root)
  unmount = mountApp(root)
  return root
}

async function keyForm(): Promise<HTMLElement> {
  const form = await screen.findByRole("form", { name: "API key required" })
  await settle()
  return form
}

async function view(title: string) {
  return within(await screen.findByRole("region", { name: title }))
}

function status(term: string): HTMLElement {
  const list = document.querySelector<HTMLElement>("dl.status")!
  return within(list).getByText(term).nextElementSibling as HTMLElement
}

function navigation() {
  return within(screen.getByRole("tablist", { name: "Views" }))
}

// Shows the tab again, which makes every idle poll run at once.
async function revisit() {
  await new Promise((resolve) => setTimeout(resolve))
  let hidden = true
  vi.spyOn(document, "hidden", "get").mockImplementation(() => hidden)
  document.dispatchEvent(new Event("visibilitychange"))
  hidden = false
  document.dispatchEvent(new Event("visibilitychange"))
}

test("the header shows health, upstreams, the cache and the query log", async () => {
  fakeServer({ health: { upstreams: ["1.1.1.1:53", "9.9.9.9:53"] } })
  mount()

  expect(screen.getByRole("heading", { level: 1, name: "microdns" })).toBeTruthy()
  await vi.waitFor(() => expect(status("DNS").textContent).toBe("ok"))
  expect(status("DNS").hasAttribute("data-ok")).toBe(true)
  expect(status("Upstreams").textContent).toBe("1.1.1.1:53, 9.9.9.9:53")
  expect(status("Cache").textContent).toBe("On, 10000 answers")
  expect(status("Query log").textContent).toBe("On, 1000 entries")
  expect(screen.queryByRole("button", { name: "Forget API key" })).toBeNull()
})

test("the header shows a stopped DNS thread, no upstream, and what is off", async () => {
  fakeServer({
    health: { status: "dns stopped", upstreams: [], cache_size: 0, query_log_size: 0 },
  })
  mount()

  await vi.waitFor(() => expect(status("DNS").textContent).toBe("dns stopped"))
  expect(status("DNS").hasAttribute("data-ok")).toBe(false)
  expect(status("Upstreams").textContent).toBe("No upstream")
  expect(status("Cache").textContent).toBe("Off")
  expect(status("Query log").textContent).toBe("Off")
})

test("the records view is the default, and the navigation links every view", async () => {
  fakeServer({
    records: [{ id: "1", name: "web.test", type: "A", ttl: 0, address: "10.0.0.1" }],
  })
  mount()

  expect(await (await view("Records and faults")).findByText("1 record, 0 faults")).toBeTruthy()
  const links = navigation().getAllByRole("tab")
  expect(links.map((link) => [link.textContent, link.getAttribute("href")])).toEqual([
    ["Records", "#/records"],
    ["Cache", "#/cache"],
    ["Query log", "#/queries"],
    ["Zones", "#/zones"],
  ])
  expect(navigation().getByRole("tab", { name: "Records" }).getAttribute("aria-selected")).toBe(
    "true",
  )
})

test("an unknown route shows the records view", async () => {
  fakeServer({})
  mount("#/nowhere")
  expect(await (await view("Records and faults")).findByText("0 records, 0 faults")).toBeTruthy()
})

test("a route opens its view, and following a link changes view", async () => {
  fakeServer({
    zones: [
      { name: "test", source: "config" },
      { name: "example.test", source: "api" },
    ],
  })
  const user = userEvent.setup()
  mount("#/queries")

  expect(await (await view("Query log")).findByText("0 queries")).toBeTruthy()
  await user.click(navigation().getByRole("tab", { name: "Zones" }))

  expect(await (await view("Zones")).findByText("2 zones")).toBeTruthy()
  expect(location.hash).toBe("#/zones")
  expect(navigation().getByRole("tab", { name: "Zones" }).getAttribute("aria-selected")).toBe(
    "true",
  )
  expect(navigation().getByRole("tab", { name: "Query log" }).getAttribute("aria-selected")).toBe(
    "false",
  )
})

test("a disabled cache or query log says which variable turns it on", async () => {
  fakeServer({ health: { cache_size: 0, query_log_size: 0 } })
  mount("#/cache")
  expect(
    await (await view("Cache")).findByText("The cache is disabled. Set MICRODNS_CACHE_SIZE to turn it on."),
  ).toBeTruthy()

  location.hash = "#/queries"
  expect(
    await (await view("Query log")).findByText(
      "The query log is disabled. Set MICRODNS_QUERY_LOG_SIZE to turn it on.",
    ),
  ).toBeTruthy()
})

test("a server with a key asks for it before any view", async () => {
  const seen = fakeServer({ key: "s3cret" })
  mount()

  const form = await keyForm()
  const key = within(form).getByLabelText("API key")
  expect(key.getAttribute("type")).toBe("password")
  expect(document.activeElement).toBe(key)
  expect(within(form).getByRole("button", { name: "Continue" })).toBeTruthy()
  expect(within(form).getByRole("button", { name: "Show API key" })).toBeTruthy()
  expect(key.hasAttribute("aria-invalid")).toBe(false)
  expect(screen.queryByRole("tablist", { name: "Views" })).toBeNull()
  expect(seen.map((request) => request.path)).not.toContain("/records")
})

test("submitting no key shows an error and asks the server nothing", async () => {
  const seen = fakeServer({ key: "s3cret" })
  const user = userEvent.setup()
  mount()

  const form = await keyForm()
  const requests = seen.filter((request) => request.path !== "/healthz").length
  await user.click(within(form).getByRole("button", { name: "Continue" }))

  expect(within(form).getByText("Enter the API key.")).toBeTruthy()
  expect(within(form).getByLabelText("API key").getAttribute("aria-invalid")).toBe("true")
  expect(seen.filter((request) => request.path !== "/healthz").length).toBe(requests)
})

test("a wrong key is refused and not kept; typing clears the error", async () => {
  fakeServer({ key: "s3cret" })
  const user = userEvent.setup()
  mount()

  const form = await keyForm()
  const key = within(form).getByLabelText("API key")
  await user.type(key, "wrong")
  await user.click(within(form).getByRole("button", { name: "Continue" }))

  expect(await within(form).findByText("That key was not accepted.")).toBeTruthy()
  expect(key.getAttribute("aria-invalid")).toBe("true")
  expect(sessionStorage.getItem("microdns.apiKey")).toBeNull()

  await user.type(key, "!")
  expect(within(form).queryByText("That key was not accepted.")).toBeNull()
  expect(key.getAttribute("aria-invalid")).not.toBe("true")
})

test("the right key opens the routed view, and every API call sends it", async () => {
  const seen = fakeServer({ key: "s3cret", zones: [{ name: "test", source: "config" }] })
  const user = userEvent.setup()
  mount("#/zones")

  const form = await keyForm()
  await user.type(within(form).getByLabelText("API key"), "s3cret{Enter}")

  expect(await (await view("Zones")).findByText("1 zone")).toBeTruthy()
  expect(sessionStorage.getItem("microdns.apiKey")).toBe("s3cret")
  expect(screen.getByRole("button", { name: "Forget API key" })).toBeTruthy()
  const api = seen.filter((request) => request.path !== "/healthz")
  expect(api.filter((request) => request.authorization === "Bearer s3cret").length).toBe(2)
  expect(seen.filter((request) => request.path === "/healthz").every((r) => r.authorization === null)).toBe(true)
})

test("a kept key skips the form, and forgetting it brings the form back", async () => {
  sessionStorage.setItem("microdns.apiKey", "s3cret")
  fakeServer({ key: "s3cret" })
  const user = userEvent.setup()
  mount()

  await view("Records and faults")
  await user.click(screen.getByRole("button", { name: "Forget API key" }))

  expect(await screen.findByRole("form", { name: "API key required" })).toBeTruthy()
  expect(sessionStorage.getItem("microdns.apiKey")).toBeNull()
  expect(screen.queryByRole("button", { name: "Forget API key" })).toBeNull()
})

test("a 401 during use returns to the key form", async () => {
  sessionStorage.setItem("microdns.apiKey", "s3cret")
  const server: FakeServer = { key: "s3cret" }
  fakeServer(server)
  mount()

  await view("Records and faults")
  server.key = "changed"
  location.hash = "#/zones"

  expect(await screen.findByRole("form", { name: "API key required" })).toBeTruthy()
  expect(sessionStorage.getItem("microdns.apiKey")).toBeNull()
  expect(screen.queryByRole("tablist", { name: "Views" })).toBeNull()
})

test("a failed request shows an error in its view, and Try again recovers", async () => {
  const server: FakeServer = { fail: ["/records"] }
  fakeServer(server)
  const user = userEvent.setup()
  mount()

  const records = await view("Records and faults")
  const alert = await records.findByRole("alert")
  expect(within(alert).getByRole("heading", { name: "Cannot load records and faults" })).toBeTruthy()
  expect(alert.textContent).toContain("/records: 500 internal error")
  expect(navigation().getByRole("tab", { name: "Zones" })).toBeTruthy()
  await vi.waitFor(() => expect(status("DNS").textContent).toBe("ok"))

  server.fail = []
  await user.click(within(alert).getByRole("button", { name: "Try again" }))
  expect(await records.findByText("0 records, 0 faults")).toBeTruthy()
})

test("a server restart refetches the shown view", async () => {
  const server: FakeServer = { zones: [] }
  const seen = fakeServer(server)
  mount("#/zones")

  const zones = await view("Zones")
  await zones.findByText("0 zones")
  await vi.waitFor(() => expect(status("DNS").textContent).toBe("ok"))
  const fetches = () => seen.filter((request) => request.path === "/zones").length
  const before = fetches()

  await revisit()
  await vi.waitFor(() => expect(seen.filter((r) => r.path === "/healthz").length).toBe(2))
  expect(fetches()).toBe(before)

  server.zones!.push({ name: "test", source: "config" })
  server.health = { started: "2026-12-09T11:00:00.000Z" }
  await revisit()
  expect(await screen.findByText("1 zone")).toBeTruthy()
  expect(fetches()).toBe(before + 1)
})
