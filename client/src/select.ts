import "@ui-sdk/web/select"

export function setItems(select: HTMLElementTagNameMap["ui-select"], items: string[]): void {
  select.items = items
  select.querySelector("ui-select-content")!.replaceChildren(
    ...items.map((value) => {
      const item = document.createElement("ui-select-item")
      item.setAttribute("value", value)
      item.textContent = value
      return item
    }),
  )
}
