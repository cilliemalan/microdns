import "@ui-sdk/web/field"
import "@ui-sdk/web/input"
import "@ui-sdk/web/select"

import { type DnsRecord, getRecords, recordTypes, Unauthorized } from "./api.ts"
import { poll } from "./poll.ts"
import { replaceParams } from "./router.ts"
import { showError } from "./error.ts"
import type { View } from "./views.ts"

export const refreshInterval = 2000

export function formatData(record: DnsRecord): string {
  switch (record.type) {
    case "A":
    case "AAAA":
      return record.address
    case "CNAME":
    case "PTR":
      return record.target
    case "TXT":
      return record.text
    case "MX":
      return `${record.preference} ${record.exchange}`
    case "SRV":
      return `${record.priority} ${record.weight} ${record.port} ${record.target}`
  }
}

const compare = (a: string, b: string) => (a < b ? -1 : a > b ? 1 : 0)

export function sortRecords(records: DnsRecord[]): DnsRecord[] {
  return [...records].sort(
    (a, b) =>
      compare(a.name.toLowerCase(), b.name.toLowerCase()) ||
      recordTypes.indexOf(a.type) - recordTypes.indexOf(b.type),
  )
}

export interface RecordFilters {
  name: string
  type: string | null
  owner: string | null
}

export function readFilters(params: URLSearchParams): RecordFilters {
  const type = params.get("type")?.toUpperCase() ?? null
  return {
    name: params.get("name") ?? "",
    type: type !== null && (recordTypes as readonly string[]).includes(type) ? type : null,
    owner: params.get("owner") || null,
  }
}

function writeFilters(filters: RecordFilters): URLSearchParams {
  const params = new URLSearchParams()
  if (filters.name) {
    params.set("name", filters.name)
  }
  if (filters.type) {
    params.set("type", filters.type)
  }
  if (filters.owner) {
    params.set("owner", filters.owner)
  }
  return params
}

export function filterRecords(records: DnsRecord[], filters: RecordFilters): DnsRecord[] {
  const name = filters.name.trim().toLowerCase()
  return records.filter(
    (record) =>
      (!name || record.name.toLowerCase().includes(name)) &&
      (filters.type === null || record.type === filters.type) &&
      (filters.owner === null || record.owner === filters.owner),
  )
}

const plural = (n: number) => `${n} ${n === 1 ? "record" : "records"}`

const selectFilter = (label: string, placeholder: string, clear: string) => `
  <ui-field>
    <ui-field-label>${label}</ui-field-label>
    <ui-select placeholder="${placeholder}">
      <div class="select-row">
        <ui-select-trigger><button type="button"><ui-select-value></ui-select-value></button></ui-select-trigger>
        <ui-select-clear><button type="button" aria-label="${clear}">×</button></ui-select-clear>
      </div>
      <ui-select-content></ui-select-content>
    </ui-select>
  </ui-field>
`

function setItems(select: HTMLElementTagNameMap["ui-select"], items: string[]): void {
  select.items = items
  select.querySelector("ui-select-content")!.replaceChildren(
    ...items.map((value) => {
      const item = document.createElement("ui-select-item")
      item.setAttribute("value", value)
      item.textContent = value
      return item
    }),
  )
}

export const recordsView: View = (main, context) => {
  main.innerHTML = `
    <section class="panel" aria-labelledby="view-title">
      <h2 id="view-title">Records</h2>
      <div class="filters" role="search" aria-label="Filter records">
        <ui-field>
          <ui-field-label>Name</ui-field-label>
          <ui-input><input type="search" autocomplete="off" /></ui-input>
        </ui-field>
        ${selectFilter("Type", "Any type", "Show every type")}
        ${selectFilter("Owner", "Any owner", "Show every owner")}
      </div>
      <p data-count class="muted">Loading…</p>
      <div class="view-body"></div>
    </section>
  `
  const filters = readFilters(context.params)
  const count = main.querySelector<HTMLElement>("[data-count]")!
  const body = main.querySelector<HTMLElement>(".view-body")!
  const nameInput = main.querySelector("ui-input")!
  const [typeSelect, ownerSelect] = main.querySelectorAll("ui-select")
  let records: DnsRecord[] | undefined
  let stopped = false
  let stopPoll: (() => void) | undefined

  nameInput.value = filters.name
  setItems(typeSelect, [...recordTypes])
  typeSelect.value = filters.type
  ownerSelect.value = filters.owner

  const syncOwners = () => {
    const owners = new Set((records ?? []).flatMap((record) => record.owner ?? []))
    if (filters.owner !== null) {
      owners.add(filters.owner)
    }
    const items = [...owners].sort(compare)
    const current = (ownerSelect.items ?? []) as string[]
    if (items.length !== current.length || items.some((owner, i) => owner !== current[i])) {
      setItems(ownerSelect, items)
    }
  }

  const render = () => {
    if (records === undefined) {
      return
    }
    const shown = sortRecords(filterRecords(records, filters))
    count.textContent =
      shown.length === records.length
        ? plural(records.length)
        : `${shown.length} of ${plural(records.length)}`
    if (shown.length === 0) {
      body.innerHTML = `<p class="muted"></p>`
      body.querySelector("p")!.textContent =
        records.length === 0 ? "There are no records." : "No records match the filters."
      return
    }
    let table = body.querySelector("table")
    if (!table) {
      body.innerHTML = `
        <table class="data-table" aria-labelledby="view-title">
          <thead>
            <tr><th scope="col">Name</th><th scope="col">Type</th><th scope="col">Data</th><th scope="col">TTL</th><th scope="col">Owner</th></tr>
          </thead>
          <tbody></tbody>
        </table>
      `
      table = body.querySelector("table")!
    }
    table.tBodies[0].replaceChildren(
      ...shown.map((record) => {
        const row = document.createElement("tr")
        row.dataset.id = record.id
        for (const text of [
          record.name,
          record.type,
          formatData(record),
          String(record.ttl),
          record.owner ?? "",
        ]) {
          row.insertCell().textContent = text
        }
        return row
      }),
    )
  }

  const changed = () => {
    replaceParams("records", writeFilters(filters))
    render()
  }
  nameInput.addEventListener("valuechange", (event) => {
    filters.name = event.detail.value
    changed()
  })
  typeSelect.addEventListener("valuechange", (event) => {
    filters.type = (event.detail.value as string | null) ?? null
    changed()
  })
  ownerSelect.addEventListener("valuechange", (event) => {
    filters.owner = (event.detail.value as string | null) ?? null
    changed()
  })

  const load = async () => {
    try {
      const fetched = await getRecords()
      if (stopped) {
        return
      }
      records = fetched
      syncOwners()
      render()
    } catch (error) {
      if (stopped) {
        return
      }
      stopPoll?.()
      if (error instanceof Unauthorized) {
        context.unauthorized()
        return
      }
      records = undefined
      count.textContent = ""
      showError(body, "Cannot load records", error, () => {
        body.replaceChildren()
        count.textContent = "Loading…"
        stopPoll = poll(load, refreshInterval)
      })
    }
  }
  syncOwners()
  stopPoll = poll(load, refreshInterval)
  return () => {
    stopped = true
    stopPoll?.()
  }
}
