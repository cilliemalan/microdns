import "@ui-sdk/web/button"
import "@ui-sdk/web/dialog"
import "@ui-sdk/web/field"
import "@ui-sdk/web/input"
import "@ui-sdk/web/number-input"
import "@ui-sdk/web/select"
import "@ui-sdk/web/textarea"

import {
  addRecord,
  type DnsRecord,
  HttpError,
  type NewRecord,
  type RecordType,
  recordTypes,
  Unauthorized,
  updateRecord,
} from "./api.ts"
import { errorText } from "./confirm.ts"
import { setItems } from "./select.ts"

interface DataField {
  key: string
  label: string
  kind: "text" | "textarea" | "u8" | "u16"
  placeholder?: string
}

const target = (label: string, placeholder: string): DataField => ({
  key: "target",
  label,
  kind: "text",
  placeholder,
})

export const dataFields: Record<RecordType, DataField[]> = {
  A: [{ key: "address", label: "IPv4 address", kind: "text", placeholder: "192.0.2.10" }],
  AAAA: [{ key: "address", label: "IPv6 address", kind: "text", placeholder: "2001:db8::10" }],
  CNAME: [target("Target", "web.example.test")],
  PTR: [target("Target", "web.example.test")],
  TXT: [{ key: "text", label: "Text", kind: "textarea" }],
  MX: [
    { key: "preference", label: "Preference", kind: "u16", placeholder: "10" },
    { key: "exchange", label: "Mail exchange", kind: "text", placeholder: "mail.example.test" },
  ],
  SRV: [
    { key: "priority", label: "Priority", kind: "u16", placeholder: "10" },
    { key: "weight", label: "Weight", kind: "u16", placeholder: "5" },
    { key: "port", label: "Port", kind: "u16", placeholder: "8080" },
    target("Target", "web.example.test"),
  ],
  TLSA: [
    { key: "usage", label: "Usage", kind: "u8", placeholder: "3" },
    { key: "selector", label: "Selector", kind: "u8", placeholder: "1" },
    { key: "matching_type", label: "Matching type", kind: "u8", placeholder: "1" },
    { key: "data", label: "Association data", kind: "text", placeholder: "hex, e.g. 2bb0…" },
  ],
}

const isNumber = (field: DataField) => field.kind === "u8" || field.kind === "u16"

export interface RecordDialogContext {
  // A record was added or changed.
  saved: () => void
  unauthorized: () => void
}

export interface RecordDialog {
  // Each resolves once the dialog closes.
  add: (prefill?: { name?: string; type?: RecordType }) => Promise<void>
  edit: (record: DnsRecord) => Promise<void>
}

const numberInput = (max: number, placeholder = "") => `
  <ui-number-input min="0" max="${max}" step="1">
    <ui-number-input-group>
      <ui-number-input-control><input autocomplete="off" placeholder="${placeholder}" /></ui-number-input-control>
    </ui-number-input-group>
  </ui-number-input>
`

function dataField(field: DataField): HTMLElement {
  const element = document.createElement("ui-field")
  element.dataset.key = field.key
  const placeholder = field.placeholder ?? ""
  element.innerHTML = `
    <ui-field-label></ui-field-label>
    ${
      isNumber(field)
        ? numberInput(field.kind === "u8" ? 255 : 65535, placeholder)
        : field.kind === "textarea"
          ? `<ui-textarea><textarea rows="3"></textarea></ui-textarea>`
          : `<ui-input><input autocomplete="off" spellcheck="false" placeholder="${placeholder}" /></ui-input>`
    }
  `
  element.querySelector("ui-field-label")!.textContent = field.label
  return element
}

type Control =
  | HTMLElementTagNameMap["ui-input"]
  | HTMLElementTagNameMap["ui-textarea"]
  | HTMLElementTagNameMap["ui-number-input"]

const control = (field: Element) =>
  field.querySelector<Control & HTMLElement>("ui-input, ui-textarea, ui-number-input")!

// The dialog is in `host` only while it's open, so its fields aren't on the page otherwise.
export function createRecordDialog(host: HTMLElement, context: RecordDialogContext): RecordDialog {
  const element = document.createElement("ui-dialog")
  element.innerHTML = `
    <ui-dialog-backdrop hidden></ui-dialog-backdrop>
    <ui-dialog-content class="dialog" hidden>
      <ui-dialog-title></ui-dialog-title>
      <form class="record-form" novalidate>
        <ui-field>
          <ui-field-label>Record name</ui-field-label>
          <ui-input><input autocomplete="off" spellcheck="false" placeholder="web.example.test" /></ui-input>
        </ui-field>
        <ui-field>
          <ui-field-label>Record type</ui-field-label>
          <ui-select>
            <ui-select-trigger><button type="button"><ui-select-value></ui-select-value></button></ui-select-trigger>
            <ui-select-content></ui-select-content>
          </ui-select>
        </ui-field>
        <div class="record-data"></div>
        <ui-field data-ttl>
          <ui-field-label>TTL (seconds)</ui-field-label>
          ${numberInput(2147483647)}
        </ui-field>
        <ui-field data-owner>
          <ui-field-label>Owner (optional)</ui-field-label>
          <ui-input><input autocomplete="off" spellcheck="false" /></ui-input>
        </ui-field>
        <p class="dialog-error" role="alert"></p>
        <div class="dialog-actions">
          <ui-dialog-close><button type="button">Cancel</button></ui-dialog-close>
          <ui-button><button type="submit" data-variant="solid">Save</button></ui-button>
        </div>
      </form>
    </ui-dialog-content>
  `
  const title = element.querySelector("ui-dialog-title")!
  const form = element.querySelector("form")!
  const [nameField] = form.querySelectorAll("ui-field")
  const name = nameField.querySelector("ui-input")!
  const type = form.querySelector("ui-select")!
  const data = form.querySelector<HTMLElement>(".record-data")!
  const ttl = form.querySelector<HTMLElementTagNameMap["ui-number-input"]>("[data-ttl] ui-number-input")!
  const owner = form.querySelector<HTMLElementTagNameMap["ui-input"]>("[data-owner] ui-input")!
  const message = form.querySelector<HTMLElement>(".dialog-error")!
  const cancel = form.querySelector<HTMLButtonElement>("ui-dialog-close button")!
  const save = form.querySelector<HTMLButtonElement>("button[type=submit]")!
  const saveButton = save.closest("ui-button")!

  // Values typed for one type survive switching to another and back.
  let values = new Map<string, string | number | null>()
  let editing: DnsRecord | undefined
  let busy = false

  const showFields = (recordType: RecordType) => {
    data.replaceChildren(
      ...dataFields[recordType].map((field) => {
        const element = dataField(field)
        const input = control(element)
        const value = values.get(field.key)
        if (value !== undefined) {
          input.value = (isNumber(field) ? value : String(value ?? "")) as never
        }
        input.addEventListener("valuechange", (event) => {
          values.set(field.key, (event as CustomEvent<{ value: string | number | null }>).detail.value)
          clearError()
        })
        return element
      }),
    )
  }

  // The "no longer exists" message stays until the dialog closes.
  const clearError = () => {
    if (!saveButton.hidden) {
      message.textContent = ""
    }
  }

  type.addEventListener("valuechange", (event) => {
    const value = event.detail.value as RecordType | null
    if (value === null) {
      event.preventDefault()
      return
    }
    showFields(value)
    clearError()
  })
  for (const input of [name, owner, ttl]) {
    input.addEventListener("valuechange", () => clearError())
  }

  const body = (): NewRecord => {
    const recordType = type.value as RecordType
    const record: Record<string, unknown> = { name: name.value.trim(), type: recordType }
    for (const field of dataFields[recordType]) {
      const value = values.get(field.key)
      if (isNumber(field)) {
        if (typeof value === "number") {
          record[field.key] = value
        }
      } else {
        const text = String(value ?? "")
        record[field.key] = field.kind === "textarea" ? text : text.trim()
      }
    }
    record.ttl = ttl.value ?? 0
    const ownerText = owner.value.trim()
    if (ownerText) {
      record.owner = ownerText
    }
    return record as NewRecord
  }

  form.addEventListener("submit", async (event) => {
    event.preventDefault()
    if (busy || saveButton.hidden) {
      return
    }
    busy = true
    save.disabled = true
    message.textContent = ""
    try {
      if (editing) {
        await updateRecord(editing.id, body())
      } else {
        await addRecord(body())
      }
      element.api.close({ returnValue: "saved" })
      context.saved()
    } catch (error) {
      if (error instanceof Unauthorized) {
        element.api.close()
        context.unauthorized()
      } else if (editing && error instanceof HttpError && error.status === 404) {
        message.textContent = "This record no longer exists. It was deleted after the dialog opened."
        saveButton.hidden = true
        cancel.textContent = "Close"
      } else {
        message.textContent = errorText(error)
      }
    } finally {
      busy = false
      save.disabled = false
    }
  })

  const open = async (
    record: Partial<DnsRecord> & { type: RecordType },
    heading: string,
    existing?: DnsRecord,
  ) => {
    editing = existing
    host.append(element)
    const content = element.querySelector("ui-dialog-content")!
    if (existing) {
      content.setAttribute("initial-focus", ".record-data input, .record-data textarea")
    } else {
      content.removeAttribute("initial-focus")
    }
    // Setting them again on a reopened dialog briefly registers each type twice.
    if (!type.items?.length) {
      setItems(type, [...recordTypes])
    }
    title.textContent = heading
    values = new Map(
      dataFields[record.type].map((field) => [
        field.key,
        (record as Record<string, string | number | undefined>)[field.key] ?? null,
      ]),
    )
    name.value = record.name ?? ""
    name.querySelector("input")!.readOnly = existing !== undefined
    // A read-only select refuses a new value, so it's set before.
    type.readOnly = false
    type.value = record.type
    type.readOnly = existing !== undefined
    showFields(record.type)
    ttl.value = record.ttl ?? 0
    owner.value = record.owner ?? ""
    message.textContent = ""
    saveButton.hidden = false
    cancel.textContent = "Cancel"
    await element.api.open()
    element.remove()
  }

  return {
    add: (prefill = {}) =>
      open({ name: prefill.name, type: prefill.type ?? "A" }, "Add record"),
    edit: (record) => open(record, `Edit ${record.name} ${record.type}`, record),
  }
}
