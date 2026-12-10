const keyStorage = "microdns.apiKey"

export class Unauthorized extends Error {
  constructor() {
    super("missing or invalid API key")
  }
}

export class HttpError extends Error {
  readonly status: number
  // The server's own message, such as "invalid IPv4 address".
  readonly detail: string

  constructor(path: string, status: number, detail: string) {
    super(`${path}: ${status} ${detail}`)
    this.status = status
    this.detail = detail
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

export const recordTypes = ["A", "AAAA", "CNAME", "TXT", "MX", "SRV", "PTR", "TLSA"] as const
export type RecordType = (typeof recordTypes)[number]

// The type-specific fields of each record type (v1 §3.1, v2 §3.1, v4 §3.1).
export type RecordData =
  | { type: "A" | "AAAA"; address: string }
  | { type: "CNAME" | "PTR"; target: string }
  | { type: "TXT"; text: string }
  | { type: "MX"; preference: number; exchange: string }
  | { type: "SRV"; priority: number; weight: number; port: number; target: string }
  | { type: "TLSA"; usage: number; selector: number; matching_type: number; data: string }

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
  // null when a fault dropped the query and no response was sent (v4 §2.4)
  rcode: string | null
  answers: number
  source: "local" | "forwarded" | "cached" | "fault"
}

export type FaultAction = "servfail" | "drop"

// A fault (v4 §2.1); `type` is absent for every type.
export interface NewFault {
  name: string
  type?: string
  action: FaultAction
  owner?: string
}

export type Fault = NewFault & { id: string }

export function apiKey(): string | null {
  return sessionStorage.getItem(keyStorage)
}

export function setApiKey(key: string): void {
  sessionStorage.setItem(keyStorage, key)
}

export function forgetApiKey(): void {
  sessionStorage.removeItem(keyStorage)
}

async function errorMessage(response: Response): Promise<string> {
  try {
    const body = (await response.json()) as { error?: unknown }
    if (typeof body.error === "string") {
      return body.error
    }
  } catch {
    // Not JSON, such as a proxy's error page.
  }
  return response.statusText
}

async function request<T>(path: string, method = "GET", body?: unknown): Promise<T> {
  const headers = new Headers({ Accept: "application/json" })
  const key = apiKey()
  if (key) {
    headers.set("Authorization", `Bearer ${key}`)
  }
  const init: RequestInit = { method, headers }
  if (body !== undefined) {
    headers.set("Content-Type", "application/json")
    init.body = JSON.stringify(body)
  }
  const response = await fetch(path, init)
  if (response.status === 401) {
    throw new Unauthorized()
  }
  if (!response.ok) {
    throw new HttpError(path, response.status, await errorMessage(response))
  }
  if (response.status === 204) {
    return undefined as T
  }
  return response.json() as Promise<T>
}

export function getZones(): Promise<Zone[]> {
  return request<Zone[]>("/zones")
}

export function addZone(name: string): Promise<Zone> {
  return request<Zone>(`/zones/${encodeURIComponent(name)}`, "PUT")
}

export function deleteZone(name: string): Promise<void> {
  return request<void>(`/zones/${encodeURIComponent(name)}`, "DELETE")
}

export function getRecords(): Promise<DnsRecord[]> {
  return request<DnsRecord[]>("/records")
}

export function addRecord(record: NewRecord): Promise<DnsRecord> {
  return request<DnsRecord>("/records", "POST", record)
}

export function updateRecord(id: string, record: NewRecord): Promise<DnsRecord> {
  return request<DnsRecord>(`/records/${encodeURIComponent(id)}`, "PUT", record)
}

export function deleteRecord(id: string): Promise<void> {
  return request<void>(`/records/${encodeURIComponent(id)}`, "DELETE")
}

// Deletes by owner, or every record with `all: "true"`.
export async function deleteRecords(filter: { owner: string } | { all: "true" }): Promise<number> {
  const result = await request<{ deleted: number }>(
    `/records?${new URLSearchParams(filter)}`,
    "DELETE",
  )
  return result.deleted
}

// Adds several records in one transaction; returns the stored records in order.
export function addRecords(records: NewRecord[]): Promise<DnsRecord[]> {
  return request<DnsRecord[]>("/records", "POST", records)
}

export function getFaults(): Promise<Fault[]> {
  return request<Fault[]>("/faults")
}

export function addFault(fault: NewFault): Promise<Fault> {
  return request<Fault>("/faults", "POST", fault)
}

// Replaces a fault, keeping its id; 409 when another fault has the new name and type.
export function updateFault(id: string, fault: NewFault): Promise<Fault> {
  return request<Fault>(`/faults/${encodeURIComponent(id)}`, "PUT", fault)
}

export function deleteFault(id: string): Promise<void> {
  return request<void>(`/faults/${encodeURIComponent(id)}`, "DELETE")
}

// Deletes by owner, or every fault with `all: "true"`.
export async function deleteFaults(filter: { owner: string } | { all: "true" }): Promise<number> {
  const result = await request<{ deleted: number }>(`/faults?${new URLSearchParams(filter)}`, "DELETE")
  return result.deleted
}

export function getCache(): Promise<CachedAnswer[]> {
  return request<CachedAnswer[]>("/cache")
}

// Drops the cached answers matching every given filter; with none, all of them.
export async function deleteCache(filter: { name?: string; type?: string } = {}): Promise<number> {
  const params = new URLSearchParams(filter as Record<string, string>).toString()
  const result = await request<{ deleted: number }>(
    params ? `/cache?${params}` : "/cache",
    "DELETE",
  )
  return result.deleted
}

export function getQueries(after?: number): Promise<QueryEntry[]> {
  return request<QueryEntry[]>(after === undefined ? "/queries" : `/queries?after=${after}`)
}

export async function clearQueries(): Promise<number> {
  const result = await request<{ deleted: number }>("/queries", "DELETE")
  return result.deleted
}

// /healthz answers 503 with a status body when the DNS thread has stopped.
export async function getHealth(): Promise<Health> {
  const response = await fetch("/healthz", { headers: { Accept: "application/json" } })
  return response.json() as Promise<Health>
}
