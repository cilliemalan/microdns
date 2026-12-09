import { screen, within } from "@testing-library/dom"
import userEvent from "@testing-library/user-event"
import { settle } from "@ui-sdk/core/testing"
import { createAgent } from "@ui-sdk/web/agent"
import { afterEach, describe, expect, test, vi } from "vitest"

import type { DnsRecord } from "./api.ts"
import { mountApp } from "./app.ts"
import { filterRecords, formatData, readFilters, sortRecords } from "./records.ts"
import { type FakeServer, fakeServer } from "./test/server.ts"

const records: DnsRecord[] = [
  { id: "1", name: "web.test", type: "A", ttl: 0, address: "10.0.0.1", owner: "ci" },
  { id: "2", name: "mail.test", type: "MX", ttl: 60, preference: 10, exchange: "mx.test" },
  {
    id: "3",
    name: "_http._tcp.web.test",
    type: "SRV",
    ttl: 0,
    priority: 10,
    weight: 5,
    port: 8080,
    target: "web.test",
    owner: "deploy",
  },
  { id: "4", name: "web.test", type: "AAAA", ttl: 0, address: "fd00::1", owner: "ci" },
  { id: "5", name: "alias.test", type: "CNAME", ttl: 0, target: "web.test" },
  { id: "6", name: "web.test", type: "TXT", ttl: 0, text: "v=spf1 -all", owner: "ci" },
  { id: "7", name: "1.0.0.10.in-addr.arpa", type: "PTR", ttl: 0, target: "web.test" },
]

describe("helpers", () => {
  test("data is formatted per type", () => {
    expect(records.map(formatData)).toEqual([
      "10.0.0.1",
      "10 mx.test",
      "10 5 8080 web.test",
      "fd00::1",
      "web.test",
      "v=spf1 -all",
      "web.test",
    ])
  })

  test("records sort by name and then type", () => {
    expect(sortRecords(records).map((record) => `${record.name} ${record.type}`)).toEqual([
      "1.0.0.10.in-addr.arpa PTR",
      "_http._tcp.web.test SRV",
      "alias.test CNAME",
      "mail.test MX",
      "web.test A",
      "web.test AAAA",
      "web.test TXT",
    ])
  })

  test("filters match part of the name, the type and the owner", () => {
    const ids = (name: string, type: string | null, owner: string | null) =>
      filterRecords(records, { name, type, owner }).map((record) => record.id)
    expect(ids("WEB", null, null)).toEqual(["1", "3", "4", "6"])
    expect(ids("web", "A", null)).toEqual(["1"])
    expect(ids("", null, "ci")).toEqual(["1", "4", "6"])
    expect(ids("", "SRV", "ci")).toEqual([])
  })

  test("the route's filters are read, and an unknown type is ignored", () => {
    expect(readFilters(new URLSearchParams("name=web&type=aaaa&owner=ci"))).toEqual({
      name: "web",
      type: "AAAA",
      owner: "ci",
    })
    expect(readFilters(new URLSearchParams("type=SOA&owner="))).toEqual({
      name: "",
      type: null,
      owner: null,
    })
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

function mount(hash = "#/records") {
  history.replaceState(null, "", `${location.pathname}${hash}`)
  const root = document.createElement("div")
  document.body.append(root)
  unmount = mountApp(root)
}

async function recordsView() {
  const region = await screen.findByRole("region", { name: "Records" })
  await within(region).findByRole("table")
  await settle()
  return within(region)
}

function rows(): string[][] {
  const table = screen.getByRole("table", { name: "Records" })
  return within(table)
    .getAllByRole("row")
    .slice(1)
    .map((row) => within(row).getAllByRole("cell").map((cell) => cell.textContent ?? ""))
}

async function revisit() {
  await new Promise((resolve) => setTimeout(resolve))
  let hidden = true
  vi.spyOn(document, "hidden", "get").mockImplementation(() => hidden)
  document.dispatchEvent(new Event("visibilitychange"))
  hidden = false
  document.dispatchEvent(new Event("visibilitychange"))
}

test("the table shows every record, sorted and formatted", async () => {
  fakeServer({ records: structuredClone(records) })
  mount()
  const view = await recordsView()

  expect(view.getByText("7 records")).toBeTruthy()
  const headers = within(screen.getByRole("table")).getAllByRole("columnheader")
  expect(headers.map((header) => header.textContent)).toEqual([
    "Name",
    "Type",
    "Data",
    "TTL",
    "Owner",
  ])
  expect(rows()).toEqual([
    ["1.0.0.10.in-addr.arpa", "PTR", "web.test", "0", ""],
    ["_http._tcp.web.test", "SRV", "10 5 8080 web.test", "0", "deploy"],
    ["alias.test", "CNAME", "web.test", "0", ""],
    ["mail.test", "MX", "10 mx.test", "60", ""],
    ["web.test", "A", "10.0.0.1", "0", "ci"],
    ["web.test", "AAAA", "fd00::1", "0", "ci"],
    ["web.test", "TXT", "v=spf1 -all", "0", "ci"],
  ])
})

test("an empty list says so", async () => {
  fakeServer({})
  mount()
  const region = within(await screen.findByRole("region", { name: "Records" }))
  expect(await region.findByText("There are no records.")).toBeTruthy()
  expect(region.getByText("0 records")).toBeTruthy()
  expect(region.queryByRole("table")).toBeNull()
})

test("filters in the route apply when the view opens", async () => {
  fakeServer({ records: structuredClone(records) })
  mount("#/records?name=web&type=A&owner=ci")
  const view = await recordsView()

  expect(view.getByText("1 of 7 records")).toBeTruthy()
  expect(rows()).toEqual([["web.test", "A", "10.0.0.1", "0", "ci"]])
  expect((view.getByRole("searchbox", { name: "Name" }) as HTMLInputElement).value).toBe("web")
  expect(view.getByRole("combobox", { name: "Type" }).textContent).toContain("A")
  expect(view.getByRole("combobox", { name: "Owner" }).textContent).toContain("ci")
})

test("typing a name filters the rows and is kept in the route", async () => {
  fakeServer({ records: structuredClone(records) })
  const user = userEvent.setup()
  mount()
  const view = await recordsView()

  await user.type(view.getByRole("searchbox", { name: "Name" }), "MAIL")
  expect(rows()).toEqual([["mail.test", "MX", "10 mx.test", "60", ""]])
  expect(location.hash).toBe("#/records?name=MAIL")

  await user.clear(view.getByRole("searchbox", { name: "Name" }))
  expect(rows().length).toBe(7)
  expect(location.hash).toBe("#/records")
})

test("no match says the filters hide every record", async () => {
  fakeServer({ records: structuredClone(records) })
  mount("#/records?name=nothing")
  const region = within(await screen.findByRole("region", { name: "Records" }))
  expect(await region.findByText("No records match the filters.")).toBeTruthy()
  expect(region.getByText("0 of 7 records")).toBeTruthy()
})

test("the type and owner selectors filter, and the owners are those in use", async () => {
  fakeServer({ records: structuredClone(records) })
  const user = userEvent.setup()
  mount()
  const view = await recordsView()

  await user.click(view.getByRole("combobox", { name: "Owner" }))
  const owners = await screen.findByRole("listbox", { name: "Owner" })
  expect((await within(owners).findAllByRole("option")).map((option) => option.textContent?.trim())).toEqual([
    "ci",
    "deploy",
  ])
  await user.click(within(owners).getByRole("option", { name: "ci" }))
  expect(rows().map((row) => row[1])).toEqual(["A", "AAAA", "TXT"])
  expect(location.hash).toBe("#/records?owner=ci")

  await user.click(view.getByRole("combobox", { name: "Type" }))
  const types = await screen.findByRole("listbox", { name: "Type" })
  await user.click(await within(types).findByRole("option", { name: "TXT" }))
  expect(rows()).toEqual([["web.test", "TXT", "v=spf1 -all", "0", "ci"]])
  expect(location.hash).toBe("#/records?type=TXT&owner=ci")

  await user.click(view.getByRole("button", { name: "Show every owner" }))
  expect(rows().map((row) => row[0])).toEqual(["web.test"])
  expect(location.hash).toBe("#/records?type=TXT")
})

test("the list is fetched again every 2 seconds", async () => {
  const server: FakeServer = { records: [] }
  const seen = fakeServer(server)
  const timeout = vi.spyOn(globalThis, "setTimeout")
  mount()
  const region = within(await screen.findByRole("region", { name: "Records" }))
  await region.findByText("0 records")
  expect(timeout.mock.calls.some(([, delay]) => delay === 2000)).toBe(true)

  server.records!.push({ id: "1", name: "web.test", type: "A", ttl: 0, address: "10.0.0.1" })
  await revisit()
  expect(await region.findByText("1 record")).toBeTruthy()
  expect(seen.filter((request) => request.path === "/records").length).toBe(2)
})

test("an agent can filter the records", async () => {
  fakeServer({ records: structuredClone(records) })
  mount()
  await recordsView()
  const agent = createAgent()

  const result = await agent.act({
    steps: [
      { ref: "Name", action: "setValue", args: ["web"] },
      { ref: "Type", action: "setValue", args: ["AAAA"] },
    ],
  })
  expect(result.ok, result.error?.message).toBe(true)
  expect(rows()).toEqual([["web.test", "AAAA", "fd00::1", "0", "ci"]])
})
