const keyStorage = "microdns.apiKey"

export class Unauthorized extends Error {
  constructor() {
    super("missing or invalid API key")
  }
}

export interface Zone {
  name: string
  source: "api" | "config"
}

export interface Health {
  status: string
}

export function apiKey(): string | null {
  return sessionStorage.getItem(keyStorage)
}

export function setApiKey(key: string): void {
  sessionStorage.setItem(keyStorage, key)
}

export function forgetApiKey(): void {
  sessionStorage.removeItem(keyStorage)
}

async function request<T>(path: string): Promise<T> {
  const headers = new Headers({ Accept: "application/json" })
  const key = apiKey()
  if (key) {
    headers.set("Authorization", `Bearer ${key}`)
  }
  const response = await fetch(path, { headers })
  if (response.status === 401) {
    throw new Unauthorized()
  }
  if (!response.ok) {
    throw new Error(`${path}: ${response.status} ${response.statusText}`)
  }
  return response.json() as Promise<T>
}

export function getZones(): Promise<Zone[]> {
  return request<Zone[]>("/zones")
}

// /healthz answers 503 with a status body when the DNS thread has stopped.
export async function getHealth(): Promise<Health> {
  const response = await fetch("/healthz", { headers: { Accept: "application/json" } })
  return response.json() as Promise<Health>
}
