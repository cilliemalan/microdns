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
  started: string
  upstreams: string[]
  cache_size: number
  query_log_size: number
}

export const recordTypes = ["A", "AAAA", "CNAME", "TXT", "MX", "SRV", "PTR"] as const
export type RecordType = (typeof recordTypes)[number]

// The type-specific fields of each record type (v1 §3.1, v2 §3.1).
export type RecordData =
  | { type: "A" | "AAAA"; address: string }
  | { type: "CNAME" | "PTR"; target: string }
  | { type: "TXT"; text: string }
  | { type: "MX"; preference: number; exchange: string }
  | { type: "SRV"; priority: number; weight: number; port: number; target: string }

export type NewRecord = { name: string; ttl?: number; owner?: string } & RecordData
export type DnsRecord = NewRecord & { id: string; ttl: number }

// A record in a cached answer: `/records` fields, or RFC 3597 hex (v3 §3.4).
export type CachedRecord =
  | ({ name: string; ttl: number } & RecordData)
  | { name: string; type: string; ttl: number; data: string }

export interface CachedAnswer {
  name: string
  type: string
  rcode: string
  records: CachedRecord[]
  ttl: number
  remaining: number
  cached: string
}

export interface QueryEntry {
  seq: number
  time: string
  client: string
  proto: "udp" | "tcp"
  name: string
  type: string
  rcode: string
  answers: number
  source: "local" | "forwarded" | "cached"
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
