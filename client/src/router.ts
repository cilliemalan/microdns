export const views = ["records", "cache", "queries", "zones"] as const
export type ViewName = (typeof views)[number]

export interface Route {
  view: ViewName
  params: URLSearchParams
  // The hash named an old route, which the page should replace with this one.
  moved?: boolean
}

// `#/records?name=web&type=A`; an empty or unknown route is the records view.
export function parseRoute(hash: string): Route {
  const path = hash.replace(/^#\/?/, "")
  const query = path.indexOf("?")
  const name = query === -1 ? path : path.slice(0, query)
  const params = new URLSearchParams(query === -1 ? "" : path.slice(query + 1))
  // Faults are listed with the records now; an old link shows only the faults there.
  if (name === "faults") {
    params.set("show", "faults")
    return { view: "records", params, moved: true }
  }
  const view = (views as readonly string[]).includes(name) ? (name as ViewName) : "records"
  return { view, params }
}

export function formatRoute(view: ViewName, params?: URLSearchParams): string {
  const query = params?.toString()
  return query ? `#/${view}?${query}` : `#/${view}`
}

// Rewrites the route's filters without a hashchange, so the view keeps its state.
export function replaceParams(view: ViewName, params: URLSearchParams): void {
  history.replaceState(history.state, "", formatRoute(view, params))
}
