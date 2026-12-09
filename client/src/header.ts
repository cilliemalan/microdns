import "@ui-sdk/web/button"

import { apiKey, getHealth, type Health } from "./api.ts"
import { poll } from "./poll.ts"

export interface HeaderOptions {
  // `started` in /healthz changed: the server restarted.
  onRestart: () => void
  onForget: () => void
}

export interface Header {
  // Shows or hides "Forget API key" after the stored key changed.
  sync: () => void
  stop: () => void
}

export function mountHeader(header: HTMLElement, options: HeaderOptions): Header {
  header.innerHTML = `
    <h1>microdns</h1>
    <dl class="status" aria-label="Server status">
      <div><dt>DNS</dt><dd data-health>…</dd></div>
      <div><dt>Upstreams</dt><dd data-upstreams>…</dd></div>
      <div><dt>Cache</dt><dd data-cache>…</dd></div>
      <div><dt>Query log</dt><dd data-query-log>…</dd></div>
    </dl>
    <ui-button hidden data-forget><button type="button">Forget API key</button></ui-button>
  `
  const field = (name: string) => header.querySelector<HTMLElement>(`[data-${name}]`)!
  const forget = field("forget")
  forget.querySelector("button")!.addEventListener("click", options.onForget)

  let started: string | undefined
  const show = (health: Health) => {
    field("health").textContent = health.status
    field("health").toggleAttribute("data-ok", health.status === "ok")
    field("upstreams").textContent =
      health.upstreams.length > 0 ? health.upstreams.join(", ") : "No upstream"
    field("cache").textContent =
      health.cache_size > 0 ? `On, ${health.cache_size} answers` : "Off"
    field("query-log").textContent =
      health.query_log_size > 0 ? `On, ${health.query_log_size} entries` : "Off"
  }
  const refresh = async () => {
    let health: Health
    try {
      health = await getHealth()
    } catch {
      field("health").textContent = "unreachable"
      field("health").removeAttribute("data-ok")
      return
    }
    show(health)
    const restarted = started !== undefined && health.started !== started
    started = health.started
    if (restarted) {
      options.onRestart()
    }
  }

  const sync = () => {
    forget.hidden = apiKey() === null
  }
  sync()
  return { sync, stop: poll(refresh, 5000) }
}
