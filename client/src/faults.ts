import "@ui-sdk/web/button"
import "@ui-sdk/web/dialog"
import "@ui-sdk/web/field"
import "@ui-sdk/web/input"
import "@ui-sdk/web/select"

import {
  addFault,
  type Fault,
  type FaultAction,
  HttpError,
  type NewFault,
  recordTypes,
  Unauthorized,
  updateFault,
} from "./api.ts"
import { errorText } from "./confirm.ts"
import { setItems } from "./select.ts"

export const anyType = "Any type"

export const actionLabels: Record<FaultAction, string> = {
  servfail: "SERVFAIL",
  drop: "No reply",
}

// The types a fault can be limited to in the dialog (v4 §2.5).
export const faultTypes = [...recordTypes, "NS", "SOA", "HTTPS"]

// "mail.example.test MX", or "mail.example.test Any type".
export const describeFault = (fault: Fault) => `${fault.name} ${fault.type ?? anyType}`

const anyValue = "any"

export interface FaultDialog {
  // Each resolves with the saved fault, or undefined when the dialog was closed without one.
  add: () => Promise<Fault | undefined>
  edit: (fault: Fault) => Promise<Fault | undefined>
}

const addDescription =
  "Queries for this exact name fail, whatever records, zones or upstream would answer them. " +
  "A fault replaces an earlier one for the same name and type."
const editDescription =
  "Queries for this exact name fail, whatever records, zones or upstream would answer them. " +
  "Another fault for the same name and type is not replaced: saving fails instead."

const select = (label: string) => `
  <ui-field>
    <ui-field-label>${label}</ui-field-label>
    <ui-select>
      <ui-select-trigger><button type="button"><ui-select-value></ui-select-value></button></ui-select-trigger>
      <ui-select-content></ui-select-content>
    </ui-select>
  </ui-field>
`

// The dialog is in `host` only while it's open, so its fields aren't on the page otherwise.
export function createFaultDialog(host: HTMLElement, unauthorized: () => void): FaultDialog {
  const element = document.createElement("ui-dialog")
  element.innerHTML = `
    <ui-dialog-backdrop hidden></ui-dialog-backdrop>
    <ui-dialog-content class="dialog" hidden>
      <ui-dialog-title></ui-dialog-title>
      <ui-dialog-description class="muted"></ui-dialog-description>
      <form class="record-form" novalidate>
        <ui-field>
          <ui-field-label>Fault name</ui-field-label>
          <ui-input><input autocomplete="off" spellcheck="false" placeholder="mail.example.test" /></ui-input>
        </ui-field>
        ${select("Fault type")}
        ${select("Fault action")}
        <ui-field data-owner>
          <ui-field-label>Fault owner (optional)</ui-field-label>
          <ui-input><input autocomplete="off" spellcheck="false" /></ui-input>
        </ui-field>
        <p class="dialog-error" role="alert"></p>
        <div class="dialog-actions">
          <ui-dialog-close><button type="button" data-cancel>Cancel</button></ui-dialog-close>
          <ui-button><button type="submit" data-variant="solid">Save</button></ui-button>
        </div>
      </form>
    </ui-dialog-content>
  `
  const title = element.querySelector("ui-dialog-title")!
  const description = element.querySelector("ui-dialog-description")!
  const form = element.querySelector("form")!
  const name = form.querySelector("ui-input")!
  const [type, action] = form.querySelectorAll("ui-select")
  const owner = form.querySelector<HTMLElementTagNameMap["ui-input"]>("[data-owner] ui-input")!
  const message = form.querySelector<HTMLElement>(".dialog-error")!
  const save = form.querySelector<HTMLButtonElement>("button[type=submit]")!
  const cancel = form.querySelector<HTMLButtonElement>("[data-cancel]")!
  let editing: Fault | undefined
  let gone = false
  let saved: Fault | undefined
  let busy = false

  for (const input of [name, owner, type, action]) {
    input.addEventListener("valuechange", (event) => {
      // A select must keep a value.
      if (input.localName === "ui-select" && (event as CustomEvent<{ value: unknown }>).detail.value === null) {
        event.preventDefault()
        return
      }
      // The "no longer exists" message stays until the dialog closes.
      if (!gone) {
        message.textContent = ""
      }
    })
  }

  form.addEventListener("submit", async (event) => {
    event.preventDefault()
    if (busy || gone) {
      return
    }
    const text = name.value.trim()
    if (!text) {
      message.textContent = "Enter a name."
      return
    }
    busy = true
    save.disabled = true
    message.textContent = ""
    const ownerText = owner.value.trim()
    const fault: NewFault = {
      name: text,
      ...(type.value && type.value !== anyValue ? { type: type.value as string } : {}),
      action: action.value as FaultAction,
      ...(ownerText ? { owner: ownerText } : {}),
    }
    try {
      saved = editing ? await updateFault(editing.id, fault) : await addFault(fault)
      element.api.close({ returnValue: "saved" })
    } catch (error) {
      if (error instanceof Unauthorized) {
        element.api.close()
        unauthorized()
      } else if (editing && error instanceof HttpError && error.status === 404) {
        gone = true
        message.textContent = "This fault no longer exists. It was deleted after the dialog opened."
        save.closest("ui-button")!.hidden = true
        cancel.textContent = "Close"
      } else {
        message.textContent = errorText(error)
      }
    } finally {
      busy = false
      save.disabled = false
    }
  })

  const open = async (fault: Fault | undefined) => {
    editing = fault
    gone = false
    saved = undefined
    title.textContent = fault ? `Edit fault ${describeFault(fault)}` : "Add fault"
    description.textContent = fault ? editDescription : addDescription
    save.closest("ui-button")!.hidden = false
    cancel.textContent = "Cancel"
    host.append(element)
    // Setting them again on a reopened dialog briefly registers each item twice.
    const types = [...faultTypes]
    // A fault made over the API may have a type the dialog doesn't offer, such as TYPE52.
    if (fault?.type && !types.includes(fault.type)) {
      types.push(fault.type)
    }
    if (!type.items?.length || type.items.length !== types.length + 1) {
      setItems(type, [{ value: anyValue, label: anyType }, ...types])
      setItems(
        action,
        (Object.keys(actionLabels) as FaultAction[]).map((value) => ({ value, label: actionLabels[value] })),
      )
    }
    name.value = fault?.name ?? ""
    type.value = fault?.type ?? anyValue
    action.value = fault?.action ?? "servfail"
    owner.value = fault?.owner ?? ""
    message.textContent = ""
    await element.api.open()
    element.remove()
    return saved
  }

  return {
    add: () => open(undefined),
    edit: (fault) => open(fault),
  }
}
