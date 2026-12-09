export const views = ["records", "cache", "queries", "zones", "faults"] as const
export type ViewName = (typeof views)[number]

export interface Route {
  view: ViewName
  params: URLSearchParams
}

// `#/records?name=web&type=A`; an empty or unknown route is the records view.
export function parseRoute(hash: string): Route {
  const path = hash.replace(/^#\/?/, "")
  const query = path.indexOf("?")
  const name = query === -1 ? path : path.slice(0, query)
  const params = new URLSearchParams(query === -1 ? "" : path.slice(query + 1))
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
