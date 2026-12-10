import { expect, test } from "vitest"

import { formatRoute, parseRoute, replaceParams } from "./router.ts"

test("each view has its route", () => {
  for (const view of ["records", "cache", "queries", "zones"] as const) {
    expect(parseRoute(`#/${view}`).view).toBe(view)
  }
})

test("an empty or unknown route is the records view", () => {
  for (const hash of ["", "#", "#/", "#/nope", "#/records/extra"]) {
    expect(parseRoute(hash).view, hash).toBe("records")
  }
})

test("the old faults route shows only the faults in the records view", () => {
  const route = parseRoute("#/faults?owner=ci")
  expect(route.view).toBe("records")
  expect(route.moved).toBe(true)
  expect(formatRoute(route.view, route.params)).toBe("#/records?owner=ci&show=faults")
  expect(parseRoute("#/records").moved).toBeUndefined()
})

test("filters are kept in the route", () => {
  const route = parseRoute("#/records?name=web&type=A")
  expect(route.view).toBe("records")
  expect(route.params.get("name")).toBe("web")
  expect(route.params.get("type")).toBe("A")
  expect(formatRoute("records", route.params)).toBe("#/records?name=web&type=A")
  expect(formatRoute("cache", new URLSearchParams())).toBe("#/cache")
  expect(formatRoute("zones")).toBe("#/zones")
})

test("replacing the filters changes the URL without a hashchange", () => {
  let changes = 0
  const count = () => changes++
  window.addEventListener("hashchange", count)
  replaceParams("queries", new URLSearchParams({ name: "a b" }))
  window.removeEventListener("hashchange", count)

  expect(location.hash).toBe("#/queries?name=a+b")
  expect(parseRoute(location.hash).params.get("name")).toBe("a b")
  expect(changes).toBe(0)
})
