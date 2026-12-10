import { screen } from "@testing-library/dom"
import { settle } from "@ui-sdk/core/testing"
import { createAgent } from "@ui-sdk/web/agent"
import { afterEach, expect, test, vi } from "vitest"

import { mountApp } from "./app.ts"
import { fakeServer } from "./test/server.ts"

let unmount: (() => void) | undefined

afterEach(() => {
  unmount?.()
  unmount = undefined
  history.replaceState(null, "", location.pathname)
  vi.unstubAllGlobals()
})

function mount() {
  const root = document.createElement("div")
  document.body.append(root)
  unmount = mountApp(root)
}

const agent = createAgent()

function namedComponents() {
  const components = agent
    .snapshot()
    .filter((entry) => !entry.offPage && entry.component !== "more" && entry.component !== "closed")
  for (const entry of components) {
    expect(entry.label, `${entry.component} ${entry.ref} has no name`).toBeTruthy()
  }
  return components
}

test("an agent can enter the API key and continue", async () => {
  fakeServer({ key: "s3cret" })
  mount()
  await screen.findByRole("form", { name: "API key required" })
  await settle()

  const labels = namedComponents().map((entry) => entry.label)
  for (const label of ["API key", "Continue"]) {
    expect(labels, `${label} is missing from the snapshot`).toContain(label)
  }
  const typed = await agent.act({
    steps: [{ ref: "API key", action: "setValue", args: ["s3cret"] }],
  })
  expect(typed.ok, typed.error?.message).toBe(true)
  expect(JSON.stringify(agent.snapshot()), "the snapshot leaks the key").not.toContain("s3cret")
  expect(JSON.stringify(typed), "the result leaks the key").not.toContain("s3cret")

  const pressed = await agent.act({ steps: [{ ref: "Continue", action: "press" }] })
  expect(pressed.ok, pressed.error?.message).toBe(true)

  await screen.findByRole("region", { name: "Records and faults" })
  expect(sessionStorage.getItem("microdns.apiKey")).toBe("s3cret")
  expect(namedComponents().map((entry) => entry.label)).toContain("Forget API key")
})

test("an agent can move between the views", async () => {
  fakeServer({ zones: [{ name: "test", source: "config" }] })
  mount()
  await screen.findByRole("region", { name: "Records and faults" })
  await settle()
  const views = namedComponents().find((entry) => entry.label === "Views")
  expect(views, "the views are missing from the snapshot").toBeTruthy()
  const chosen = await agent.act({ steps: [{ ref: "Views", action: "setValue", args: ["Zones"] }] })
  expect(chosen.ok, chosen.error?.message).toBe(true)

  expect(await screen.findByText("1 zone")).toBeTruthy()
  expect(location.hash).toBe("#/zones")
})
