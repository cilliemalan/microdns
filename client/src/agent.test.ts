import { screen } from "@testing-library/dom"
import { settle } from "@ui-sdk/core/testing"
import { createAgent } from "@ui-sdk/web/agent"
import { afterEach, expect, test, vi } from "vitest"

import { mountApp } from "./app.ts"
import { fakeServer } from "./test/server.ts"

afterEach(() => {
  vi.unstubAllGlobals()
})

const agent = createAgent()

function namedComponents() {
  const components = agent
    .snapshot()
    .filter((entry) => !entry.offPage && entry.component !== "more")
  for (const entry of components) {
    expect(entry.label, `${entry.component} ${entry.ref} has no name`).toBeTruthy()
  }
  return components
}

test("an agent can enter the API key and continue", async () => {
  fakeServer({ key: "s3cret" })
  const root = document.createElement("div")
  document.body.append(root)
  mountApp(root)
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

  await screen.findByRole("region", { name: "Overview" })
  expect(sessionStorage.getItem("microdns.apiKey")).toBe("s3cret")
  expect(namedComponents().map((entry) => entry.label)).toContain("Forget API key")
})
