import "@ui-sdk/web/button"
import "@ui-sdk/web/field"
import "@ui-sdk/web/password-input"
import "@ui-sdk/web/tabs"

import { forgetApiKey, getZones, setApiKey, Unauthorized } from "./api.ts"
import { mountHeader } from "./header.ts"
import { formatRoute, parseRoute, type ViewName, views } from "./router.ts"
import { viewsByName, viewTitles } from "./views.ts"

// Returns a function that stops the page's polling and listeners.
export function mountApp(root: HTMLElement): () => void {
  root.innerHTML = `
    <header class="app-header"></header>
    <main class="app-main" aria-live="polite">
      <div data-key-form></div>
      <ui-tabs class="app-views" aria-label="Views" hidden>
        <ui-tabs-list aria-label="Views">
          ${views
            .map(
              (view) => `
          <ui-tabs-tab value="${view}"><a href="${formatRoute(view)}">${viewTitles[view]}</a></ui-tabs-tab>`,
            )
            .join("")}
        </ui-tabs-list>
        ${views.map((view) => `<ui-tabs-panel value="${view}"></ui-tabs-panel>`).join("")}
      </ui-tabs>
    </main>
  `
  const keyForm = root.querySelector<HTMLElement>("[data-key-form]")!
  const tabs = root.querySelector("ui-tabs")!
  let stopView: (() => void) | undefined
  let viewShown = false
  let unmounted = false

  // A link navigates by itself; an agent selects the tab without a click.
  tabs.addEventListener("valuechange", (event) => {
    const view = event.detail.value as ViewName | null
    if (view !== null && parseRoute(location.hash).view !== view) {
      location.hash = formatRoute(view)
    }
  })

  const stop = () => {
    stopView?.()
    stopView = undefined
    viewShown = false
    for (const panel of tabs.querySelectorAll("ui-tabs-panel")) {
      panel.replaceChildren()
    }
  }

  const showView = () => {
    stop()
    const route = parseRoute(location.hash)
    if (route.moved) {
      history.replaceState(history.state, "", formatRoute(route.view, route.params))
    }
    keyForm.replaceChildren()
    tabs.value = route.view
    tabs.hidden = false
    viewShown = true
    const panel = tabs.querySelector<HTMLElement>(`ui-tabs-panel[value="${route.view}"]`)!
    stopView = viewsByName[route.view](panel, {
      params: route.params,
      unauthorized: () => {
        forgetApiKey()
        header.sync()
        askForKey()
      },
    })
  }

  const askForKey = () => {
    stop()
    tabs.hidden = true
    showKeyForm(keyForm, () => {
      header.sync()
      showView()
    })
  }

  // The key form comes before any view when the server wants a key we lack.
  const start = async () => {
    stop()
    try {
      await getZones()
    } catch (error) {
      if (unmounted) {
        return
      }
      if (error instanceof Unauthorized) {
        forgetApiKey()
        header.sync()
        askForKey()
        return
      }
    }
    if (!unmounted) {
      showView()
    }
  }

  const header = mountHeader(root.querySelector<HTMLElement>(".app-header")!, {
    onRestart: () => {
      if (viewShown) {
        showView()
      }
    },
    onForget: () => {
      forgetApiKey()
      header.sync()
      void start()
    },
  })

  const hashchange = () => {
    if (viewShown) {
      showView()
    }
  }
  window.addEventListener("hashchange", hashchange)
  void start()
  return () => {
    unmounted = true
    stop()
    header.stop()
    window.removeEventListener("hashchange", hashchange)
  }
}

function showKeyForm(main: HTMLElement, accepted: () => void): void {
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
      accepted()
    } catch (failure) {
      if (!(failure instanceof Unauthorized)) {
        // The key may be right; the view shows the failure with a retry.
        accepted()
        return
      }
      forgetApiKey()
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
