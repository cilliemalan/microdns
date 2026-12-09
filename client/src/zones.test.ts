import { screen, within } from "@testing-library/dom"
import userEvent from "@testing-library/user-event"
import { settle } from "@ui-sdk/core/testing"
import { createAgent } from "@ui-sdk/web/agent"
import { afterEach, describe, expect, test, vi } from "vitest"

import type { Zone } from "./api.ts"
import { mountApp } from "./app.ts"
import { type FakeServer, fakeServer } from "./test/server.ts"

const zones: Zone[] = [
  { name: "test", source: "config" },
  { name: "lab.example", source: "api" },
  { name: "example.test", source: "api" },
]

let unmount: (() => void) | undefined

afterEach(() => {
  unmount?.()
  unmount = undefined
  history.replaceState(null, "", location.pathname)
  vi.unstubAllGlobals()
})

function mount() {
  history.replaceState(null, "", `${location.pathname}#/zones`)
  const root = document.createElement("div")
  document.body.append(root)
  unmount = mountApp(root)
}

async function zonesView(text: string) {
  const region = within(await screen.findByRole("region", { name: "Zones" }))
  await region.findByText(text)
  await settle()
  return region
}

function rows(): string[][] {
  const table = screen.getByRole("table", { name: "Zones" })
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

test("the table lists zones by name, and config zones cannot be deleted", async () => {
  fakeServer({ zones: structuredClone(zones) })
  const view = await (mount(), zonesView("3 zones"))

  expect(rows()).toEqual([
    ["example.test", "API", "Delete"],
    ["lab.example", "API", "Delete"],
    ["test", "Config", "Set by MICRODNS_ZONES"],
  ])
  expect(view.getByRole("button", { name: "Delete zone example.test" })).toBeTruthy()
  expect(view.queryByRole("button", { name: "Delete zone test" })).toBeNull()
})

test("an empty list says so", async () => {
  fakeServer({})
  const view = await (mount(), zonesView("0 zones"))
  expect(view.getByText("There are no zones. Use Add zone to create one.")).toBeTruthy()
  expect(view.queryByRole("table")).toBeNull()
})

test("Add zone sends the name and shows the new zone", async () => {
  const server: FakeServer = { zones: structuredClone(zones) }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  const view = await (mount(), zonesView("3 zones"))
  expect(screen.queryByRole("textbox", { name: "Zone name" })).toBeNull()

  await user.click(view.getByRole("button", { name: "Add zone" }))
  const add = await dialog("Add zone")
  await user.type(add.getByRole("textbox", { name: "Zone name" }), " home.arpa ")
  await user.click(add.getByRole("button", { name: "Save" }))

  await view.findByText("4 zones")
  expect(screen.queryByRole("dialog")).toBeNull()
  expect(seen.find((request) => request.method === "PUT")?.path).toBe("/zones/home.arpa")
  expect(rows().map((row) => row[0])).toEqual(["example.test", "home.arpa", "lab.example", "test"])
})

test("an invalid name shows the server's error in the dialog", async () => {
  fakeServer({ zones: [] })
  const user = userEvent.setup()
  const view = await (mount(), zonesView("0 zones"))

  await user.click(view.getByRole("button", { name: "Add zone" }))
  const add = await dialog("Add zone")
  await user.click(add.getByRole("button", { name: "Save" }))
  expect((await add.findByRole("alert")).textContent).toBe("Enter a zone name.")

  await user.type(add.getByRole("textbox", { name: "Zone name" }), "bad..name")
  expect(add.getByRole("alert").textContent).toBe("")
  await user.click(add.getByRole("button", { name: "Save" }))
  expect((await add.findByRole("alert")).textContent).toBe("invalid zone name")
  expect(screen.getByRole("dialog")).toBeTruthy()

  await user.click(add.getByRole("button", { name: "Cancel" }))
  expect(screen.queryByRole("dialog")).toBeNull()
  expect(view.getByText("0 zones")).toBeTruthy()
})

test("Delete on an API zone asks first", async () => {
  const server: FakeServer = { zones: structuredClone(zones) }
  const seen = fakeServer(server)
  const user = userEvent.setup()
  const view = await (mount(), zonesView("3 zones"))

  await user.click(view.getByRole("button", { name: "Delete zone lab.example" }))
  let ask = await confirmation("Delete this zone?")
  expect(ask.getByText(/lab\.example will be deleted/)).toBeTruthy()
  await user.click(ask.getByRole("button", { name: "Cancel" }))
  expect(seen.some((request) => request.method === "DELETE")).toBe(false)

  await user.click(view.getByRole("button", { name: "Delete zone lab.example" }))
  ask = await confirmation("Delete this zone?")
  await user.click(ask.getByRole("button", { name: "Yes, delete" }))

  await view.findByText("2 zones")
  expect(screen.queryByRole("alertdialog")).toBeNull()
  expect(seen.find((request) => request.method === "DELETE")?.path).toBe("/zones/lab.example")
  expect(rows().map((row) => row[0])).toEqual(["example.test", "test"])
})

test("a failed load shows an error, and Try again recovers", async () => {
  const server: FakeServer = { zones: structuredClone(zones), fail: ["/zones"] }
  fakeServer(server)
  const user = userEvent.setup()
  mount()
  const region = within(await screen.findByRole("region", { name: "Zones" }))
  expect(await region.findByRole("heading", { name: "Cannot load zones" })).toBeTruthy()

  server.fail = []
  await user.click(region.getByRole("button", { name: "Try again" }))
  expect(await region.findByText("3 zones")).toBeTruthy()
})

describe("an agent", () => {
  let approve = false
  const agent = createAgent({ allow: (step) => !step.confirm || approve })

  afterEach(() => {
    approve = false
  })

  test("can add a zone", async () => {
    const server: FakeServer = { zones: structuredClone(zones) }
    fakeServer(server)
    const view = await (mount(), zonesView("3 zones"))

    const opened = await agent.act({ steps: [{ ref: "Add zone", action: "press" }] })
    expect(opened.ok, opened.error?.message).toBe(true)
    await dialog("Add zone")
    const result = await agent.act({
      steps: [
        { ref: "Zone name", action: "setValue", args: ["corp.test"] },
        { ref: "Save", action: "press" },
      ],
    })
    expect(result.ok, result.error?.message).toBe(true)
    await view.findByText("4 zones")
    expect(server.zones).toContainEqual({ name: "corp.test", source: "api" })
  })

  test("needs a person to delete a zone", async () => {
    const server: FakeServer = { zones: structuredClone(zones) }
    fakeServer(server)
    const view = await (mount(), zonesView("3 zones"))

    const opened = await agent.act({
      steps: [{ ref: "Delete zone example.test", action: "press" }],
    })
    expect(opened.ok, opened.error?.message).toBe(true)
    await confirmation("Delete this zone?")
    const refused = await agent.act({ steps: [{ ref: "Yes, delete", action: "press" }] })
    expect(refused.ok).toBe(false)
    expect(server.zones!.length).toBe(3)

    approve = true
    const result = await agent.act({ steps: [{ ref: "Yes, delete", action: "press" }] })
    expect(result.ok, result.error?.message).toBe(true)
    await view.findByText("2 zones")
    expect(server.zones!.some((zone) => zone.name === "example.test")).toBe(false)
  })
})
