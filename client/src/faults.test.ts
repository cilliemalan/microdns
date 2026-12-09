import { screen, within } from "@testing-library/dom"
import userEvent from "@testing-library/user-event"
import { settle } from "@ui-sdk/core/testing"
import { createAgent } from "@ui-sdk/web/agent"
import { afterEach, describe, expect, test, vi } from "vitest"

import type { Fault } from "./api.ts"
import { mountApp } from "./app.ts"
import { type FakeServer, fakeServer } from "./test/server.ts"

const faults: Fault[] = [
  { id: "1", name: "mail.example.test", action: "drop", owner: "remailer" },
  { id: "2", name: "mail.example.test", type: "MX", action: "servfail" },
  { id: "3", name: "spf.example.test", type: "TXT", action: "servfail", owner: "remailer" },
]

let unmount: (() => void) | undefined

afterEach(() => {
  unmount?.()
  unmount = undefined
  history.replaceState(null, "", location.pathname)
  vi.unstubAllGlobals()
  vi.useRealTimers()
})

function mount() {
  history.replaceState(null, "", `${location.pathname}#/faults`)
  const root = document.createElement("div")
  document.body.append(root)
  unmount = mountApp(root)
}

async function faultsView(text: string) {
  const region = within(await screen.findByRole("region", { name: "Faults" }))
  await region.findByText(text)
  await settle()
  return region
}

function rows(): string[][] {
  const table = screen.getByRole("table", { name: "Faults" })
  return within(table)
    .getAllByRole("row")
    .slice(1)
    .map((row) => within(row).getAllByRole("cell").map((cell) => cell.textContent ?? ""))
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

test("the table lists faults in the server's order", async () => {
  fakeServer({ faults: structuredClone(faults) })
  const view = await (mount(), faultsView("3 faults"))

  expect(rows()).toEqual([
    ["mail.example.test", "Any type", "No reply", "remailer", "Delete"],
    ["mail.example.test", "MX", "SERVFAIL", "", "Delete"],
    ["spf.example.test", "TXT", "SERVFAIL", "remailer", "Delete"],
  ])
  expect(view.getByRole("button", { name: "Delete fault mail.example.test Any type" })).toBeTruthy()
  expect(view.getByRole("button", { name: "Delete fault mail.example.test MX" })).toBeTruthy()
})

test("an empty list says so, and Delete all faults is disabled", async () => {
  fakeServer({})
  const view = await (mount(), faultsView("0 faults"))
  expect(view.getByText("There are no faults. Use Add fault to make a name fail.")).toBeTruthy()
  expect(view.queryByRole("table")).toBeNull()
  expect((view.getByRole("button", { name: "Delete all faults" }) as HTMLButtonElement).disabled).toBe(true)
})

test("Add fault sends the name, type, action and owner", async () => {
  const server: FakeServer = { faults: [] }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  const view = await (mount(), faultsView("0 faults"))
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

  await view.findByText("1 fault")
  expect(screen.queryByRole("dialog")).toBeNull()
  expect(seen.find((request) => request.method === "POST")?.body).toEqual({
    name: "mx.example.test",
    type: "MX",
    action: "drop",
    owner: "remailer",
  })
  expect(rows()).toEqual([["mx.example.test", "MX", "No reply", "remailer", "Delete"]])
})

test("Add fault leaves the type out for any type, and shows errors in the dialog", async () => {
  const seen = fakeServer({ faults: [] })
  const user = userEvent.setup()
  const view = await (mount(), faultsView("0 faults"))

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
  await view.findByText("1 fault")
  expect(seen.filter((request) => request.method === "POST").at(-1)?.body).toEqual({
    name: "spf.example.test",
    action: "servfail",
  })
})

test("Delete on a row asks first", async () => {
  const server: FakeServer = { faults: structuredClone(faults) }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  const view = await (mount(), faultsView("3 faults"))

  await user.click(view.getByRole("button", { name: "Delete fault mail.example.test MX" }))
  let ask = await confirmation("Delete this fault?")
  await user.click(ask.getByRole("button", { name: "Cancel" }))
  expect(seen.some((request) => request.method === "DELETE")).toBe(false)

  await user.click(view.getByRole("button", { name: "Delete fault mail.example.test MX" }))
  ask = await confirmation("Delete this fault?")
  expect(ask.getByText(/mail\.example\.test MX will be answered as usual/)).toBeTruthy()
  await user.click(ask.getByRole("button", { name: "Yes, delete" }))

  await view.findByText("2 faults")
  expect(seen.find((request) => request.method === "DELETE")?.path).toBe("/faults/2")
})

test("Delete all faults states the count", async () => {
  const server: FakeServer = { faults: structuredClone(faults) }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  const view = await (mount(), faultsView("3 faults"))

  await user.click(view.getByRole("button", { name: "Delete all faults" }))
  const ask = await confirmation("Delete all faults?")
  expect(ask.getByText(/All 3 faults will be deleted/)).toBeTruthy()
  await user.click(ask.getByRole("button", { name: "Yes, delete all" }))

  await view.findByText("0 faults")
  expect(seen.find((request) => request.method === "DELETE")?.path).toBe("/faults?all=true")
})

test("the list refreshes while shown", async () => {
  const server: FakeServer = { faults: [] }
  fakeServer(server)
  const view = await (mount(), faultsView("0 faults"))
  server.faults!.push(faults[0])
  expect(await view.findByText("1 fault", {}, { timeout: 4000 })).toBeTruthy()
})

test("a failed load shows an error, and Try again recovers", async () => {
  const server: FakeServer = { faults: structuredClone(faults), fail: ["/faults"] }
  fakeServer(server)
  const user = userEvent.setup()
  mount()
  const region = within(await screen.findByRole("region", { name: "Faults" }))
  expect(await region.findByRole("heading", { name: "Cannot load faults" })).toBeTruthy()

  server.fail = []
  await user.click(region.getByRole("button", { name: "Try again" }))
  expect(await region.findByText("3 faults")).toBeTruthy()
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
    const view = await (mount(), faultsView("0 faults"))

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
    await view.findByText("1 fault")
    expect(server.faults).toEqual([{ id: expect.any(String), name: "mx.example.test", type: "MX", action: "drop" }])
  })

  test("needs a person to delete a fault", async () => {
    const server: FakeServer = { faults: structuredClone(faults) }
    fakeServer(server)
    const view = await (mount(), faultsView("3 faults"))

    const opened = await agent.act({
      steps: [{ ref: "Delete fault spf.example.test TXT", action: "press" }],
    })
    expect(opened.ok, opened.error?.message).toBe(true)
    await confirmation("Delete this fault?")
    const refused = await agent.act({ steps: [{ ref: "Yes, delete", action: "press" }] })
    expect(refused.ok).toBe(false)
    expect(server.faults!.length).toBe(3)

    approve = true
    const result = await agent.act({ steps: [{ ref: "Yes, delete", action: "press" }] })
    expect(result.ok, result.error?.message).toBe(true)
    await view.findByText("2 faults")
  })
})
