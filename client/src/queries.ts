import "@ui-sdk/web/button"
import "@ui-sdk/web/field"
import "@ui-sdk/web/input"
import "@ui-sdk/web/select"
import "@ui-sdk/web/toggle"

import {
  clearQueries,
  getQueries,
  HttpError,
  type QueryEntry,
  type RecordType,
  recordTypes,
  Unauthorized,
} from "./api.ts"
import { createConfirmDialog } from "./confirm.ts"
import { showError } from "./error.ts"
import { poll } from "./poll.ts"
import { createRecordDialog } from "./record-dialog.ts"
import { button, selectFilter } from "./records.ts"
import { replaceParams } from "./router.ts"
import { setItems } from "./select.ts"
import type { View } from "./views.ts"

export const pollInterval = 1000
// After a failed fetch, retries wait twice as long each time, up to this.
export const maxRetryDelay = 30_000
// Entries kept in the page; older ones drop off the end.
export const maxEntries = 1000

export const disabledNote =
  "The query log is disabled. Set MICRODNS_QUERY_LOG_SIZE to turn it on."

export interface QueryFilters {
  name: string
  type: string | null
}

export function readQueryFilters(params: URLSearchParams): QueryFilters {
  return {
    name: params.get("name") ?? "",
    type: params.get("type")?.trim().toUpperCase() || null,
  }
}

function writeFilters(filters: QueryFilters): URLSearchParams {
  const params = new URLSearchParams()
  if (filters.name) {
    params.set("name", filters.name)
  }
  if (filters.type) {
    params.set("type", filters.type)
  }
  return params
}

export function filterQueries(entries: QueryEntry[], filters: QueryFilters): QueryEntry[] {
  const name = filters.name.trim().toLowerCase()
  return entries.filter(
    (entry) =>
      (!name || entry.name.toLowerCase().includes(name)) &&
      (filters.type === null || entry.type === filters.type),
  )
}

// Adds entries fetched with `after` to a newest-first list, keeping the newest `limit`.
export function mergeQueries(
  current: QueryEntry[],
  fetched: QueryEntry[],
  limit = maxEntries,
): QueryEntry[] {
  const newest = current[0]?.seq ?? -Infinity
  const added = fetched.filter((entry) => entry.seq > newest).sort((a, b) => b.seq - a.seq)
  return [...added, ...current].slice(0, limit)
}

const plural = (n: number) => `${n} ${n === 1 ? "query" : "queries"}`

const compare = (a: string, b: string) => (a < b ? -1 : a > b ? 1 : 0)

function formatTime(time: string): string {
  const date = new Date(time)
  if (Number.isNaN(date.getTime())) {
    return time
  }
  const pad = (n: number, width = 2) => String(n).padStart(width, "0")
  return `${pad(date.getHours())}:${pad(date.getMinutes())}:${pad(date.getSeconds())}.${pad(date.getMilliseconds(), 3)}`
}

// Says what went wrong in the operator's terms, not as an API path.
function problemText(error: unknown): string {
  if (error instanceof HttpError) {
    return `microdns answered with an error (${error.status}): ${error.detail}`
  }
  return "microdns did not answer; it may be restarting, or the network may be down"
}

// Lets a long name wrap after its dots rather than mid-label.
function breakAtDots(element: HTMLElement, name: string) {
  element.replaceChildren()
  name.split(/(?<=\.)/).forEach((part, i) => {
    if (i > 0) {
      element.append(document.createElement("wbr"))
    }
    element.append(part)
  })
}

export const queriesView: View = (main, context) => {
  main.innerHTML = `
    <section class="panel" aria-labelledby="view-title">
      <h2 id="view-title">Query log</h2>
      <div class="toolbar">
        <div class="filters" role="search" aria-label="Filter queries">
          <ui-field>
            <ui-field-label>Name</ui-field-label>
            <ui-input><input type="search" autocomplete="off" /></ui-input>
          </ui-field>
          ${selectFilter("Type", "Any type", "Show every type")}
        </div>
        <div class="actions">
          <ui-toggle><button type="button" data-pause>Pause</button></ui-toggle>
          <ui-button><button type="button" data-clear>Clear log</button></ui-button>
        </div>
      </div>
      <p data-count class="muted">Loading…</p>
      <div class="log-problem" role="status" hidden>
        <p data-problem></p>
        <ui-button><button type="button" data-retry>Try now</button></ui-button>
      </div>
      <div class="view-body"></div>
    </section>
  `
  const section = main.querySelector("section")!
  const filters = readQueryFilters(context.params)
  const filterBar = main.querySelector<HTMLElement>(".filters")!
  const actions = main.querySelector<HTMLElement>(".actions")!
  const count = main.querySelector<HTMLElement>("[data-count]")!
  const body = main.querySelector<HTMLElement>(".view-body")!
  const problem = main.querySelector<HTMLElement>(".log-problem")!
  const problemMessage = main.querySelector<HTMLElement>("[data-problem]")!
  const retryButton = main.querySelector<HTMLButtonElement>("[data-retry]")!
  const nameInput = main.querySelector("ui-input")!
  const typeSelect = main.querySelector("ui-select")!
  const pause = main.querySelector("ui-toggle")!
  const clearButton = main.querySelector<HTMLButtonElement>("[data-clear]")!
  // Newest first; `undefined` until the first fetch succeeds.
  let entries: QueryEntry[] | undefined
  // The newest seq fetched, sent as `after`; a fresh page fetches the whole log.
  let cursor: number | undefined
  let stopped = false
  let paused = false
  let stopPoll: (() => void) | undefined
  // Failed fetches in a row; each one doubles the wait before the next try.
  let failures = 0
  let retryTimer: ReturnType<typeof setTimeout> | undefined
  // When the list last matched the server, for the lost-contact notice.
  let updatedAt: Date | undefined
  const rows = new Map<number, HTMLTableRowElement>()

  const unauthorized = () => {
    if (!stopped) {
      context.unauthorized()
    }
  }
  const recordDialog = createRecordDialog(section, { saved: () => {}, unauthorized })
  const confirmDialog = createConfirmDialog(section)

  nameInput.value = filters.name
  typeSelect.value = filters.type

  const syncTypes = () => {
    const types = new Set((entries ?? []).map((entry) => entry.type))
    if (filters.type !== null) {
      types.add(filters.type)
    }
    const items = [...types].sort(compare)
    const current = (typeSelect.items ?? []) as string[]
    if (items.length !== current.length || items.some((type, i) => type !== current[i])) {
      setItems(typeSelect, items)
    }
  }

  const syncActions = () => {
    clearButton.disabled = entries === undefined || entries.length === 0
  }

  const changed = () => {
    replaceParams("queries", writeFilters(filters))
    render()
  }

  const filterByName = (name: string) => {
    filters.name = name
    nameInput.value = name
    changed()
  }

  const addRecord = (entry: QueryEntry) => {
    const type = (recordTypes as readonly string[]).includes(entry.type)
      ? (entry.type as RecordType)
      : undefined
    void recordDialog.add({ name: entry.name, type })
  }

  const rowFor = (entry: QueryEntry): HTMLTableRowElement => {
    const cached = rows.get(entry.seq)
    if (cached) {
      return cached
    }
    const row = document.createElement("tr")
    row.dataset.seq = String(entry.seq)
    const time = document.createElement("time")
    time.dateTime = entry.time
    time.textContent = formatTime(entry.time)
    row.insertCell().append(time)
    row.insertCell().textContent = entry.client
    row.insertCell().textContent = entry.proto.toUpperCase()
    const name = button(entry.name, `Filter by ${entry.name}`)
    breakAtDots(name.querySelector("button")!, entry.name)
    name.addEventListener("click", () => filterByName(entry.name))
    row.insertCell().append(name)
    for (const text of [entry.type, entry.rcode ?? "no reply", String(entry.answers)]) {
      row.insertCell().textContent = text
    }
    const badge = document.createElement("span")
    badge.className = "badge"
    badge.dataset.source = entry.source
    badge.textContent = entry.source
    row.insertCell().append(badge)
    const actionCell = row.insertCell()
    actionCell.className = "row-actions"
    if (entry.source === "forwarded" || entry.source === "cached") {
      const add = button("Add record…", `Add record for ${entry.name} ${entry.type}`)
      add.addEventListener("click", () => addRecord(entry))
      actionCell.append(add)
    }
    rows.set(entry.seq, row)
    return row
  }

  const render = () => {
    syncActions()
    if (entries === undefined) {
      return
    }
    const shown = filterQueries(entries, filters)
    const total = shown.length === entries.length ? plural(entries.length) : `${shown.length} of ${plural(entries.length)}`
    count.textContent = paused ? `${total}, paused` : total
    if (shown.length === 0) {
      body.innerHTML = `<p class="muted"></p>`
      body.querySelector("p")!.textContent =
        entries.length === 0
          ? "No queries yet. New ones appear here as microdns answers them."
          : "No queries match the filters."
    } else {
      let table = body.querySelector("table")
      if (!table) {
        body.innerHTML = `
          <table class="data-table queries-table" aria-labelledby="view-title">
            <thead>
              <tr>
                <th scope="col">Time</th><th scope="col">Client</th><th scope="col">Protocol</th>
                <th scope="col">Name</th><th scope="col">Type</th><th scope="col">Rcode</th>
                <th scope="col">Answers</th><th scope="col">Source</th>
                <th scope="col"><span class="visually-hidden">Actions</span></th>
              </tr>
            </thead>
            <tbody></tbody>
          </table>
        `
        table = body.querySelector("table")!
      }
      // Rows move in place rather than being rebuilt, so focus keeps its place.
      const tbody = table.tBodies[0]
      const wanted = shown.map(rowFor)
      wanted.forEach((row, i) => {
        if (tbody.children[i] !== row) {
          tbody.insertBefore(row, tbody.children[i] ?? null)
        }
      })
      while (tbody.children.length > wanted.length) {
        tbody.lastElementChild!.remove()
      }
    }
    const kept = new Set(entries.map((entry) => entry.seq))
    for (const seq of rows.keys()) {
      if (!kept.has(seq)) {
        rows.delete(seq)
      }
    }
  }

  const showDisabled = () => {
    filterBar.hidden = true
    actions.hidden = true
    count.hidden = true
    problem.hidden = true
    body.innerHTML = `<p class="muted"></p>`
    body.querySelector("p")!.textContent = disabledNote
  }

  const start = () => {
    clearTimeout(retryTimer)
    retryTimer = undefined
    stopPoll?.()
    stopPoll = paused ? undefined : poll(load, pollInterval)
  }

  const recovered = () => {
    failures = 0
    problem.hidden = true
    problemMessage.textContent = ""
  }

  // Keeps what is on screen and tries again later. Without any rows yet the
  // view has nothing to keep, so the failure takes its place.
  const failed = (error: unknown) => {
    failures++
    const delay = Math.min(pollInterval * 2 ** failures, maxRetryDelay)
    const reason = problemText(error)
    if (entries === undefined) {
      const message = `${reason}. Retrying automatically.`
      if (body.querySelector("[data-message]")?.textContent !== message) {
        count.textContent = ""
        showError(body, "Cannot load the query log", message, () => {
          body.replaceChildren()
          count.textContent = "Loading…"
          start()
        })
      }
    } else {
      const since = updatedAt ? ` at ${formatTime(updatedAt.toISOString())}` : ""
      const message = `The list stopped updating${since}. ${reason}. Retrying automatically.`
      if (problemMessage.textContent !== message) {
        problemMessage.textContent = message
      }
      problem.hidden = false
    }
    if (!paused) {
      retryTimer = setTimeout(start, delay)
    }
  }

  let loads = 0
  const load = async () => {
    const seq = ++loads
    try {
      const fetched = await getQueries(cursor)
      if (stopped || seq !== loads) {
        return
      }
      recovered()
      updatedAt = new Date()
      entries = mergeQueries(entries ?? [], fetched)
      for (const entry of fetched) {
        cursor = Math.max(cursor ?? entry.seq, entry.seq)
      }
      syncTypes()
      render()
    } catch (error) {
      if (stopped || seq !== loads) {
        return
      }
      stopPoll?.()
      stopPoll = undefined
      if (error instanceof Unauthorized) {
        context.unauthorized()
        return
      }
      if (error instanceof HttpError && error.status === 404) {
        showDisabled()
        return
      }
      failed(error)
    }
  }

  pause.addEventListener("pressedchange", (event) => {
    paused = event.detail.value
    if (paused) {
      stopPoll?.()
      stopPoll = undefined
      clearTimeout(retryTimer)
      retryTimer = undefined
      // A fetch under way is dropped; resuming fetches it again.
      loads++
      render()
    } else {
      render()
      start()
    }
  })

  clearButton.addEventListener("click", async () => {
    const n = entries?.length ?? 0
    const cleared = await confirmDialog.ask({
      title: "Clear the query log?",
      description: `This deletes ${n === 1 ? "the 1 entry" : `all ${n} entries`} in the query log, on the server as well as here.`,
      agentConfirm: "Clears the query log",
      run: async () => {
        try {
          await clearQueries()
        } catch (error) {
          if (error instanceof Unauthorized) {
            unauthorized()
            return
          }
          throw error
        }
      },
    })
    if (stopped || !cleared) {
      return
    }
    // Sequence numbers keep counting after a clear, so the cursor stays. A
    // fetch under way may hold cleared entries; dropping it refetches the rest.
    entries = []
    rows.clear()
    loads++
    render()
    pause.querySelector("button")!.focus()
  })

  retryButton.addEventListener("click", () => start())

  nameInput.addEventListener("valuechange", (event) => {
    filters.name = event.detail.value
    changed()
  })
  typeSelect.addEventListener("valuechange", (event) => {
    filters.type = (event.detail.value as string | null) ?? null
    changed()
  })

  syncTypes()
  syncActions()
  start()
  return () => {
    stopped = true
    stopPoll?.()
    clearTimeout(retryTimer)
  }
}
