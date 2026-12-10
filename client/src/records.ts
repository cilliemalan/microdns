import "@ui-sdk/web/button"
import "@ui-sdk/web/field"
import "@ui-sdk/web/input"
import "@ui-sdk/web/select"

import {
  deleteFault,
  deleteFaults,
  deleteRecord,
  deleteRecords,
  type DnsRecord,
  type Fault,
  getFaults,
  getRecords,
  HttpError,
  type RecordData,
  recordTypes,
  Unauthorized,
} from "./api.ts"
import { createConfirmDialog } from "./confirm.ts"
import { showError } from "./error.ts"
import { actionLabels, anyType, createFaultDialog, describeFault, faultTypes } from "./faults.ts"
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

export type Row = { kind: "record"; item: DnsRecord } | { kind: "fault"; item: Fault }

// By name; at each name the faults first, as the server checks them first, and the
// fault for any type before the typed ones. Typed faults keep the server's order.
export function sortRows(records: DnsRecord[], faults: Fault[]): Row[] {
  const rows: Row[] = [
    ...faults.map((item) => ({ kind: "fault" as const, item })),
    ...sortRecords(records).map((item) => ({ kind: "record" as const, item })),
  ]
  const rank = (row: Row) => (row.kind === "record" ? 2 : row.item.type === undefined ? 0 : 1)
  return rows.sort(
    (a, b) => compare(a.item.name.toLowerCase(), b.item.name.toLowerCase()) || rank(a) - rank(b),
  )
}

// A fault that stops the server answering with this record.
export function blockingFault(record: DnsRecord, faults: Fault[]): Fault | undefined {
  const name = record.name.toLowerCase()
  return faults.find(
    (fault) => fault.name.toLowerCase() === name && (fault.type === undefined || fault.type === record.type),
  )
}

export type Show = "all" | "records" | "faults"

export interface RecordFilters {
  name: string
  type: string | null
  owner: string | null
  show: Show
}

export function readFilters(params: URLSearchParams): RecordFilters {
  const type = params.get("type")?.toUpperCase() ?? null
  const show = params.get("show")
  return {
    name: params.get("name") ?? "",
    type: type !== null && faultTypes.includes(type) ? type : null,
    owner: params.get("owner") || null,
    show: show === "records" || show === "faults" ? show : "all",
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
  if (filters.show !== "all") {
    params.set("show", filters.show)
  }
  return params
}

const nameMatches = (name: string, filters: RecordFilters) => {
  const wanted = filters.name.trim().toLowerCase()
  return !wanted || name.toLowerCase().includes(wanted)
}

export function filterRecords(records: DnsRecord[], filters: RecordFilters): DnsRecord[] {
  if (filters.show === "faults") {
    return []
  }
  return records.filter(
    (record) =>
      nameMatches(record.name, filters) &&
      (filters.type === null || record.type === filters.type) &&
      (filters.owner === null || record.owner === filters.owner),
  )
}

// A type filter keeps the faults for any type too, as they fail that type's queries.
export function filterFaults(faults: Fault[], filters: RecordFilters): Fault[] {
  if (filters.show === "records") {
    return []
  }
  return faults.filter(
    (fault) =>
      nameMatches(fault.name, filters) &&
      (filters.type === null || fault.type === undefined || fault.type === filters.type) &&
      (filters.owner === null || fault.owner === filters.owner),
  )
}

const plural = (n: number, word: string) => `${n} ${n === 1 ? word : `${word}s`}`

const counted = (shown: number, total: number, word: string) =>
  shown === total ? plural(total, word) : `${shown} of ${plural(total, word)}`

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

const showItems: { value: Show; label: string }[] = [
  { value: "all", label: "Records and faults" },
  { value: "records", label: "Records" },
  { value: "faults", label: "Faults" },
]

const rowKey = (row: Row) => `${row.kind}:${row.item.id}`

export const recordsView: View = (main, context) => {
  main.innerHTML = `
    <section class="panel" aria-labelledby="view-title">
      <h2 id="view-title">Records and faults</h2>
      <p class="muted">
        A fault makes queries for a name answer SERVFAIL, or get no reply so the client times out.
        Faults are checked before records, so a record a fault matches is not answered with.
        Faults are lost when microdns restarts.
      </p>
      <div class="filters" role="search" aria-label="Filter records and faults">
        <ui-field>
          <ui-field-label>Name</ui-field-label>
          <ui-input><input type="search" autocomplete="off" /></ui-input>
        </ui-field>
        ${selectFilter("Type", "Any type", "Show every type")}
        ${selectFilter("Owner", "Any owner", "Show every owner")}
        <ui-field>
          <ui-field-label>Show</ui-field-label>
          <ui-select>
            <ui-select-trigger><button type="button"><ui-select-value></ui-select-value></button></ui-select-trigger>
            <ui-select-content></ui-select-content>
          </ui-select>
        </ui-field>
      </div>
      <div class="actions">
        <ui-button><button type="button" data-add data-variant="solid">Add record</button></ui-button>
        <ui-button><button type="button" data-add-fault>Add fault</button></ui-button>
        <ui-button hidden><button type="button" data-delete-owner></button></ui-button>
        <ui-button hidden><button type="button" data-delete-owner-faults></button></ui-button>
        <ui-button><button type="button" data-delete-all>Delete all records</button></ui-button>
        <ui-button><button type="button" data-delete-all-faults>Delete all faults</button></ui-button>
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
  const [typeSelect, ownerSelect, showSelect] = main.querySelectorAll("ui-select")
  const addButton = main.querySelector<HTMLButtonElement>("[data-add]")!
  const addFaultButton = main.querySelector<HTMLButtonElement>("[data-add-fault]")!
  const deleteOwnerButton = main.querySelector<HTMLButtonElement>("[data-delete-owner]")!
  const deleteOwnerFaultsButton = main.querySelector<HTMLButtonElement>("[data-delete-owner-faults]")!
  const deleteAllButton = main.querySelector<HTMLButtonElement>("[data-delete-all]")!
  const deleteAllFaultsButton = main.querySelector<HTMLButtonElement>("[data-delete-all-faults]")!
  let records: DnsRecord[] | undefined
  let faults: Fault[] = []
  let stopped = false
  let stopPoll: (() => void) | undefined
  // Rows being edited or deleted keep what they showed when that began.
  const pinned = new Map<string, Row>()
  const rows = new Map<string, { key: string; row: HTMLTableRowElement }>()

  const unauthorized = () => {
    if (!stopped) {
      context.unauthorized()
    }
  }
  const recordDialog = createRecordDialog(section, { saved: () => void load(), unauthorized })
  const faultDialog = createFaultDialog(section, unauthorized)
  const confirmDialog = createConfirmDialog(section)

  nameInput.value = filters.name
  setItems(typeSelect, [...faultTypes])
  typeSelect.value = filters.type
  ownerSelect.value = filters.owner
  setItems(showSelect, showItems)
  showSelect.value = filters.show

  const syncOwners = () => {
    const owners = new Set([...(records ?? []), ...faults].flatMap((item) => item.owner ?? []))
    if (filters.owner !== null) {
      owners.add(filters.owner)
    }
    const items = [...owners].sort(compare)
    const current = (ownerSelect.items ?? []) as string[]
    if (items.length !== current.length || items.some((owner, i) => owner !== current[i])) {
      setItems(ownerSelect, items)
    }
  }

  const ownedRecords = () => (records ?? []).filter((record) => record.owner === filters.owner).length
  const ownedFaults = () => faults.filter((fault) => fault.owner === filters.owner).length

  const syncActions = () => {
    const owner = filters.owner
    const loaded = records !== undefined
    deleteOwnerButton.closest("ui-button")!.hidden = owner === null
    deleteOwnerButton.textContent = owner === null ? "Delete owner's records" : `Delete ${owner}'s records`
    deleteOwnerButton.disabled = !loaded || ownedRecords() === 0
    deleteOwnerFaultsButton.closest("ui-button")!.hidden = owner === null
    deleteOwnerFaultsButton.textContent = owner === null ? "Delete owner's faults" : `Delete ${owner}'s faults`
    deleteOwnerFaultsButton.disabled = !loaded || ownedFaults() === 0
    deleteAllButton.disabled = !loaded || records!.length === 0
    deleteAllFaultsButton.disabled = !loaded || faults.length === 0
  }

  const whilePinned = async (row: Row, work: () => Promise<void>) => {
    pinned.set(rowKey(row), row)
    try {
      await work()
    } finally {
      pinned.delete(rowKey(row))
    }
  }

  const editRecord = async (record: DnsRecord) => {
    await whilePinned({ kind: "record", item: record }, () => recordDialog.edit(record))
    if (!stopped) {
      render()
      void load()
    }
  }

  const editFault = async (fault: Fault) => {
    await whilePinned({ kind: "fault", item: fault }, async () => {
      await faultDialog.edit(fault)
    })
    if (!stopped) {
      render()
      void load()
    }
  }

  // A 404 means it's gone already, which is what was asked for.
  const deleteOne = (remove: () => Promise<void>) => async () => {
    try {
      await remove()
    } catch (error) {
      if (error instanceof Unauthorized) {
        unauthorized()
        return
      }
      if (!(error instanceof HttpError && error.status === 404)) {
        throw error
      }
    }
  }

  const removeRecord = async (record: DnsRecord) => {
    let deleted = false
    await whilePinned({ kind: "record", item: record }, async () => {
      deleted = await confirmDialog.ask({
        title: "Delete this record?",
        description: `${describe(record)} will be deleted. DNS stops answering with it at once.`,
        agentConfirm: `Deletes the record ${describe(record)}`,
        run: deleteOne(() => deleteRecord(record.id)),
      })
    })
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

  const removeFault = async (fault: Fault) => {
    const label = `${fault.name} ${fault.type ?? "(any type)"}`
    let deleted = false
    await whilePinned({ kind: "fault", item: fault }, async () => {
      deleted = await confirmDialog.ask({
        title: "Delete this fault?",
        description: `Queries for ${label} will be answered as usual again.`,
        agentConfirm: `Deletes the fault for ${label}`,
        run: deleteOne(() => deleteFault(fault.id)),
      })
    })
    if (stopped) {
      return
    }
    if (deleted) {
      faults = faults.filter((other) => other.id !== fault.id)
      addFaultButton.focus()
    }
    syncOwners()
    render()
    void load()
  }

  const bulkDelete = async (
    remove: () => Promise<unknown>,
    question: { title: string; description: string; confirmLabel?: string },
    focus: HTMLButtonElement,
  ) => {
    const deleted = await confirmDialog.ask({
      ...question,
      agentConfirm: question.description,
      run: async () => {
        try {
          await remove()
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
      focus.focus()
    }
    void load()
  }

  addButton.addEventListener("click", () => void recordDialog.add())
  addFaultButton.addEventListener("click", async () => {
    const added = await faultDialog.add()
    if (!stopped && added) {
      void load()
    }
  })
  deleteOwnerButton.addEventListener("click", () => {
    const owner = filters.owner
    if (owner === null) {
      return
    }
    void bulkDelete(
      () => deleteRecords({ owner }),
      {
        title: `Delete ${owner}'s records?`,
        description: `This deletes ${plural(ownedRecords(), "record")} owned by ${owner}.`,
      },
      addButton,
    )
  })
  deleteOwnerFaultsButton.addEventListener("click", () => {
    const owner = filters.owner
    if (owner === null) {
      return
    }
    void bulkDelete(
      () => deleteFaults({ owner }),
      {
        title: `Delete ${owner}'s faults?`,
        description: `This deletes ${plural(ownedFaults(), "fault")} owned by ${owner}.`,
      },
      addFaultButton,
    )
  })
  deleteAllButton.addEventListener("click", () => {
    void bulkDelete(
      () => deleteRecords({ all: "true" }),
      {
        title: "Delete all records?",
        description: `This deletes all ${plural(records?.length ?? 0, "record")}, whoever owns them.`,
      },
      addButton,
    )
  })
  deleteAllFaultsButton.addEventListener("click", () => {
    void bulkDelete(
      () => deleteFaults({ all: "true" }),
      {
        title: "Delete all faults?",
        description: `All ${plural(faults.length, "fault")} will be deleted, and every name is answered as usual again.`,
        confirmLabel: "Yes, delete all",
      },
      addFaultButton,
    )
  })

  const recordRow = (row: HTMLTableRowElement, record: DnsRecord, blocked: boolean) => {
    row.insertCell().textContent = record.name
    row.insertCell().textContent = record.type
    const data = row.insertCell()
    data.textContent = formatData(record)
    if (blocked) {
      row.classList.add("blocked")
      const note = document.createElement("span")
      note.className = "note"
      note.textContent = "(blocked by fault)"
      data.append(" ", note)
    }
    row.insertCell().textContent = String(record.ttl)
    row.insertCell().textContent = record.owner ?? ""
    const editButton = button("Edit", `Edit ${describe(record)}`)
    const deleteButton = button("Delete", `Delete ${describe(record)}`)
    editButton.addEventListener("click", () => void editRecord(record))
    deleteButton.addEventListener("click", () => void removeRecord(record))
    return [editButton, deleteButton]
  }

  const faultRow = (row: HTMLTableRowElement, fault: Fault) => {
    row.classList.add("fault-row")
    row.insertCell().textContent = fault.name
    row.insertCell().textContent = fault.type ?? anyType
    const badge = document.createElement("span")
    badge.className = "badge"
    badge.dataset.source = "fault"
    badge.textContent = `Fault: ${actionLabels[fault.action] ?? fault.action}`
    row.insertCell().append(badge)
    row.insertCell()
    row.insertCell().textContent = fault.owner ?? ""
    const editButton = button("Edit", `Edit fault ${describeFault(fault)}`)
    const deleteButton = button("Delete", `Delete fault ${describeFault(fault)}`)
    editButton.addEventListener("click", () => void editFault(fault))
    deleteButton.addEventListener("click", () => void removeFault(fault))
    return [editButton, deleteButton]
  }

  const rowFor = (entry: Row): HTMLTableRowElement => {
    const blocked = entry.kind === "record" && blockingFault(entry.item, faults) !== undefined
    const id = rowKey(entry)
    const key = JSON.stringify([entry.item, blocked])
    const cached = rows.get(id)
    if (cached?.key === key) {
      return cached.row
    }
    const row = document.createElement("tr")
    row.dataset.id = id
    const buttons = entry.kind === "record" ? recordRow(row, entry.item, blocked) : faultRow(row, entry.item)
    const actions = row.insertCell()
    actions.className = "row-actions"
    actions.append(...buttons)
    rows.set(id, { key, row })
    return row
  }

  // The server's list, with pinned rows in place of theirs or added back if they've gone.
  const withPinned = <T extends DnsRecord | Fault>(items: T[], kind: Row["kind"]): T[] => {
    const held = [...pinned.values()].filter((row) => row.kind === kind).map((row) => row.item as T)
    const ids = new Set(items.map((item) => item.id))
    const byId = new Map(held.map((item) => [item.id, item]))
    return [...items.map((item) => byId.get(item.id) ?? item), ...held.filter((item) => !ids.has(item.id))]
  }

  const render = () => {
    syncActions()
    if (records === undefined) {
      return
    }
    const shownRecords = filterRecords(withPinned(records, "record"), filters)
    const shownFaults = filterFaults(withPinned(faults, "fault"), filters)
    count.textContent = `${counted(shownRecords.length, records.length, "record")}, ${counted(
      shownFaults.length,
      faults.length,
      "fault",
    )}`
    const shown = sortRows(shownRecords, shownFaults)
    if (shown.length === 0) {
      rows.clear()
      body.innerHTML = `<p class="muted"></p>`
      body.querySelector("p")!.textContent =
        records.length === 0 && faults.length === 0
          ? "There are no records or faults. Use Add record or Add fault to create one."
          : "Nothing matches the filters."
      return
    }
    let table = body.querySelector("table")
    if (!table) {
      body.innerHTML = `
        <table class="data-table records-table" aria-labelledby="view-title">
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
    const kept = new Set(shown.map(rowKey))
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
  showSelect.addEventListener("valuechange", (event) => {
    const value = event.detail.value as Show | null
    // This select must keep a value.
    if (value === null) {
      event.preventDefault()
      return
    }
    filters.show = value
    changed()
  })

  let loads = 0
  const load = async () => {
    const seq = ++loads
    try {
      const [fetchedRecords, fetchedFaults] = await Promise.all([getRecords(), getFaults()])
      if (stopped || seq !== loads) {
        return
      }
      records = fetchedRecords
      faults = fetchedFaults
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
      faults = []
      rows.clear()
      syncActions()
      count.textContent = ""
      showError(body, "Cannot load records and faults", error, () => {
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
