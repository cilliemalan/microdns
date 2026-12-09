import "@ui-sdk/web/button"
import "@ui-sdk/web/field"
import "@ui-sdk/web/input"
import "@ui-sdk/web/select"

import {
  deleteRecord,
  deleteRecords,
  type DnsRecord,
  type RecordData,
  getRecords,
  HttpError,
  recordTypes,
  Unauthorized,
} from "./api.ts"
import { createConfirmDialog } from "./confirm.ts"
import { showError } from "./error.ts"
import { poll } from "./poll.ts"
import { createRecordDialog } from "./record-dialog.ts"
import { replaceParams } from "./router.ts"
import { setItems } from "./select.ts"
import type { View } from "./views.ts"

export const refreshInterval = 2000

export function formatData(record: RecordData): string {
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
    case "TLSA":
      return `${record.usage} ${record.selector} ${record.matching_type} ${record.data}`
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

export const describe = (record: DnsRecord) => `${record.name} ${record.type} ${formatData(record)}`

export const selectFilter = (label: string, placeholder: string, clear: string) => `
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

export function button(text: string, label?: string): HTMLElement {
  const wrapper = document.createElement("ui-button")
  const element = document.createElement("button")
  element.type = "button"
  element.textContent = text
  if (label) {
    element.setAttribute("aria-label", label)
  }
  wrapper.append(element)
  return wrapper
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
      <div class="actions">
        <ui-button><button type="button" data-add data-variant="solid">Add record</button></ui-button>
        <ui-button hidden><button type="button" data-delete-owner></button></ui-button>
        <ui-button><button type="button" data-delete-all>Delete all records</button></ui-button>
      </div>
      <p data-count class="muted">Loading…</p>
      <div class="view-body"></div>
    </section>
  `
  const section = main.querySelector("section")!
  const filters = readFilters(context.params)
  const count = main.querySelector<HTMLElement>("[data-count]")!
  const body = main.querySelector<HTMLElement>(".view-body")!
  const nameInput = main.querySelector("ui-input")!
  const [typeSelect, ownerSelect] = main.querySelectorAll("ui-select")
  const addButton = main.querySelector<HTMLButtonElement>("[data-add]")!
  const deleteOwnerButton = main.querySelector<HTMLButtonElement>("[data-delete-owner]")!
  const deleteAllButton = main.querySelector<HTMLButtonElement>("[data-delete-all]")!
  let records: DnsRecord[] | undefined
  let stopped = false
  let stopPoll: (() => void) | undefined
  // Rows being edited or deleted keep the record they showed when that began.
  const pinned = new Map<string, DnsRecord>()
  const rows = new Map<string, { key: string; row: HTMLTableRowElement }>()

  const unauthorized = () => {
    if (!stopped) {
      context.unauthorized()
    }
  }
  const recordDialog = createRecordDialog(section, { saved: () => void load(), unauthorized })
  const confirmDialog = createConfirmDialog(section)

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

  const ownedCount = () =>
    (records ?? []).filter((record) => record.owner === filters.owner).length

  const syncActions = () => {
    const owner = filters.owner
    deleteOwnerButton.closest("ui-button")!.hidden = owner === null
    deleteOwnerButton.textContent =
      owner === null ? "Delete owner's records" : `Delete ${owner}'s records`
    deleteOwnerButton.disabled = records === undefined || ownedCount() === 0
    deleteAllButton.disabled = records === undefined || records.length === 0
  }

  const edit = async (record: DnsRecord) => {
    pinned.set(record.id, record)
    try {
      await recordDialog.edit(record)
    } finally {
      pinned.delete(record.id)
      if (!stopped) {
        render()
        void load()
      }
    }
  }

  const remove = async (record: DnsRecord) => {
    pinned.set(record.id, record)
    let deleted = false
    try {
      deleted = await confirmDialog.ask({
        title: "Delete this record?",
        description: `${describe(record)} will be deleted. DNS stops answering with it at once.`,
        agentConfirm: `Deletes the record ${describe(record)}`,
        run: async () => {
          try {
            await deleteRecord(record.id)
          } catch (error) {
            if (error instanceof Unauthorized) {
              unauthorized()
              return
            }
            if (!(error instanceof HttpError && error.status === 404)) {
              throw error
            }
          }
        },
      })
    } finally {
      pinned.delete(record.id)
    }
    if (stopped) {
      return
    }
    if (deleted && records) {
      records = records.filter((other) => other.id !== record.id)
      addButton.focus()
    }
    syncOwners()
    render()
    void load()
  }

  const bulkDelete = async (
    filter: { owner: string } | { all: "true" },
    title: string,
    description: string,
  ) => {
    const deleted = await confirmDialog.ask({
      title,
      description,
      agentConfirm: description,
      run: async () => {
        try {
          await deleteRecords(filter)
        } catch (error) {
          if (error instanceof Unauthorized) {
            unauthorized()
            return
          }
          throw error
        }
      },
    })
    if (stopped) {
      return
    }
    if (deleted) {
      addButton.focus()
    }
    void load()
  }

  addButton.addEventListener("click", () => void recordDialog.add())
  deleteOwnerButton.addEventListener("click", () => {
    const owner = filters.owner
    if (owner === null) {
      return
    }
    const n = ownedCount()
    void bulkDelete(
      { owner },
      `Delete ${owner}'s records?`,
      `This deletes ${plural(n)} owned by ${owner}.`,
    )
  })
  deleteAllButton.addEventListener("click", () => {
    const n = records?.length ?? 0
    void bulkDelete(
      { all: "true" },
      "Delete all records?",
      `This deletes all ${plural(n)}, whoever owns them.`,
    )
  })

  const rowFor = (record: DnsRecord): HTMLTableRowElement => {
    const key = JSON.stringify(record)
    const cached = rows.get(record.id)
    if (cached?.key === key) {
      return cached.row
    }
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
    const actions = row.insertCell()
    actions.className = "row-actions"
    const editButton = button("Edit", `Edit ${describe(record)}`)
    const deleteButton = button("Delete", `Delete ${describe(record)}`)
    editButton.addEventListener("click", () => void edit(record))
    deleteButton.addEventListener("click", () => void remove(record))
    actions.append(editButton, deleteButton)
    rows.set(record.id, { key, row })
    return row
  }

  const render = () => {
    syncActions()
    if (records === undefined) {
      return
    }
    const ids = new Set(records.map((record) => record.id))
    const current = [
      ...records.map((record) => pinned.get(record.id) ?? record),
      ...[...pinned.values()].filter((record) => !ids.has(record.id)),
    ]
    const shown = sortRecords(filterRecords(current, filters))
    count.textContent =
      shown.length === records.length
        ? plural(records.length)
        : `${shown.length} of ${plural(records.length)}`
    if (shown.length === 0) {
      rows.clear()
      body.innerHTML = `<p class="muted"></p>`
      body.querySelector("p")!.textContent =
        records.length === 0
          ? "There are no records. Use Add record to create one."
          : "No records match the filters."
      return
    }
    let table = body.querySelector("table")
    if (!table) {
      body.innerHTML = `
        <table class="data-table" aria-labelledby="view-title">
          <thead>
            <tr>
              <th scope="col">Name</th><th scope="col">Type</th><th scope="col">Data</th>
              <th scope="col">TTL</th><th scope="col">Owner</th>
              <th scope="col"><span class="visually-hidden">Actions</span></th>
            </tr>
          </thead>
          <tbody></tbody>
        </table>
      `
      table = body.querySelector("table")!
    }
    // Rows move in place rather than being rebuilt, so focus and open dialogs keep their place.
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
    const kept = new Set(shown.map((record) => record.id))
    for (const id of rows.keys()) {
      if (!kept.has(id)) {
        rows.delete(id)
      }
    }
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

  let loads = 0
  const load = async () => {
    const seq = ++loads
    try {
      const fetched = await getRecords()
      if (stopped || seq !== loads) {
        return
      }
      records = fetched
      syncOwners()
      render()
    } catch (error) {
      if (stopped || seq !== loads) {
        return
      }
      stopPoll?.()
      if (error instanceof Unauthorized) {
        context.unauthorized()
        return
      }
      records = undefined
      rows.clear()
      syncActions()
      count.textContent = ""
      showError(body, "Cannot load records", error, () => {
        body.replaceChildren()
        count.textContent = "Loading…"
        stopPoll = poll(load, refreshInterval)
      })
    }
  }
  syncOwners()
  syncActions()
  stopPoll = poll(load, refreshInterval)
  return () => {
    stopped = true
    stopPoll?.()
  }
}
