import "@ui-sdk/web/button"
import "@ui-sdk/web/dialog"
import "@ui-sdk/web/field"
import "@ui-sdk/web/input"

import { addZone, deleteZone, getZones, HttpError, Unauthorized, type Zone } from "./api.ts"
import { createConfirmDialog, errorText } from "./confirm.ts"
import { showError } from "./error.ts"
import type { View } from "./views.ts"

const plural = (n: number) => `${n} ${n === 1 ? "zone" : "zones"}`

const compare = (a: string, b: string) => (a < b ? -1 : a > b ? 1 : 0)

export const sortZones = (zones: Zone[]) => [...zones].sort((a, b) => compare(a.name, b.name))

export const configNote = "Set by MICRODNS_ZONES"

interface ZoneDialog {
  // Resolves with the added zone, or undefined when the dialog was closed without one.
  add: () => Promise<Zone | undefined>
}

// The dialog is in `host` only while it's open, so its field isn't on the page otherwise.
function createZoneDialog(host: HTMLElement, unauthorized: () => void): ZoneDialog {
  const element = document.createElement("ui-dialog")
  element.innerHTML = `
    <ui-dialog-backdrop hidden></ui-dialog-backdrop>
    <ui-dialog-content class="dialog" hidden>
      <ui-dialog-title>Add zone</ui-dialog-title>
      <ui-dialog-description class="muted">
        microdns answers every name at or below a zone itself, without asking an upstream.
      </ui-dialog-description>
      <form class="record-form" novalidate>
        <ui-field>
          <ui-field-label>Zone name</ui-field-label>
          <ui-input><input autocomplete="off" spellcheck="false" placeholder="example.test" /></ui-input>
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
  const message = form.querySelector<HTMLElement>(".dialog-error")!
  const save = form.querySelector<HTMLButtonElement>("button[type=submit]")!
  let added: Zone | undefined
  let busy = false

  name.addEventListener("valuechange", () => {
    message.textContent = ""
  })

  form.addEventListener("submit", async (event) => {
    event.preventDefault()
    if (busy) {
      return
    }
    const text = name.value.trim()
    if (!text) {
      message.textContent = "Enter a zone name."
      return
    }
    busy = true
    save.disabled = true
    message.textContent = ""
    try {
      added = await addZone(text)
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
      name.value = ""
      message.textContent = ""
      await element.api.open()
      element.remove()
      return added
    },
  }
}

function deleteButton(zone: Zone): HTMLElement {
  const wrapper = document.createElement("ui-button")
  const element = document.createElement("button")
  element.type = "button"
  element.textContent = "Delete"
  element.setAttribute("aria-label", `Delete zone ${zone.name}`)
  wrapper.append(element)
  return wrapper
}

export const zonesView: View = (main, context) => {
  main.innerHTML = `
    <section class="panel" aria-labelledby="view-title">
      <h2 id="view-title">Zones</h2>
      <div class="actions">
        <ui-button><button type="button" data-add data-variant="solid">Add zone</button></ui-button>
      </div>
      <p data-count class="muted">Loading…</p>
      <div class="view-body"></div>
    </section>
  `
  const section = main.querySelector("section")!
  const count = main.querySelector<HTMLElement>("[data-count]")!
  const body = main.querySelector<HTMLElement>(".view-body")!
  const addButton = main.querySelector<HTMLButtonElement>("[data-add]")!
  let stopped = false

  const unauthorized = () => {
    if (!stopped) {
      context.unauthorized()
    }
  }
  const zoneDialog = createZoneDialog(section, unauthorized)
  const confirmDialog = createConfirmDialog(section)

  const render = (zones: Zone[]) => {
    count.textContent = plural(zones.length)
    if (zones.length === 0) {
      body.innerHTML = `<p class="muted">There are no zones. Use Add zone to create one.</p>`
      return
    }
    body.innerHTML = `
      <table class="data-table zones-table" aria-labelledby="view-title">
        <thead>
          <tr>
            <th scope="col">Name</th><th scope="col">Source</th>
            <th scope="col"><span class="visually-hidden">Actions</span></th>
          </tr>
        </thead>
        <tbody></tbody>
      </table>
    `
    const tbody = body.querySelector("tbody")!
    for (const zone of sortZones(zones)) {
      const row = tbody.insertRow()
      row.insertCell().textContent = zone.name
      row.insertCell().textContent = zone.source === "api" ? "API" : "Config"
      const actions = row.insertCell()
      actions.className = "row-actions"
      if (zone.source === "api") {
        const button = deleteButton(zone)
        button.addEventListener("click", () => void remove(zone))
        actions.append(button)
      } else {
        actions.innerHTML = `<span class="muted"></span>`
        actions.firstElementChild!.textContent = configNote
      }
    }
  }

  let loads = 0
  const load = async () => {
    const seq = ++loads
    try {
      const zones = await getZones()
      if (!stopped && seq === loads) {
        render(zones)
      }
    } catch (error) {
      if (stopped || seq !== loads) {
        return
      }
      if (error instanceof Unauthorized) {
        context.unauthorized()
        return
      }
      count.textContent = ""
      showError(body, "Cannot load zones", error, () => {
        body.replaceChildren()
        count.textContent = "Loading…"
        void load()
      })
    }
  }

  const remove = async (zone: Zone) => {
    const deleted = await confirmDialog.ask({
      title: "Delete this zone?",
      description: `${zone.name} will be deleted. Names in it that have no record are forwarded upstream again.`,
      agentConfirm: `Deletes the zone ${zone.name}`,
      run: async () => {
        try {
          await deleteZone(zone.name)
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
    const added = await zoneDialog.add()
    if (!stopped && added) {
      void load()
    }
  })

  void load()
  return () => {
    stopped = true
  }
}
