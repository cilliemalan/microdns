import "@ui-sdk/web/button"
import "@ui-sdk/web/field"
import "@ui-sdk/web/input"
import "@ui-sdk/web/select"

import {
  addRecords,
  type CachedAnswer,
  type CachedRecord,
  deleteCache,
  getCache,
  getHealth,
  type Health,
  HttpError,
  type NewRecord,
  Unauthorized,
} from "./api.ts"
import { createConfirmDialog } from "./confirm.ts"
import { showError } from "./error.ts"
import { poll } from "./poll.ts"
import { readQueryFilters, type QueryFilters } from "./queries.ts"
import { button, formatData, selectFilter } from "./records.ts"
import { replaceParams } from "./router.ts"
import { setItems } from "./select.ts"
import type { View } from "./views.ts"

export const refreshInterval = 5000
// Rows shown at most; the rest wait for a narrower filter.
export const maxRows = 500

export const disabledNote = "The cache is disabled. Set MICRODNS_CACHE_SIZE to turn it on."
export const noUpstreamNote =
  "No upstream is configured, so nothing is forwarded or cached. Set MICRODNS_UPSTREAM to turn forwarding on."

export const readCacheFilters: (params: URLSearchParams) => QueryFilters = readQueryFilters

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

export function filterCache<T extends CachedAnswer>(answers: T[], filters: QueryFilters): T[] {
  const name = filters.name.trim().toLowerCase()
  return answers.filter(
    (answer) =>
      (!name || answer.name.toLowerCase().includes(name)) &&
      (filters.type === null || answer.type === filters.type),
  )
}

export function formatCached(record: CachedRecord): string {
  return "data" in record ? record.data : formatData(record)
}

// Positive: NOERROR with an answer of the query type, after any CNAMEs (v3 §3.1).
export function isPositive(answer: CachedAnswer): boolean {
  return answer.rcode === "NOERROR" && answer.records.some((record) => record.type === answer.type)
}

// The records Make local adds: those at the answer's own name in `/records` form,
// each with the upstream's TTL and no owner.
export function localRecords(answer: CachedAnswer): NewRecord[] {
  const name = answer.name.toLowerCase()
  return answer.records.flatMap((record): NewRecord[] => {
    if ("data" in record || record.name.toLowerCase() !== name) {
      return []
    }
    const { owner: _owner, id: _id, ...fields } = record as NewRecord & { id?: string }
    return [fields]
  })
}

const plural = (n: number) => `${n} ${n === 1 ? "cached answer" : "cached answers"}`

const compare = (a: string, b: string) => (a < b ? -1 : a > b ? 1 : 0)

const describe = (record: NewRecord) =>
  `${record.name} ${record.type} ${formatData(record)} (TTL ${record.ttl ?? 0})`

interface Entry extends CachedAnswer {
  // When `remaining` reaches 0, in Date.now() terms.
  expires: number
}

const keyOf = (answer: CachedAnswer) => `${answer.name}/${answer.type}/${answer.cached}`

let reasons = 0

const secondsLeft = (entry: Entry, now: number) => Math.ceil((entry.expires - now) / 1000)

export const cacheView: View = (main, context) => {
  main.innerHTML = `
    <section class="panel" aria-labelledby="view-title">
      <h2 id="view-title">Cache</h2>
      <div class="filters" role="search" aria-label="Filter cached answers" hidden>
        <ui-field>
          <ui-field-label>Name</ui-field-label>
          <ui-input><input type="search" autocomplete="off" /></ui-input>
        </ui-field>
        ${selectFilter("Type", "Any type", "Show every type")}
      </div>
      <div class="actions" hidden>
        <ui-button><button type="button" data-flush>Flush cache</button></ui-button>
      </div>
      <p data-count class="muted">Loading…</p>
      <p data-limit class="muted" hidden></p>
      <div class="view-body"></div>
    </section>
  `
  const section = main.querySelector("section")!
  const filters = readCacheFilters(context.params)
  const filterBar = main.querySelector<HTMLElement>(".filters")!
  const actions = main.querySelector<HTMLElement>(".actions")!
  const count = main.querySelector<HTMLElement>("[data-count]")!
  const limit = main.querySelector<HTMLElement>("[data-limit]")!
  const body = main.querySelector<HTMLElement>(".view-body")!
  const nameInput = main.querySelector("ui-input")!
  const typeSelect = main.querySelector("ui-select")!
  const flushButton = main.querySelector<HTMLButtonElement>("[data-flush]")!
  // Sorted by name and type as the server sends them; `undefined` until fetched.
  let answers: Entry[] | undefined
  let stopped = false
  let stopPoll: (() => void) | undefined
  let ticker: ReturnType<typeof setInterval> | undefined
  const rows = new Map<string, { row: HTMLTableRowElement; ttl: HTMLTableCellElement; error: HTMLElement }>()

  const unauthorized = () => {
    if (!stopped) {
      context.unauthorized()
    }
  }
  const confirmDialog = createConfirmDialog(section)

  nameInput.value = filters.name
  typeSelect.value = filters.type

  const syncTypes = () => {
    const types = new Set((answers ?? []).map((answer) => answer.type))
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
    flushButton.disabled = answers === undefined || answers.length === 0
  }

  // The row that had focus is gone, and Flush cache may have just been disabled.
  const focusAfterRemoval = () => {
    if (flushButton.disabled) {
      nameInput.querySelector("input")!.focus()
    } else {
      flushButton.focus()
    }
  }

  const changed = () => {
    replaceParams("cache", writeFilters(filters))
    render()
  }

  // A request refused for a reason the row should show; anything else throws.
  const rowFailure = (error: unknown): string | undefined => {
    if (error instanceof Unauthorized) {
      unauthorized()
      return undefined
    }
    if (error instanceof HttpError) {
      return error.detail
    }
    throw error
  }

  const evict = async (answer: Entry) => {
    const error = rows.get(keyOf(answer))?.error
    if (error) {
      error.textContent = ""
    }
    try {
      await deleteCache({ name: answer.name, type: answer.type })
    } catch (failure) {
      const message = rowFailure(failure)
      if (message !== undefined && error && !stopped) {
        error.textContent = `Cannot evict: ${message}`
      }
      return
    }
    if (stopped) {
      return
    }
    answers = answers?.filter((other) => !(other.name === answer.name && other.type === answer.type))
    render()
    focusAfterRemoval()
    void load()
  }

  const makeLocal = async (answer: Entry) => {
    const records = localRecords(answer)
    const error = rows.get(keyOf(answer))?.error
    if (error) {
      error.textContent = ""
    }
    let message: string | undefined
    const listed = records.map(describe)
    const added = await confirmDialog.ask({
      title: `Make ${answer.name} ${answer.type} local?`,
      description: [
        `This adds ${records.length === 1 ? "this record" : `these ${records.length} records`} to microdns, with the upstream's TTL and no owner:`,
        ...listed,
      ].join("\n"),
      confirmLabel: "Yes, add",
      agentConfirm: `Adds the records ${listed.join("; ")}`,
      run: async () => {
        try {
          await addRecords(records)
        } catch (failure) {
          message = rowFailure(failure)
        }
      },
    })
    if (stopped || !added) {
      return
    }
    if (message !== undefined) {
      const current = rows.get(keyOf(answer))?.error
      if (current) {
        current.textContent = `Cannot make local: ${message}`
      }
      return
    }
    // Adding the records drops the cached answer (v3 §3.3); the refetch shows that.
    focusAfterRemoval()
    void load()
  }

  const rowFor = (answer: Entry) => {
    const key = keyOf(answer)
    const cached = rows.get(key)
    if (cached) {
      return cached
    }
    const label = `${answer.name} ${answer.type}`
    const row = document.createElement("tr")
    row.insertCell().textContent = answer.name
    row.insertCell().textContent = answer.type
    row.insertCell().textContent = answer.rcode
    const recordCell = row.insertCell()
    if (answer.records.length === 0) {
      recordCell.textContent = "—"
    } else {
      const list = document.createElement("ul")
      list.className = "cached-records"
      for (const record of answer.records) {
        const item = document.createElement("li")
        const at = record.name.toLowerCase() === answer.name.toLowerCase() ? "" : `${record.name} `
        item.textContent = `${at}${record.type} ${formatCached(record)}`
        list.append(item)
      }
      recordCell.append(list)
    }
    const ttl = row.insertCell()
    const actionCell = row.insertCell()
    actionCell.className = "row-actions"
    if (isPositive(answer)) {
      const make = button("Make local", `Make local ${label}`)
      const makeButton = make.querySelector("button")!
      if (localRecords(answer).length === 0) {
        make.setAttribute("disabled", "")
        make.setAttribute("focusable-when-disabled", "")
        const reason = document.createElement("span")
        reason.className = "muted reason"
        reason.id = `cache-reason-${++reasons}`
        reason.textContent = `No record at ${answer.name} has a form microdns can store.`
        makeButton.setAttribute("aria-describedby", reason.id)
        actionCell.append(make, reason)
      } else {
        makeButton.addEventListener("click", () => void makeLocal(answer))
        actionCell.append(make)
      }
    }
    const evictButton = button("Evict", `Evict ${label}`)
    evictButton.addEventListener("click", () => void evict(answer))
    actionCell.append(evictButton)
    const error = document.createElement("p")
    error.className = "row-error"
    error.setAttribute("role", "alert")
    actionCell.append(error)
    const entry = { row, ttl, error }
    rows.set(key, entry)
    return entry
  }

  const render = () => {
    syncActions()
    if (answers === undefined) {
      return
    }
    const now = Date.now()
    const filtered = filterCache(answers, filters)
    const shown = filtered.slice(0, maxRows)
    count.textContent =
      filtered.length === answers.length
        ? plural(answers.length)
        : `${filtered.length} of ${plural(answers.length)}`
    limit.hidden = filtered.length <= maxRows
    limit.textContent = `Showing ${maxRows} of ${filtered.length}. Filter by name or type to see the rest.`
    if (shown.length === 0) {
      rows.clear()
      body.innerHTML = `<p class="muted"></p>`
      body.querySelector("p")!.textContent =
        answers.length === 0
          ? "The cache is empty. Forwarded answers appear here as microdns caches them."
          : "No cached answers match the filters."
      return
    }
    let table = body.querySelector("table")
    if (!table) {
      body.innerHTML = `
        <table class="data-table cache-table" aria-labelledby="view-title">
          <thead>
            <tr>
              <th scope="col">Name</th><th scope="col">Type</th><th scope="col">Rcode</th>
              <th scope="col">Records</th><th scope="col">TTL</th>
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
    const wanted = shown.map((answer) => {
      const entry = rowFor(answer)
      entry.ttl.textContent = String(secondsLeft(answer, now))
      return entry.row
    })
    wanted.forEach((row, i) => {
      if (tbody.children[i] !== row) {
        tbody.insertBefore(row, tbody.children[i] ?? null)
      }
    })
    while (tbody.children.length > wanted.length) {
      tbody.lastElementChild!.remove()
    }
    const kept = new Set(shown.map(keyOf))
    for (const key of rows.keys()) {
      if (!kept.has(key)) {
        rows.delete(key)
      }
    }
  }

  // Counts the TTLs down and drops the answers that ran out.
  const tick = () => {
    if (answers === undefined) {
      return
    }
    const now = Date.now()
    const live = answers.filter((answer) => secondsLeft(answer, now) > 0)
    if (live.length !== answers.length) {
      answers = live
      syncTypes()
      render()
      return
    }
    for (const answer of answers) {
      const entry = rows.get(keyOf(answer))
      if (entry) {
        entry.ttl.textContent = String(secondsLeft(answer, now))
      }
    }
  }

  const showNote = (note: string) => {
    stopPoll?.()
    stopPoll = undefined
    filterBar.hidden = true
    actions.hidden = true
    count.hidden = true
    limit.hidden = true
    body.innerHTML = `<p class="muted"></p>`
    body.querySelector("p")!.textContent = note
  }

  let loads = 0
  const load = async () => {
    const seq = ++loads
    try {
      const fetched = await getCache()
      if (stopped || seq !== loads) {
        return
      }
      const now = Date.now()
      answers = fetched
        .filter((answer) => answer.remaining > 0)
        .map((answer) => ({ ...answer, expires: now + answer.remaining * 1000 }))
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
        showNote(disabledNote)
        return
      }
      answers = undefined
      rows.clear()
      syncActions()
      count.textContent = ""
      limit.hidden = true
      showError(body, "Cannot load the cache", error, () => {
        body.replaceChildren()
        count.textContent = "Loading…"
        stopPoll = poll(load, refreshInterval)
      })
    }
  }

  flushButton.addEventListener("click", async () => {
    const n = answers?.length ?? 0
    const flushed = await confirmDialog.ask({
      title: "Flush the cache?",
      description: `This drops ${n === 1 ? "the 1 cached answer" : `all ${n} cached answers`}, whatever the filters show. Queries are forwarded again until the cache refills.`,
      agentConfirm: "Flushes the whole cache",
      run: async () => {
        try {
          await deleteCache()
        } catch (error) {
          if (error instanceof Unauthorized) {
            unauthorized()
            return
          }
          throw error
        }
      },
    })
    if (stopped || !flushed) {
      return
    }
    answers = []
    loads++
    syncTypes()
    render()
    focusAfterRemoval()
    void load()
  })

  nameInput.addEventListener("valuechange", (event) => {
    filters.name = event.detail.value
    changed()
  })
  typeSelect.addEventListener("valuechange", (event) => {
    filters.type = (event.detail.value as string | null) ?? null
    changed()
  })

  // The cache can be on with nothing to fill it; the view says so rather than
  // showing an empty table forever.
  const start = async () => {
    let health: Health | undefined
    try {
      health = await getHealth()
    } catch {
      // The header reports an unreachable server; the cache request below fails too.
    }
    if (stopped) {
      return
    }
    if (health?.cache_size === 0) {
      showNote(disabledNote)
      return
    }
    if (health && health.upstreams.length === 0) {
      showNote(noUpstreamNote)
      return
    }
    filterBar.hidden = false
    actions.hidden = false
    ticker = setInterval(tick, 1000)
    stopPoll = poll(load, refreshInterval)
  }

  syncTypes()
  syncActions()
  void start()
  return () => {
    stopped = true
    stopPoll?.()
    clearInterval(ticker)
  }
}
