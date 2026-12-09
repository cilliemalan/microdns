import "@ui-sdk/web/alert-dialog"

import { HttpError } from "./api.ts"

export interface Confirmation {
  title: string
  description: string
  // What an agent's step on the confirming button must have a person approve.
  agentConfirm: string
  // The confirming button's text; "Yes, delete" when not given.
  confirmLabel?: string
  // Runs on confirmation; the dialog stays open, showing the error, if it throws.
  run: () => Promise<void>
}

export interface ConfirmDialog {
  // Resolves true once `run` has succeeded, false when the question was dismissed.
  ask: (confirmation: Confirmation) => Promise<boolean>
}

export const confirmLabel = "Yes, delete"

export function errorText(error: unknown): string {
  if (error instanceof HttpError) {
    return error.detail
  }
  return error instanceof Error ? error.message : String(error)
}

// The dialog is in `host` only while it's open.
export function createConfirmDialog(host: HTMLElement): ConfirmDialog {
  const element = document.createElement("ui-alert-dialog")
  element.innerHTML = `
    <ui-alert-dialog-backdrop hidden></ui-alert-dialog-backdrop>
    <ui-alert-dialog-content class="dialog" hidden>
      <ui-alert-dialog-title></ui-alert-dialog-title>
      <ui-alert-dialog-description></ui-alert-dialog-description>
      <p class="dialog-error" role="alert"></p>
      <div class="dialog-actions">
        <ui-alert-dialog-close><button type="button">Cancel</button></ui-alert-dialog-close>
        <ui-alert-dialog-close action value="confirm">
          <button type="button" data-variant="destructive"></button>
        </ui-alert-dialog-close>
      </div>
    </ui-alert-dialog-content>
  `
  const title = element.querySelector("ui-alert-dialog-title")!
  const description = element.querySelector("ui-alert-dialog-description")!
  const message = element.querySelector<HTMLElement>(".dialog-error")!
  const confirm = element.querySelector<HTMLElement>("ui-alert-dialog-close[action]")!
  const confirmButton = confirm.querySelector("button")!
  let current: Confirmation | undefined

  confirm.addEventListener("action", (event) => {
    const { waitUntil } = (event as CustomEvent<{ waitUntil: (promise: Promise<unknown>) => void }>)
      .detail
    message.textContent = ""
    const running = current!.run()
    waitUntil(running)
    running.catch((error: unknown) => {
      message.textContent = errorText(error)
    })
  })

  return {
    ask: async (confirmation) => {
      current = confirmation
      host.append(element)
      title.textContent = confirmation.title
      description.textContent = confirmation.description
      message.textContent = ""
      confirmButton.textContent = confirmation.confirmLabel ?? confirmLabel
      confirm.setAttribute("data-agent-confirm", confirmation.agentConfirm)
      const { reason } = await element.api.open()
      element.remove()
      return reason === "action"
    },
  }
}
