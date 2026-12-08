import "@ui-sdk/web/button"
import "@ui-sdk/web/field"
import "@ui-sdk/web/password-input"

import { apiKey, forgetApiKey, getHealth, getZones, setApiKey, Unauthorized } from "./api.ts"

export function mountApp(root: HTMLElement): void {
  root.innerHTML = `
    <header class="app-header">
      <h1>microdns</h1>
    </header>
    <main class="app-main" aria-live="polite"></main>
  `
  void show(root.querySelector<HTMLElement>(".app-main")!)
}

async function show(main: HTMLElement): Promise<void> {
  main.innerHTML = `<p class="muted">Loading…</p>`
  try {
    const [health, zones] = await Promise.all([getHealth(), getZones()])
    showOverview(main, health.status, zones.length)
  } catch (error) {
    if (error instanceof Unauthorized) {
      showKeyForm(main)
    } else {
      showError(main, error)
    }
  }
}

function showOverview(main: HTMLElement, health: string, zoneCount: number): void {
  main.innerHTML = `
    <section class="panel" aria-labelledby="overview-title">
      <h2 id="overview-title">Overview</h2>
      <dl class="stats">
        <div>
          <dt>DNS</dt>
          <dd data-health></dd>
        </div>
        <div>
          <dt>Zones</dt>
          <dd data-zones></dd>
        </div>
      </dl>
      <ui-button hidden data-forget><button type="button">Forget API key</button></ui-button>
    </section>
  `
  const healthValue = main.querySelector<HTMLElement>("[data-health]")!
  healthValue.textContent = health
  healthValue.toggleAttribute("data-ok", health === "ok")
  main.querySelector<HTMLElement>("[data-zones]")!.textContent = String(zoneCount)

  const forget = main.querySelector<HTMLElement>("[data-forget]")!
  forget.hidden = apiKey() === null
  forget.querySelector("button")!.addEventListener("click", () => {
    forgetApiKey()
    void show(main)
  })
}

function showKeyForm(main: HTMLElement): void {
  main.innerHTML = `
    <form class="panel" aria-labelledby="key-title" novalidate>
      <h2 id="key-title">API key required</h2>
      <p class="muted">This server needs its API key. It is kept for this browser tab only.</p>
      <ui-field>
        <ui-field-label>API key</ui-field-label>
        <ui-password-input name="key" required>
          <input autocomplete="current-password" />
          <ui-password-input-toggle>
            <button aria-label="Show API key"></button>
          </ui-password-input-toggle>
        </ui-password-input>
        <ui-field-error></ui-field-error>
      </ui-field>
      <ui-button><button type="submit">Continue</button></ui-button>
    </form>
  `
  const form = main.querySelector("form")!
  const field = form.querySelector("ui-field")!
  const input = form.querySelector("ui-password-input")!
  const error = form.querySelector("ui-field-error")!

  form.addEventListener("submit", async (event) => {
    event.preventDefault()
    const key = input.value.trim()
    if (!key) {
      field.invalid = true
      error.textContent = "Enter the API key."
      return
    }
    setApiKey(key)
    try {
      await getZones()
      void show(main)
    } catch (failure) {
      forgetApiKey()
      if (!(failure instanceof Unauthorized)) {
        showError(main, failure)
        return
      }
      field.invalid = true
      error.textContent = "That key was not accepted."
    }
  })

  input.addEventListener("valuechange", () => {
    field.invalid = undefined
    error.textContent = ""
  })

  // Focusing before ui-field has connected its control drops the control's
  // valuechange events in jsdom; one task later it has.
  setTimeout(() => form.querySelector("input")!.focus())
}

function showError(main: HTMLElement, error: unknown): void {
  main.innerHTML = `
    <section class="panel" role="alert">
      <h2>Cannot reach the API</h2>
      <p class="muted" data-message></p>
      <ui-button><button type="button">Try again</button></ui-button>
    </section>
  `
  main.querySelector<HTMLElement>("[data-message]")!.textContent =
    error instanceof Error ? error.message : String(error)
  main.querySelector("button")!.addEventListener("click", () => void show(main))
}
