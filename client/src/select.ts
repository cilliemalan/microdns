import "@ui-sdk/web/select"

// An option whose label differs from its value.
export interface Item {
  value: string
  label: string
}

export function setItems(select: HTMLElementTagNameMap["ui-select"], items: (string | Item)[]): void {
  select.items = items
  select.querySelector("ui-select-content")!.replaceChildren(
    ...items.map((entry) => {
      const { value, label } = typeof entry === "string" ? { value: entry, label: entry } : entry
      const item = document.createElement("ui-select-item")
      item.setAttribute("value", value)
      item.textContent = label
      return item
    }),
  )
}
