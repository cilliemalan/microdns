import "@ui-sdk/web/button"

export function showError(
  container: HTMLElement,
  heading: string,
  error: unknown,
  retry: () => void,
): void {
  container.innerHTML = `
    <div class="error" role="alert">
      <h3></h3>
      <p class="muted" data-message></p>
      <ui-button><button type="button">Try again</button></ui-button>
    </div>
  `
  container.querySelector("h3")!.textContent = heading
  container.querySelector<HTMLElement>("[data-message]")!.textContent =
    error instanceof Error ? error.message : String(error)
  container.querySelector("button")!.addEventListener("click", () => retry())
}
