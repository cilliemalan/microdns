import "@ui-sdk/web/button"
import "@ui-sdk/web/dialog"
import "@ui-sdk/web/field"
import "@ui-sdk/web/input"
import "@ui-sdk/web/select"

import {
  addFault,
  deleteFault,
  deleteFaults,
  type Fault,
  type FaultAction,
  getFaults,
  HttpError,
  recordTypes,
  Unauthorized,
} from "./api.ts"
import { createConfirmDialog, errorText } from "./confirm.ts"
import { showError } from "./error.ts"
import { poll } from "./poll.ts"
import { setItems } from "./select.ts"
import type { View } from "./views.ts"

export const refreshInterval = 2000

const plural = (n: number) => `${n} ${n === 1 ? "fault" : "faults"}`

export const anyType = "Any type"

export const actionLabels: Record<FaultAction, string> = {
  servfail: "SERVFAIL",
  drop: "No reply",
}

// The types a fault can be limited to in the dialog (v4 §2.5).
export const faultTypes = [...recordTypes, "NS", "SOA", "HTTPS"]

const anyValue = "any"

interface FaultDialog {
  // Resolves with the added fault, or undefined when the dialog was closed without one.
  add: () => Promise<Fault | undefined>
}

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
function createFaultDialog(host: HTMLElement, unauthorized: () => void): FaultDialog {
  const element = document.createElement("ui-dialog")
  element.innerHTML = `
    <ui-dialog-backdrop hidden></ui-dialog-backdrop>
    <ui-dialog-content class="dialog" hidden>
      <ui-dialog-title>Add fault</ui-dialog-title>
      <ui-dialog-description class="muted">
        Queries for this exact name fail, whatever records, zones or upstream would answer them.
        A fault replaces an earlier one for the same name and type.
      </ui-dialog-description>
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
          <ui-dialog-close><button type="button">Cancel</button></ui-dialog-close>
          <ui-button><button type="submit" data-variant="solid">Save</button></ui-button>
        </div>
      </form>
    </ui-dialog-content>
  `
  const form = element.querySelector("form")!
  const name = form.querySelector("ui-input")!
  const [type, action] = form.querySelectorAll("ui-select")
  const owner = form.querySelector<HTMLElementTagNameMap["ui-input"]>("[data-owner] ui-input")!
  const message = form.querySelector<HTMLElement>(".dialog-error")!
  const save = form.querySelector<HTMLButtonElement>("button[type=submit]")!
  let added: Fault | undefined
  let busy = false

  for (const input of [name, owner, type, action]) {
    input.addEventListener("valuechange", (event) => {
      // A select must keep a value.
      if (input.localName === "ui-select" && (event as CustomEvent<{ value: unknown }>).detail.value === null) {
        event.preventDefault()
        return
      }
      message.textContent = ""
    })
  }

  form.addEventListener("submit", async (event) => {
    event.preventDefault()
    if (busy) {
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
    try {
      added = await addFault({
        name: text,
        ...(type.value && type.value !== anyValue ? { type: type.value as string } : {}),
        action: action.value as FaultAction,
        ...(ownerText ? { owner: ownerText } : {}),
      })
      element.api.close({ returnValue: "saved" })
    } catch (error) {
      if (error instanceof Unauthorized) {
        element.api.close()
        unauthorized()
      } else {
        message.textContent = errorText(error)
      }
    } finally {
      busy = false
      save.disabled = false
    }
  })

  return {
    add: async () => {
      added = undefined
      host.append(element)
      // Setting them again on a reopened dialog briefly registers each item twice.
      if (!type.items?.length) {
        setItems(type, [{ value: anyValue, label: anyType }, ...faultTypes])
        setItems(
          action,
          (Object.keys(actionLabels) as FaultAction[]).map((value) => ({ value, label: actionLabels[value] })),
        )
      }
      name.value = ""
      type.value = anyValue
      action.value = "servfail"
      owner.value = ""
      message.textContent = ""
      await element.api.open()
      element.remove()
      return added
    },
  }
}

function deleteButton(fault: Fault): HTMLElement {
  const wrapper = document.createElement("ui-button")
  const element = document.createElement("button")
  element.type = "button"
  element.textContent = "Delete"
  element.setAttribute("aria-label", `Delete fault ${fault.name} ${fault.type ?? anyType}`)
  wrapper.append(element)
  return wrapper
}

export const faultsView: View = (main, context) => {
  main.innerHTML = `
    <section class="panel" aria-labelledby="view-title">
      <h2 id="view-title">Faults</h2>
      <p class="muted">
        A fault makes queries for a name answer SERVFAIL, or get no reply so the client times out.
        Faults are checked before records, zones, the cache and the upstream, and are lost when microdns restarts.
      </p>
      <div class="actions">
        <ui-button><button type="button" data-add data-variant="solid">Add fault</button></ui-button>
        <ui-button><button type="button" data-delete-all data-variant="destructive">Delete all faults</button></ui-button>
      </div>
      <p data-count class="muted">Loading…</p>
      <div class="view-body"></div>
    </section>
  `
  const section = main.querySelector("section")!
  const count = main.querySelector<HTMLElement>("[data-count]")!
  const body = main.querySelector<HTMLElement>(".view-body")!
  const addButton = main.querySelector<HTMLButtonElement>("[data-add]")!
  const deleteAllButton = main.querySelector<HTMLButtonElement>("[data-delete-all]")!
  let stopped = false
  let shown: Fault[] | undefined
  let shownText = ""

  const unauthorized = () => {
    if (!stopped) {
      context.unauthorized()
    }
  }
  const faultDialog = createFaultDialog(section, unauthorized)
  const confirmDialog = createConfirmDialog(section)

  const render = (faults: Fault[]) => {
    // A refresh with nothing new leaves the table, and the focus in it, alone.
    const text = JSON.stringify(faults)
    if (shown !== undefined && text === shownText) {
      return
    }
    shown = faults
    shownText = text
    count.textContent = plural(faults.length)
    deleteAllButton.disabled = faults.length === 0
    if (faults.length === 0) {
      body.innerHTML = `<p class="muted">There are no faults. Use Add fault to make a name fail.</p>`
      return
    }
    body.innerHTML = `
      <table class="data-table faults-table" aria-labelledby="view-title">
        <thead>
          <tr>
            <th scope="col">Name</th><th scope="col">Type</th><th scope="col">Action</th>
            <th scope="col">Owner</th>
            <th scope="col"><span class="visually-hidden">Actions</span></th>
          </tr>
        </thead>
        <tbody></tbody>
      </table>
    `
    const tbody = body.querySelector("tbody")!
    // The server's order: by name, then any type, then by type code.
    for (const fault of faults) {
      const row = tbody.insertRow()
      row.insertCell().textContent = fault.name
      row.insertCell().textContent = fault.type ?? anyType
      row.insertCell().textContent = actionLabels[fault.action] ?? fault.action
      row.insertCell().textContent = fault.owner ?? ""
      const actions = row.insertCell()
      actions.className = "row-actions"
      const button = deleteButton(fault)
      button.addEventListener("click", () => void remove(fault))
      actions.append(button)
    }
  }

  let loads = 0
  const load = async () => {
    const seq = ++loads
    try {
      const faults = await getFaults()
      if (!stopped && seq === loads) {
        render(faults)
      }
    } catch (error) {
      if (stopped || seq !== loads) {
        return
      }
      if (error instanceof Unauthorized) {
        context.unauthorized()
        return
      }
      shown = undefined
      count.textContent = ""
      showError(body, "Cannot load faults", error, () => {
        body.replaceChildren()
        count.textContent = "Loading…"
        void load()
      })
    }
  }

  const remove = async (fault: Fault) => {
    const label = `${fault.name} ${fault.type ?? "(any type)"}`
    const deleted = await confirmDialog.ask({
      title: "Delete this fault?",
      description: `Queries for ${label} will be answered as usual again.`,
      agentConfirm: `Deletes the fault for ${label}`,
      run: async () => {
        try {
          await deleteFault(fault.id)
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
    if (stopped) {
      return
    }
    if (deleted) {
      addButton.focus()
    }
    void load()
  }

  addButton.addEventListener("click", async () => {
    const added = await faultDialog.add()
    if (!stopped && added) {
      void load()
    }
  })

  deleteAllButton.addEventListener("click", async () => {
    const total = shown?.length ?? 0
    const deleted = await confirmDialog.ask({
      title: "Delete all faults?",
      description: `All ${plural(total)} will be deleted, and every name is answered as usual again.`,
      agentConfirm: `Deletes all ${plural(total)}`,
      confirmLabel: "Yes, delete all",
      run: async () => {
        try {
          await deleteFaults({ all: "true" })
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
  })

  const stopPoll = poll(load, refreshInterval)
  return () => {
    stopped = true
    stopPoll()
  }
}
