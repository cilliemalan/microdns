import { afterEach, beforeEach, expect, test, vi } from "vitest"

import { poll } from "./poll.ts"

let hidden = false

beforeEach(() => {
  hidden = false
  vi.spyOn(document, "hidden", "get").mockImplementation(() => hidden)
  vi.useFakeTimers()
})

afterEach(() => {
  vi.useRealTimers()
  vi.restoreAllMocks()
})

function setHidden(value: boolean) {
  hidden = value
  document.dispatchEvent(new Event("visibilitychange"))
}

test("runs at once and then every interval", async () => {
  const task = vi.fn()
  const stop = poll(task, 1000)
  await vi.advanceTimersByTimeAsync(0)
  expect(task).toHaveBeenCalledTimes(1)
  await vi.advanceTimersByTimeAsync(999)
  expect(task).toHaveBeenCalledTimes(1)
  await vi.advanceTimersByTimeAsync(1)
  expect(task).toHaveBeenCalledTimes(2)
  await vi.advanceTimersByTimeAsync(3000)
  expect(task).toHaveBeenCalledTimes(5)
  stop()
  await vi.advanceTimersByTimeAsync(5000)
  expect(task).toHaveBeenCalledTimes(5)
})

test("waits for a slow run before timing the next", async () => {
  const task = vi.fn(() => new Promise((resolve) => setTimeout(resolve, 500)))
  const stop = poll(task, 1000)
  await vi.advanceTimersByTimeAsync(1499)
  expect(task).toHaveBeenCalledTimes(1)
  await vi.advanceTimersByTimeAsync(1)
  expect(task).toHaveBeenCalledTimes(2)
  stop()
})

test("a failing run does not stop polling", async () => {
  const task = vi.fn().mockRejectedValueOnce(new Error("down"))
  const stop = poll(task, 1000)
  await vi.advanceTimersByTimeAsync(1000)
  expect(task).toHaveBeenCalledTimes(2)
  stop()
})

test("pauses while the tab is hidden and runs at once when it is shown", async () => {
  const task = vi.fn()
  const stop = poll(task, 1000)
  await vi.advanceTimersByTimeAsync(0)
  setHidden(true)
  await vi.advanceTimersByTimeAsync(10000)
  expect(task).toHaveBeenCalledTimes(1)

  setHidden(false)
  await vi.advanceTimersByTimeAsync(0)
  expect(task).toHaveBeenCalledTimes(2)
  await vi.advanceTimersByTimeAsync(1000)
  expect(task).toHaveBeenCalledTimes(3)
  stop()
})

test("does not start while the tab is hidden", async () => {
  hidden = true
  const task = vi.fn()
  const stop = poll(task, 1000)
  await vi.advanceTimersByTimeAsync(5000)
  expect(task).not.toHaveBeenCalled()
  setHidden(false)
  await vi.advanceTimersByTimeAsync(0)
  expect(task).toHaveBeenCalledTimes(1)
  stop()
})

test("stopping removes the visibility listener", async () => {
  const task = vi.fn()
  poll(task, 1000)()
  await vi.advanceTimersByTimeAsync(0)
  setHidden(true)
  setHidden(false)
  await vi.advanceTimersByTimeAsync(5000)
  expect(task).toHaveBeenCalledTimes(1)
})
