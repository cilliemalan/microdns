import { cacheView } from "./cache.ts"
import { faultsView } from "./faults.ts"
import { queriesView } from "./queries.ts"
import { recordsView } from "./records.ts"
import type { ViewName } from "./router.ts"
import { zonesView } from "./zones.ts"

export interface ViewContext {
  params: URLSearchParams
  // A request was refused for want of a valid API key.
  unauthorized: () => void
}

// Shows a view in `main`; the returned function stops it before another replaces it.
export type View = (main: HTMLElement, context: ViewContext) => () => void

export const viewTitles: Record<ViewName, string> = {
  records: "Records",
  cache: "Cache",
  queries: "Query log",
  zones: "Zones",
  faults: "Faults",
}

export const viewsByName: Record<ViewName, View> = {
  records: recordsView,
  cache: cacheView,
  queries: queriesView,
  zones: zonesView,
  faults: faultsView,
}
