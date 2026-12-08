import { screen, within } from "@testing-library/dom"
import userEvent from "@testing-library/user-event"
import { settle } from "@ui-sdk/core/testing"
import { afterEach, expect, test, vi } from "vitest"

import { mountApp } from "./app.ts"
import { fakeServer } from "./test/server.ts"

afterEach(() => {
  vi.unstubAllGlobals()
})

function mount(): HTMLElement {
  const root = document.createElement("div")
  document.body.append(root)
  mountApp(root)
  return root
}

async function keyForm(): Promise<HTMLElement> {
  const form = await screen.findByRole("form", { name: "API key required" })
  await settle()
  return form
}

async function overview() {
  return within(await screen.findByRole("region", { name: "Overview" }))
}

function stat(view: ReturnType<typeof within>, term: string): HTMLElement {
  return view.getByText(term).nextElementSibling as HTMLElement
}

test("without a key, the overview shows health and the zone count", async () => {
  fakeServer({
    zones: [
      { name: "test", source: "config" },
      { name: "example.test", source: "api" },
    ],
  })
  mount()

  expect(screen.getByRole("heading", { level: 1, name: "microdns" })).toBeTruthy()
  const view = await overview()
  expect(stat(view, "DNS").textContent).toBe("ok")
  expect(stat(view, "DNS").hasAttribute("data-ok")).toBe(true)
  expect(stat(view, "Zones").textContent).toBe("2")
  expect(screen.queryByRole("button", { name: "Forget API key" })).toBeNull()
})

test("a stopped DNS thread shows as unhealthy", async () => {
  fakeServer({ health: { status: 503, body: { status: "dns stopped" } } })
  mount()

  const view = await overview()
  expect(stat(view, "DNS").textContent).toBe("dns stopped")
  expect(stat(view, "DNS").hasAttribute("data-ok")).toBe(false)
})

test("a server with a key asks for it", async () => {
  fakeServer({ key: "s3cret" })
  mount()

  const form = await keyForm()
  const key = within(form).getByLabelText("API key")
  expect(key.getAttribute("type")).toBe("password")
  expect(document.activeElement).toBe(key)
  expect(within(form).getByRole("button", { name: "Continue" })).toBeTruthy()
  expect(within(form).getByRole("button", { name: "Show API key" })).toBeTruthy()
  expect(key.hasAttribute("aria-invalid")).toBe(false)
})

test("submitting no key shows an error and asks the server nothing", async () => {
  const seen = fakeServer({ key: "s3cret" })
  const user = userEvent.setup()
  mount()

  const form = await keyForm()
  const requests = seen.length
  await user.click(within(form).getByRole("button", { name: "Continue" }))

  expect(within(form).getByText("Enter the API key.")).toBeTruthy()
  expect(within(form).getByLabelText("API key").getAttribute("aria-invalid")).toBe("true")
  expect(seen.length).toBe(requests)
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

test("the right key opens the overview, and every API call sends it", async () => {
  const seen = fakeServer({ key: "s3cret", zones: [{ name: "test", source: "config" }] })
  const user = userEvent.setup()
  mount()

  const form = await keyForm()
  await user.type(within(form).getByLabelText("API key"), "s3cret{Enter}")

  const view = await overview()
  expect(stat(view, "Zones").textContent).toBe("1")
  expect(sessionStorage.getItem("microdns.apiKey")).toBe("s3cret")
  const authorized = seen.filter((request) => request.authorization === "Bearer s3cret")
  expect(authorized.map((request) => request.path)).toContain("/zones")
  expect(seen.filter((request) => request.path === "/healthz").every((r) => r.authorization === null)).toBe(true)
})

test("a kept key skips the form, and forgetting it brings the form back", async () => {
  sessionStorage.setItem("microdns.apiKey", "s3cret")
  fakeServer({ key: "s3cret" })
  const user = userEvent.setup()
  mount()

  const view = await overview()
  await user.click(view.getByRole("button", { name: "Forget API key" }))

  expect(await screen.findByRole("form", { name: "API key required" })).toBeTruthy()
  expect(sessionStorage.getItem("microdns.apiKey")).toBeNull()
})

test("an API failure shows the error, and Try again recovers", async () => {
  const server = { failZones: true }
  fakeServer(server)
  const user = userEvent.setup()
  mount()

  const alert = await screen.findByRole("alert")
  expect(within(alert).getByRole("heading", { name: "Cannot reach the API" })).toBeTruthy()
  expect(alert.textContent).toContain("/zones: 500")

  server.failZones = false
  await user.click(within(alert).getByRole("button", { name: "Try again" }))
  expect(await overview()).toBeTruthy()
})
