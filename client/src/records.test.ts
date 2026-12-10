import { screen, waitFor, within } from "@testing-library/dom"
import userEvent from "@testing-library/user-event"
import { settle } from "@ui-sdk/core/testing"
import { createAgent } from "@ui-sdk/web/agent"
import { afterEach, describe, expect, test, vi } from "vitest"

import type { DnsRecord, Fault } from "./api.ts"
import { mountApp } from "./app.ts"
import { blockingFault, filterFaults, filterRecords, formatData, readFilters, sortRecords, sortRows } from "./records.ts"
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

  test("TLSA data is formatted like dig", () => {
    expect(
      formatData({ type: "TLSA", usage: 3, selector: 1, matching_type: 1, data: "deadbeef" }),
    ).toBe("3 1 1 deadbeef")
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
      filterRecords(records, { name, type, owner, show: "all" }).map((record) => record.id)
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
      show: "all",
    })
    expect(readFilters(new URLSearchParams("type=BOGUS&owner=&show=nothing"))).toEqual({
      name: "",
      type: null,
      owner: null,
      show: "all",
    })
    expect(readFilters(new URLSearchParams("type=soa&show=faults"))).toEqual({
      name: "",
      type: "SOA",
      owner: null,
      show: "faults",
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
  const region = await screen.findByRole("region", { name: "Records and faults" })
  await within(region).findByRole("table")
  await settle()
  return within(region)
}

function rows(): string[][] {
  const table = screen.getByRole("table", { name: "Records and faults" })
  return within(table)
    .getAllByRole("row")
    .slice(1)
    .map((row) =>
      within(row)
        .getAllByRole("cell")
        .slice(0, 5)
        .map((cell) => cell.textContent ?? ""),
    )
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

  expect(view.getByText("7 records, 0 faults")).toBeTruthy()
  const headers = within(screen.getByRole("table")).getAllByRole("columnheader")
  expect(headers.map((header) => header.textContent)).toEqual([
    "Name",
    "Type",
    "Data",
    "TTL",
    "Owner",
    "Actions",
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
  const region = within(await screen.findByRole("region", { name: "Records and faults" }))
  expect(await region.findByText("There are no records or faults. Use Add record or Add fault to create one.")).toBeTruthy()
  expect(region.getByText("0 records, 0 faults")).toBeTruthy()
  expect(region.queryByRole("table")).toBeNull()
})

test("filters in the route apply when the view opens", async () => {
  fakeServer({ records: structuredClone(records) })
  mount("#/records?name=web&type=A&owner=ci")
  const view = await recordsView()

  expect(view.getByText("1 of 7 records, 0 faults")).toBeTruthy()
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
  const region = within(await screen.findByRole("region", { name: "Records and faults" }))
  expect(await region.findByText("Nothing matches the filters.")).toBeTruthy()
  expect(region.getByText("0 of 7 records, 0 faults")).toBeTruthy()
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
  const region = within(await screen.findByRole("region", { name: "Records and faults" }))
  await region.findByText("0 records, 0 faults")
  expect(timeout.mock.calls.some(([, delay]) => delay === 2000)).toBe(true)

  server.records!.push({ id: "1", name: "web.test", type: "A", ttl: 0, address: "10.0.0.1" })
  await revisit()
  expect(await region.findByText("1 record, 0 faults")).toBeTruthy()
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

const field = (view: ReturnType<typeof within>, name: string) =>
  view.getByRole("textbox", { name }) as HTMLInputElement

test("Add opens a dialog whose fields follow the type, and adds the record", async () => {
  const server: FakeServer = { records: [] }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  mount()
  const region = within(await screen.findByRole("region", { name: "Records and faults" }))
  await region.findByText("0 records, 0 faults")
  await settle()

  await user.click(region.getByRole("button", { name: "Add record" }))
  const add = await dialog("Add record")
  expect(add.getByRole("combobox", { name: "Record type" }).textContent).toContain("A")
  expect(add.getByRole("textbox", { name: "IPv4 address" })).toBeTruthy()
  expect(field(add, "TTL (seconds)").value).toBe("0")

  await user.click(add.getByRole("combobox", { name: "Record type" }))
  await user.click(await screen.findByRole("option", { name: "MX" }))
  await settle()
  expect(add.queryByRole("textbox", { name: "IPv4 address" })).toBeNull()
  await user.type(field(add, "Record name"), "example.test")
  await user.type(field(add, "Preference"), "10")
  await user.type(field(add, "Mail exchange"), "mail.example.test")
  await user.clear(field(add, "TTL (seconds)"))
  await user.type(field(add, "TTL (seconds)"), "300")
  await user.type(field(add, "Owner (optional)"), "ci")
  await user.click(add.getByRole("button", { name: "Save" }))

  await region.findByText("1 record, 0 faults")
  expect(screen.queryByRole("dialog")).toBeNull()
  expect(seen.find((request) => request.method === "POST")?.body).toEqual({
    name: "example.test",
    type: "MX",
    preference: 10,
    exchange: "mail.example.test",
    ttl: 300,
    owner: "ci",
  })
  expect(rows()).toEqual([["example.test", "MX", "10 mail.example.test", "300", "ci"]])
})

test("a TLSA record is added through its own fields and edited with them filled in", async () => {
  const server: FakeServer = { records: [] }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  mount()
  const region = within(await screen.findByRole("region", { name: "Records and faults" }))
  await region.findByText("0 records, 0 faults")
  await settle()

  await user.click(region.getByRole("button", { name: "Add record" }))
  const add = await dialog("Add record")
  await user.click(add.getByRole("combobox", { name: "Record type" }))
  await user.click(await screen.findByRole("option", { name: "TLSA" }))
  await settle()
  await user.type(field(add, "Record name"), "_25._tcp.mx.example.test")
  await user.type(field(add, "Usage"), "3")
  await user.type(field(add, "Selector"), "1")
  await user.type(field(add, "Matching type"), "1")
  await user.type(field(add, "Association data"), "ABCDEF01")
  await user.click(add.getByRole("button", { name: "Save" }))

  await region.findByText("1 record, 0 faults")
  expect(seen.find((request) => request.method === "POST")?.body).toEqual({
    name: "_25._tcp.mx.example.test",
    type: "TLSA",
    usage: 3,
    selector: 1,
    matching_type: 1,
    data: "ABCDEF01",
    ttl: 0,
  })
  expect(rows()).toEqual([["_25._tcp.mx.example.test", "TLSA", "3 1 1 abcdef01", "0", ""]])

  await user.click(region.getByRole("button", { name: /^Edit/ }))
  const editDialog = await dialog("Edit _25._tcp.mx.example.test TLSA")
  expect(field(editDialog, "Usage").value).toBe("3")
  expect(field(editDialog, "Matching type").value).toBe("1")
  expect(field(editDialog, "Association data").value).toBe("abcdef01")
})

test("a server error stays in the dialog with the input", async () => {
  fakeServer({ records: [] })
  const user = userEvent.setup()
  mount()
  const region = within(await screen.findByRole("region", { name: "Records and faults" }))
  await region.findByText("0 records, 0 faults")
  await settle()

  await user.click(region.getByRole("button", { name: "Add record" }))
  const add = await dialog("Add record")
  await user.type(field(add, "Record name"), "web.test")
  await user.type(field(add, "IPv4 address"), "10.0.0.256")
  await user.click(add.getByRole("button", { name: "Save" }))

  expect((await add.findByRole("alert")).textContent).toBe("invalid IPv4 address")
  expect(field(add, "Record name").value).toBe("web.test")
  expect(field(add, "IPv4 address").value).toBe("10.0.0.256")

  await user.clear(field(add, "IPv4 address"))
  await user.type(field(add, "IPv4 address"), "10.0.0.1")
  expect(add.getByRole("alert").textContent).toBe("")
  await user.click(add.getByRole("button", { name: "Save" }))
  await region.findByText("1 record, 0 faults")
  expect(screen.queryByRole("dialog")).toBeNull()
})

test("Edit keeps the name and type, and replaces the record in place", async () => {
  const server: FakeServer = { records: structuredClone(records) }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  mount()
  const view = await recordsView()

  await user.click(view.getByRole("button", { name: "Edit web.test A 10.0.0.1" }))
  const edit = await dialog("Edit web.test A")
  expect(field(edit, "Record name").value).toBe("web.test")
  expect(field(edit, "Record name").readOnly).toBe(true)
  expect(edit.getByRole("combobox", { name: "Record type" }).getAttribute("aria-readonly")).toBe(
    "true",
  )
  expect(field(edit, "IPv4 address").value).toBe("10.0.0.1")
  expect(field(edit, "Owner (optional)").value).toBe("ci")

  await user.clear(field(edit, "IPv4 address"))
  await user.type(field(edit, "IPv4 address"), "10.0.0.2")
  await user.clear(field(edit, "Owner (optional)"))
  await user.click(edit.getByRole("button", { name: "Save" }))

  await view.findByText("10.0.0.2")
  expect(screen.queryByRole("dialog")).toBeNull()
  const put = seen.find((request) => request.method === "PUT")
  expect(put?.path).toBe("/records/1")
  expect(put?.body).toEqual({ name: "web.test", type: "A", address: "10.0.0.2", ttl: 0 })
  expect(server.records!.find((record) => record.id === "1")).toEqual({
    id: "1",
    name: "web.test",
    type: "A",
    ttl: 0,
    address: "10.0.0.2",
  })
})

test("editing a record that has gone says so and offers to close", async () => {
  const server: FakeServer = { records: structuredClone(records) }
  fakeServer(server)
  const user = userEvent.setup()
  mount()
  const view = await recordsView()

  await user.click(view.getByRole("button", { name: "Edit mail.test MX 10 mx.test" }))
  const edit = await dialog("Edit mail.test MX")
  server.records = server.records!.filter((record) => record.id !== "2")
  fakeServer(server)
  await user.click(edit.getByRole("button", { name: "Save" }))

  expect((await edit.findByRole("alert")).textContent).toContain("no longer exists")
  expect(edit.queryByRole("button", { name: "Save" })).toBeNull()
  await user.click(edit.getByRole("button", { name: "Close" }))
  expect(screen.queryByRole("dialog")).toBeNull()
  await view.findByText("6 records, 0 faults")
})

test("a refresh leaves the row being edited alone", async () => {
  const server: FakeServer = { records: structuredClone(records) }
  fakeServer(server)
  const user = userEvent.setup()
  mount()
  const view = await recordsView()

  await user.click(view.getByRole("button", { name: "Edit mail.test MX 10 mx.test" }))
  await dialog("Edit mail.test MX")
  const row = screen.getByRole("button", { name: "Edit mail.test MX 10 mx.test" }).closest("tr")
  server.records = server.records!.filter((record) => record.id !== "2")
  server.records.push({ id: "8", name: "new.test", type: "A", ttl: 0, address: "10.0.0.8" })
  await revisit()
  await view.findByText("new.test")

  expect(screen.getByRole("button", { name: "Edit mail.test MX 10 mx.test" }).closest("tr")).toBe(row)
  expect(rows().map((cells) => cells[0])).toContain("mail.test")

  await user.click(within(screen.getByRole("dialog")).getByRole("button", { name: "Cancel" }))
  await waitFor(() => expect(rows().map((cells) => cells[0])).not.toContain("mail.test"))
})

test("Delete on a row asks first, and a refresh leaves that row alone meanwhile", async () => {
  const server: FakeServer = { records: structuredClone(records) }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  mount()
  const view = await recordsView()

  await user.click(view.getByRole("button", { name: "Delete alias.test CNAME web.test" }))
  let ask = await confirmation("Delete this record?")
  expect(ask.getByText(/alias\.test CNAME web\.test will be deleted/)).toBeTruthy()
  await user.click(ask.getByRole("button", { name: "Cancel" }))
  expect(seen.some((request) => request.method === "DELETE")).toBe(false)

  await user.click(view.getByRole("button", { name: "Delete alias.test CNAME web.test" }))
  ask = await confirmation("Delete this record?")
  server.records![0] = { ...server.records![0], address: "10.0.0.9" } as DnsRecord
  await revisit()
  await view.findByText("10.0.0.9")
  expect(rows().map((cells) => cells[0])).toContain("alias.test")

  await user.click(ask.getByRole("button", { name: "Yes, delete" }))
  await view.findByText("6 records, 0 faults")
  expect(screen.queryByRole("alertdialog")).toBeNull()
  expect(seen.filter((request) => request.method === "DELETE").map((request) => request.path)).toEqual([
    "/records/5",
  ])
  expect(rows().map((cells) => cells[0])).not.toContain("alias.test")
})

test("a failed delete shows the error in the question", async () => {
  fakeServer({ records: structuredClone(records), fail: ["/records/"] })
  const user = userEvent.setup()
  mount()
  const view = await recordsView()

  await user.click(view.getByRole("button", { name: "Delete alias.test CNAME web.test" }))
  const ask = await confirmation("Delete this record?")
  await user.click(ask.getByRole("button", { name: "Yes, delete" }))
  expect((await ask.findByText("internal error")).getAttribute("role")).toBe("alert")
  expect(screen.getByRole("alertdialog")).toBeTruthy()
})

test("Delete owner's records states the count and deletes by owner", async () => {
  const server: FakeServer = { records: structuredClone(records) }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  mount("#/records?owner=ci")
  const view = await recordsView()

  await user.click(view.getByRole("button", { name: "Delete ci's records" }))
  const ask = await confirmation("Delete ci's records?")
  expect(ask.getByText("This deletes 3 records owned by ci.")).toBeTruthy()
  await user.click(ask.getByRole("button", { name: "Yes, delete" }))

  await view.findByText("0 of 4 records, 0 faults")
  expect(seen.find((request) => request.method === "DELETE")?.path).toBe("/records?owner=ci")
  expect(server.records!.some((record) => record.owner === "ci")).toBe(false)
  expect(view.getByRole("button", { name: "Delete ci's records" }).hasAttribute("disabled")).toBe(true)
})

test("Delete all records states the count and deletes everything", async () => {
  const server: FakeServer = { records: structuredClone(records) }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  mount()
  const view = await recordsView()
  expect(view.queryByRole("button", { name: /Delete .*'s records/ })).toBeNull()

  await user.click(view.getByRole("button", { name: "Delete all records" }))
  const ask = await confirmation("Delete all records?")
  expect(ask.getByText("This deletes all 7 records, whoever owns them.")).toBeTruthy()
  await user.click(ask.getByRole("button", { name: "Yes, delete" }))

  expect(await view.findByText("There are no records or faults. Use Add record or Add fault to create one.")).toBeTruthy()
  expect(seen.find((request) => request.method === "DELETE")?.path).toBe("/records?all=true")
  expect(view.getByRole("button", { name: "Delete all records" }).hasAttribute("disabled")).toBe(true)
})

describe("an agent", () => {
  let approve = false
  const agent = createAgent({ allow: (step) => !step.confirm || approve })

  afterEach(() => {
    approve = false
  })

  test("can add a record", async () => {
    const server: FakeServer = { records: [] }
    fakeServer(server)
    mount()
    const region = within(await screen.findByRole("region", { name: "Records and faults" }))
    await region.findByText("0 records, 0 faults")
    await settle()

    const opened = await agent.act({ steps: [{ ref: "Add record", action: "press" }] })
    expect(opened.ok, opened.error?.message).toBe(true)
    await dialog("Add record")
    const result = await agent.act({
      steps: [
        { ref: "Record name", action: "setValue", args: ["api.test"] },
        { ref: "Record type", action: "setValue", args: ["AAAA"] },
        { ref: "IPv6 address", action: "setValue", args: ["fd00::2"] },
        { ref: "Save", action: "press" },
      ],
    })
    expect(result.ok, result.error?.message).toBe(true)
    await region.findByText("1 record, 0 faults")
    expect(server.records).toEqual([
      { id: expect.any(String), name: "api.test", type: "AAAA", ttl: 0, address: "fd00::2" },
    ])
  })

  test("can edit a record", async () => {
    const server: FakeServer = { records: structuredClone(records) }
    fakeServer(server)
    mount()
    const view = await recordsView()

    const opened = await agent.act({
      steps: [{ ref: "Edit web.test TXT", action: "press" }],
    })
    expect(opened.ok, opened.error?.message).toBe(true)
    await dialog("Edit web.test TXT")
    const result = await agent.act({
      steps: [
        { ref: "Text", action: "setValue", args: ["v=spf1 mx -all"] },
        { ref: "TTL (seconds)", action: "setValue", args: [60] },
        { ref: "Save", action: "press" },
      ],
    })
    expect(result.ok, result.error?.message).toBe(true)
    await view.findByText("v=spf1 mx -all")
    expect(server.records!.find((record) => record.id === "6")).toMatchObject({
      text: "v=spf1 mx -all",
      ttl: 60,
      owner: "ci",
    })
  })

  test("needs a person to delete a record", async () => {
    const server: FakeServer = { records: structuredClone(records) }
    fakeServer(server)
    mount()
    const view = await recordsView()

    const opened = await agent.act({
      steps: [{ ref: "Delete mail.test MX", action: "press" }],
    })
    expect(opened.ok, opened.error?.message).toBe(true)
    await confirmation("Delete this record?")
    const refused = await agent.act({ steps: [{ ref: "Yes, delete", action: "press" }] })
    expect(refused.ok).toBe(false)
    expect(server.records!.length).toBe(7)

    approve = true
    const result = await agent.act({ steps: [{ ref: "Yes, delete", action: "press" }] })
    expect(result.ok, result.error?.message).toBe(true)
    await view.findByText("6 records, 0 faults")
    expect(server.records!.some((record) => record.id === "2")).toBe(false)
  })
})

describe("faults in the records view", () => {
  const faults: Fault[] = [
    { id: "f2", name: "mail.test", action: "drop", owner: "remailer" },
    { id: "f3", name: "spf.example.test", type: "TXT", action: "servfail", owner: "remailer" },
    { id: "f1", name: "web.test", type: "A", action: "servfail" },
  ]

  const both = (): FakeServer => ({ records: structuredClone(records), faults: structuredClone(faults) })

  async function mixedView(text: string) {
    const region = within(await screen.findByRole("region", { name: "Records and faults" }))
    await region.findByText(text)
    await settle()
    return region
  }

  test("helpers put faults first at each name, and know which records they block", () => {
    const order = sortRows(records, faults).map((row) =>
      row.kind === "fault" ? `${row.item.name} fault ${row.item.type ?? "any"}` : `${row.item.name} ${row.item.type}`,
    )
    expect(order).toEqual([
      "1.0.0.10.in-addr.arpa PTR",
      "_http._tcp.web.test SRV",
      "alias.test CNAME",
      "mail.test fault any",
      "mail.test MX",
      "spf.example.test fault TXT",
      "web.test fault A",
      "web.test A",
      "web.test AAAA",
      "web.test TXT",
    ])
    expect(records.filter((record) => blockingFault(record, faults)).map((record) => record.id)).toEqual(["1", "2"])
    const ids = (type: string | null, show: "all" | "records" | "faults" = "all") =>
      filterFaults(faults, { name: "", type, owner: null, show }).map((fault) => fault.id)
    expect(ids("A")).toEqual(["f2", "f1"])
    expect(ids("TXT")).toEqual(["f2", "f3"])
    expect(ids(null, "records")).toEqual([])
    expect(filterRecords(records, { name: "", type: null, owner: null, show: "faults" })).toEqual([])
  })

  test("one table shows records and faults, and marks the records a fault blocks", async () => {
    fakeServer(both())
    mount()
    const view = await mixedView("7 records, 3 faults")

    expect(rows()).toEqual([
      ["1.0.0.10.in-addr.arpa", "PTR", "web.test", "0", ""],
      ["_http._tcp.web.test", "SRV", "10 5 8080 web.test", "0", "deploy"],
      ["alias.test", "CNAME", "web.test", "0", ""],
      ["mail.test", "Any type", "Fault: No reply", "", "remailer"],
      ["mail.test", "MX", "10 mx.test (blocked by fault)", "60", ""],
      ["spf.example.test", "TXT", "Fault: SERVFAIL", "", "remailer"],
      ["web.test", "A", "Fault: SERVFAIL", "", ""],
      ["web.test", "A", "10.0.0.1 (blocked by fault)", "0", "ci"],
      ["web.test", "AAAA", "fd00::1", "0", "ci"],
      ["web.test", "TXT", "v=spf1 -all", "0", "ci"],
    ])
    expect(view.getByRole("button", { name: "Edit fault mail.test Any type" })).toBeTruthy()
    expect(view.getByRole("button", { name: "Delete fault web.test A" })).toBeTruthy()
    expect(view.getByRole("button", { name: "Edit web.test A 10.0.0.1" })).toBeTruthy()
  })

  test("a type filter keeps the faults for any type, and Show picks the kind of row", async () => {
    fakeServer(both())
    const user = userEvent.setup()
    mount("#/records?type=A")
    const view = await mixedView("1 of 7 records, 2 of 3 faults")
    expect(rows().map((row) => row.slice(0, 3))).toEqual([
      ["mail.test", "Any type", "Fault: No reply"],
      ["web.test", "A", "Fault: SERVFAIL"],
      ["web.test", "A", "10.0.0.1 (blocked by fault)"],
    ])

    await user.click(view.getByRole("combobox", { name: "Show" }))
    await user.click(await within(await screen.findByRole("listbox", { name: "Show" })).findByRole("option", { name: "Records" }))
    expect(rows().map((row) => row[2])).toEqual(["10.0.0.1 (blocked by fault)"])
    expect(location.hash).toBe("#/records?type=A&show=records")
    expect(view.getByText("1 of 7 records, 0 of 3 faults")).toBeTruthy()
  })

  test("the old faults link shows only the faults", async () => {
    fakeServer(both())
    mount("#/faults")
    await mixedView("0 of 7 records, 3 faults")
    expect(location.hash).toBe("#/records?show=faults")
    expect(rows().map((row) => row[2])).toEqual(["Fault: No reply", "Fault: SERVFAIL", "Fault: SERVFAIL"])
  })

  test("the owners are those of records and faults, and an owner's faults can be deleted", async () => {
    const server = both()
    const seen = fakeServer(server)
    const user = userEvent.setup()
    mount()
    const view = await mixedView("7 records, 3 faults")
    expect(view.queryByRole("button", { name: /Delete .*'s faults/ })).toBeNull()

    await user.click(view.getByRole("combobox", { name: "Owner" }))
    const owners = await screen.findByRole("listbox", { name: "Owner" })
    expect((await within(owners).findAllByRole("option")).map((option) => option.textContent?.trim())).toEqual([
      "ci",
      "deploy",
      "remailer",
    ])
    await user.click(within(owners).getByRole("option", { name: "remailer" }))
    expect(view.getByText("0 of 7 records, 2 of 3 faults")).toBeTruthy()
    expect(view.getByRole("button", { name: "Delete remailer's records" }).hasAttribute("disabled")).toBe(true)

    await user.click(view.getByRole("button", { name: "Delete remailer's faults" }))
    const ask = await confirmation("Delete remailer's faults?")
    expect(ask.getByText("This deletes 2 faults owned by remailer.")).toBeTruthy()
    await user.click(ask.getByRole("button", { name: "Yes, delete" }))

    await view.findByText("0 of 7 records, 0 of 1 fault")
    expect(seen.find((request) => request.method === "DELETE")?.path).toBe("/faults?owner=remailer")
    expect(server.faults!.map((fault) => fault.id)).toEqual(["f1"])
  })

  test("Add fault sends the name, type, action and owner", async () => {
    const server: FakeServer = { faults: [] }
    const seen = fakeServer(server)
    const user = userEvent.setup()
    mount()
    const view = await mixedView("0 records, 0 faults")
    expect(screen.queryByRole("textbox", { name: "Fault name" })).toBeNull()

    await user.click(view.getByRole("button", { name: "Add fault" }))
    const add = await dialog("Add fault")
    expect(add.getByRole("combobox", { name: "Fault type" }).textContent).toContain("Any type")
    expect(add.getByRole("combobox", { name: "Fault action" }).textContent).toContain("SERVFAIL")
    await user.type(add.getByRole("textbox", { name: "Fault name" }), " mx.example.test ")
    await user.click(add.getByRole("combobox", { name: "Fault type" }))
    await user.click(await screen.findByRole("option", { name: "MX" }))
    await user.click(add.getByRole("combobox", { name: "Fault action" }))
    await user.click(await screen.findByRole("option", { name: "No reply" }))
    await user.type(add.getByRole("textbox", { name: "Fault owner (optional)" }), "remailer")
    await user.click(add.getByRole("button", { name: "Save" }))

    await view.findByText("0 records, 1 fault")
    expect(screen.queryByRole("dialog")).toBeNull()
    expect(seen.find((request) => request.method === "POST")?.body).toEqual({
      name: "mx.example.test",
      type: "MX",
      action: "drop",
      owner: "remailer",
    })
    expect(rows()).toEqual([["mx.example.test", "MX", "Fault: No reply", "", "remailer"]])
  })

  test("Add fault leaves the type out for any type, and shows errors in the dialog", async () => {
    const seen = fakeServer({ faults: [] })
    const user = userEvent.setup()
    mount()
    const view = await mixedView("0 records, 0 faults")

    await user.click(view.getByRole("button", { name: "Add fault" }))
    const add = await dialog("Add fault")
    await user.click(add.getByRole("button", { name: "Save" }))
    expect((await add.findByRole("alert")).textContent).toBe("Enter a name.")

    await user.type(add.getByRole("textbox", { name: "Fault name" }), "bad..name")
    await user.click(add.getByRole("button", { name: "Save" }))
    expect((await add.findByRole("alert")).textContent).toBe("invalid name")

    await user.clear(add.getByRole("textbox", { name: "Fault name" }))
    await user.type(add.getByRole("textbox", { name: "Fault name" }), "spf.example.test")
    await user.click(add.getByRole("button", { name: "Save" }))
    await view.findByText("0 records, 1 fault")
    expect(seen.filter((request) => request.method === "POST").at(-1)?.body).toEqual({
      name: "spf.example.test",
      action: "servfail",
    })
  })

  test("Edit fault fills in the fault, refuses another fault's name and type, and replaces it", async () => {
    const server = both()
    const seen = fakeServer(server)
    const user = userEvent.setup()
    mount()
    const view = await mixedView("7 records, 3 faults")

    await user.click(view.getByRole("button", { name: "Edit fault mail.test Any type" }))
    const edit = await dialog("Edit fault mail.test Any type")
    const name = edit.getByRole("textbox", { name: "Fault name" }) as HTMLInputElement
    expect(name.value).toBe("mail.test")
    expect(edit.getByRole("combobox", { name: "Fault type" }).textContent).toContain("Any type")
    expect(edit.getByRole("combobox", { name: "Fault action" }).textContent).toContain("No reply")
    expect((edit.getByRole("textbox", { name: "Fault owner (optional)" }) as HTMLInputElement).value).toBe("remailer")

    await user.clear(name)
    await user.type(name, "web.test")
    await user.click(edit.getByRole("combobox", { name: "Fault type" }))
    await user.click(await screen.findByRole("option", { name: "A" }))
    await user.click(edit.getByRole("button", { name: "Save" }))
    expect((await edit.findByRole("alert")).textContent).toBe("another fault has this name and type")

    await user.clear(name)
    await user.type(name, "other.test")
    await user.click(edit.getByRole("button", { name: "Save" }))
    await view.findByText("Fault: No reply")
    await waitFor(() => expect(screen.queryByRole("dialog")).toBeNull())
    const put = seen.filter((request) => request.method === "PUT")
    expect(put.map((request) => request.path)).toEqual(["/faults/f2", "/faults/f2"])
    expect(put[1].body).toEqual({ name: "other.test", type: "A", action: "drop", owner: "remailer" })
    expect(server.faults!.find((fault) => fault.id === "f2")).toEqual({
      id: "f2",
      name: "other.test",
      type: "A",
      action: "drop",
      owner: "remailer",
    })
    await waitFor(() => expect(rows().map((row) => row[0])).toContain("other.test"))
    expect(rows().find((row) => row[0] === "mail.test")).toEqual(["mail.test", "MX", "10 mx.test", "60", ""])
  })

  test("editing a fault that has gone says so and offers to close", async () => {
    const server = both()
    fakeServer(server)
    const user = userEvent.setup()
    mount()
    const view = await mixedView("7 records, 3 faults")

    await user.click(view.getByRole("button", { name: "Edit fault web.test A" }))
    const edit = await dialog("Edit fault web.test A")
    server.faults = server.faults!.filter((fault) => fault.id !== "f1")
    await user.click(edit.getByRole("button", { name: "Save" }))

    expect((await edit.findByRole("alert")).textContent).toContain("no longer exists")
    expect(edit.queryByRole("button", { name: "Save" })).toBeNull()
    await user.click(edit.getByRole("button", { name: "Close" }))
    expect(screen.queryByRole("dialog")).toBeNull()
    await view.findByText("7 records, 2 faults")
  })

  test("Delete on a fault row asks first", async () => {
    const server = both()
    const seen = fakeServer(server)
    const user = userEvent.setup()
    mount()
    const view = await mixedView("7 records, 3 faults")

    await user.click(view.getByRole("button", { name: "Delete fault web.test A" }))
    let ask = await confirmation("Delete this fault?")
    await user.click(ask.getByRole("button", { name: "Cancel" }))
    expect(seen.some((request) => request.method === "DELETE")).toBe(false)

    await user.click(view.getByRole("button", { name: "Delete fault web.test A" }))
    ask = await confirmation("Delete this fault?")
    expect(ask.getByText(/web\.test A will be answered as usual/)).toBeTruthy()
    await user.click(ask.getByRole("button", { name: "Yes, delete" }))

    await view.findByText("7 records, 2 faults")
    expect(seen.find((request) => request.method === "DELETE")?.path).toBe("/faults/f1")
    expect(rows()).toContainEqual(["web.test", "A", "10.0.0.1", "0", "ci"])
  })

  test("Delete all faults states the count and leaves the records", async () => {
    const server = both()
    const seen = fakeServer(server)
    const user = userEvent.setup()
    mount()
    const view = await mixedView("7 records, 3 faults")

    await user.click(view.getByRole("button", { name: "Delete all faults" }))
    const ask = await confirmation("Delete all faults?")
    expect(ask.getByText(/All 3 faults will be deleted/)).toBeTruthy()
    await user.click(ask.getByRole("button", { name: "Yes, delete all" }))

    await view.findByText("7 records, 0 faults")
    expect(seen.find((request) => request.method === "DELETE")?.path).toBe("/faults?all=true")
    expect(view.getByRole("button", { name: "Delete all faults" }).hasAttribute("disabled")).toBe(true)
    expect(server.records!.length).toBe(7)
  })

  test("a failed fault list shows an error in place of the table, and Try again recovers", async () => {
    const server: FakeServer = { ...both(), fail: ["/faults"] }
    fakeServer(server)
    const user = userEvent.setup()
    mount()
    const region = within(await screen.findByRole("region", { name: "Records and faults" }))
    expect(await region.findByRole("heading", { name: "Cannot load records and faults" })).toBeTruthy()
    expect(region.queryByRole("table")).toBeNull()

    server.fail = []
    await user.click(region.getByRole("button", { name: "Try again" }))
    expect(await region.findByText("7 records, 3 faults")).toBeTruthy()
  })

  describe("an agent", () => {
    let approve = false
    const agent = createAgent({ allow: (step) => !step.confirm || approve })

    afterEach(() => {
      approve = false
    })

    test("can add a fault", async () => {
      const server: FakeServer = { faults: [] }
      fakeServer(server)
      mount()
      const view = await mixedView("0 records, 0 faults")

      const opened = await agent.act({ steps: [{ ref: "Add fault", action: "press" }] })
      expect(opened.ok, opened.error?.message).toBe(true)
      await dialog("Add fault")
      const result = await agent.act({
        steps: [
          { ref: "Fault name", action: "setValue", args: ["mx.example.test"] },
          { ref: "Fault type", action: "setValue", args: ["MX"] },
          { ref: "Fault action", action: "setValue", args: ["drop"] },
          { ref: "Save", action: "press" },
        ],
      })
      expect(result.ok, result.error?.message).toBe(true)
      await view.findByText("0 records, 1 fault")
      expect(server.faults).toEqual([{ id: expect.any(String), name: "mx.example.test", type: "MX", action: "drop" }])
    })

    test("can edit a fault and show only the faults", async () => {
      const server = both()
      fakeServer(server)
      mount()
      await mixedView("7 records, 3 faults")

      const opened = await agent.act({ steps: [{ ref: "Edit fault spf.example.test TXT", action: "press" }] })
      expect(opened.ok, opened.error?.message).toBe(true)
      await dialog("Edit fault spf.example.test TXT")
      const result = await agent.act({
        steps: [
          { ref: "Fault action", action: "setValue", args: ["drop"] },
          { ref: "Save", action: "press" },
        ],
      })
      expect(result.ok, result.error?.message).toBe(true)
      await waitFor(() => expect(server.faults!.find((fault) => fault.id === "f3")?.action).toBe("drop"))
      await waitFor(() => expect(screen.queryByRole("dialog")).toBeNull())

      const shown = await agent.act({ steps: [{ ref: "Show", action: "setValue", args: ["faults"] }] })
      expect(shown.ok, shown.error?.message).toBe(true)
      expect(rows().length).toBe(3)
      expect(location.hash).toBe("#/records?show=faults")
    })

    test("needs a person to delete a fault", async () => {
      const server = both()
      fakeServer(server)
      mount()
      const view = await mixedView("7 records, 3 faults")

      const opened = await agent.act({ steps: [{ ref: "Delete fault spf.example.test TXT", action: "press" }] })
      expect(opened.ok, opened.error?.message).toBe(true)
      await confirmation("Delete this fault?")
      const refused = await agent.act({ steps: [{ ref: "Yes, delete", action: "press" }] })
      expect(refused.ok).toBe(false)
      expect(server.faults!.length).toBe(3)

      approve = true
      const result = await agent.act({ steps: [{ ref: "Yes, delete", action: "press" }] })
      expect(result.ok, result.error?.message).toBe(true)
      await view.findByText("7 records, 2 faults")
    })
  })
})
