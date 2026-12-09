import "@ui-sdk/web/button"

import { getCache, getQueries, getRecords, getZones, HttpError, Unauthorized } from "./api.ts"
import type { ViewName } from "./router.ts"

export interface ViewContext {
  params: URLSearchParams
  // A request was refused for want of a valid API key.
  unauthorized: () => void
}

// Shows a view in `main`; the returned function stops it before another replaces it.
export type View = (main: HTMLElement, context: ViewContext) => () => void

interface ListView {
  title: string
  load: () => Promise<unknown[]>
  count: (n: number) => string
  // Shown for a 404: the feature is turned off.
  disabled?: string
}

function listView({ title, load, count, disabled }: ListView): View {
  return (main, context) => {
    main.innerHTML = `
      <section class="panel" aria-labelledby="view-title">
        <h2 id="view-title"></h2>
        <div class="view-body"></div>
      </section>
    `
    main.querySelector("h2")!.textContent = title
    const body = main.querySelector<HTMLElement>(".view-body")!
    let stopped = false

    const show = async () => {
      body.innerHTML = `<p class="muted">Loading…</p>`
      try {
        const items = await load()
        if (!stopped) {
          body.innerHTML = `<p></p>`
          body.querySelector("p")!.textContent = count(items.length)
        }
      } catch (error) {
        if (stopped) {
          return
        }
        if (error instanceof Unauthorized) {
          context.unauthorized()
        } else if (disabled && error instanceof HttpError && error.status === 404) {
          body.innerHTML = `<p class="muted"></p>`
          body.querySelector("p")!.textContent = disabled
        } else {
          showError(body, `Cannot load ${title.toLowerCase()}`, error, show)
        }
      }
    }
    void show()
    return () => {
      stopped = true
    }
  }
}

export function showError(
  container: HTMLElement,
  heading: string,
  error: unknown,
  retry: () => void,
): void {
  container.innerHTML = `
    <div class="error" role="alert">
      <h3></h3>
      <p class="muted" data-message></p>
      <ui-button><button type="button">Try again</button></ui-button>
    </div>
  `
  container.querySelector("h3")!.textContent = heading
  container.querySelector<HTMLElement>("[data-message]")!.textContent =
    error instanceof Error ? error.message : String(error)
  container.querySelector("button")!.addEventListener("click", () => retry())
}

const plural = (n: number, one: string, many: string) => `${n} ${n === 1 ? one : many}`

export const viewTitles: Record<ViewName, string> = {
  records: "Records",
  cache: "Cache",
  queries: "Query log",
  zones: "Zones",
}

export const viewsByName: Record<ViewName, View> = {
  records: listView({
    title: viewTitles.records,
    load: getRecords,
    count: (n) => plural(n, "record", "records"),
  }),
  cache: listView({
    title: viewTitles.cache,
    load: getCache,
    count: (n) => plural(n, "cached answer", "cached answers"),
    disabled: "The cache is disabled. Set MICRODNS_CACHE_SIZE to turn it on.",
  }),
  queries: listView({
    title: viewTitles.queries,
    load: () => getQueries(),
    count: (n) => plural(n, "query", "queries"),
    disabled: "The query log is disabled. Set MICRODNS_QUERY_LOG_SIZE to turn it on.",
  }),
  zones: listView({
    title: viewTitles.zones,
    load: getZones,
    count: (n) => plural(n, "zone", "zones"),
  }),
}
