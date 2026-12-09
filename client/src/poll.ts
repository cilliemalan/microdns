// Runs `task` now and then `interval` ms after each run ends, while the tab is
// shown. Showing the tab again runs it at once. Returns a function that stops it.
export function poll(task: () => unknown, interval: number): () => void {
  let stopped = false
  let running = false
  let timer: ReturnType<typeof setTimeout> | undefined

  const run = async () => {
    clearTimeout(timer)
    timer = undefined
    if (stopped || running || document.hidden) {
      return
    }
    running = true
    try {
      await task()
    } catch {
      // The task reports its own failures; polling carries on.
    } finally {
      running = false
    }
    if (!stopped && !document.hidden) {
      timer = setTimeout(run, interval)
    }
  }

  const visibility = () => {
    if (document.hidden) {
      clearTimeout(timer)
      timer = undefined
    } else if (timer === undefined) {
      void run()
    }
  }

  document.addEventListener("visibilitychange", visibility)
  void run()
  return () => {
    stopped = true
    clearTimeout(timer)
    document.removeEventListener("visibilitychange", visibility)
  }
}
