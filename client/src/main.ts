import "@ui-sdk/core/web.css"
import "./style.css"

import { mountApp } from "./app.ts"

mountApp(document.querySelector<HTMLElement>("#app")!)
