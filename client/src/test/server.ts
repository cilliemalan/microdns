import { vi } from "vitest"

import type {
  CachedAnswer,
  DnsRecord,
  Fault,
  Health,
  NewRecord,
  QueryEntry,
  RecordType,
  Zone,
} from "../api.ts"
import { recordTypes } from "../api.ts"

// The live state of a fake microdns. The object passed to fakeServer is the
// state itself: tests may read or change it at any time, and the fake changes
// it as requests arrive.
export interface FakeServer {
  key?: string
  // Fields of GET /healthz; status 503 when `status` is not "ok".
  health?: Partial<Health>
  records?: DnsRecord[]
  zones?: Zone[]
  faults?: Fault[]
  queries?: QueryEntry[]
  // `remaining` is ignored: it is worked out from `cached`, `ttl` and the clock.
  cache?: CachedAnswer[]
  // Path prefixes (such as "/zones") whose API requests fail with 500.
  fail?: string[]
}

export interface Seen {
  method: string
  path: string
  authorization: string | null
  body?: unknown
}

export const started = "2026-12-09T10:00:00.000Z"

export function health(server: FakeServer): Health {
  return {
    status: "ok",
    started,
    upstreams: ["1.1.1.1:53"],
    cache_size: 10000,
    query_log_size: 1000,
    ...server.health,
  }
}

function json(status: number, body?: unknown): Response {
  if (body === undefined) {
    return new Response(null, { status })
  }
  return new Response(JSON.stringify(body), {
    status,
    headers: { "Content-Type": "application/json" },
  })
}

function error(status: number, message: string): Response {
  return json(status, { error: message })
}

class HttpError extends Error {
  readonly status: number

  constructor(status: number, message: string) {
    super(message)
    this.status = status
  }
}

export function normalise(name: string): string {
  const lower = name.toLowerCase()
  return lower.endsWith(".") && lower !== "." ? lower.slice(0, -1) : lower
}

const label = "[a-z0-9_]([a-z0-9_-]{0,61}[a-z0-9_])?"
const namePattern = new RegExp(`^(\\*\\.)?(${label}\\.)*${label}$`)
const plainNamePattern = new RegExp(`^(${label}\\.)*${label}$`)

function validName(name: string, wildcard: boolean): boolean {
  return name.length <= 253 && (wildcard ? namePattern : plainNamePattern).test(name)
}

const fields: Record<RecordType, string[]> = {
  A: ["address"],
  AAAA: ["address"],
  CNAME: ["target"],
  PTR: ["target"],
  TXT: ["text"],
  MX: ["preference", "exchange"],
  SRV: ["priority", "weight", "port", "target"],
  TLSA: ["usage", "selector", "matching_type", "data"],
}

function u8(value: unknown, field: string): number {
  if (!Number.isInteger(value) || (value as number) < 0 || (value as number) > 255) {
    throw new HttpError(400, `${field} must be an integer 0-255`)
  }
  return value as number
}

function u16(value: unknown, field: string): number {
  if (!Number.isInteger(value) || (value as number) < 0 || (value as number) > 65535) {
    throw new HttpError(400, `${field} must be an integer 0-65535`)
  }
  return value as number
}

function target(value: unknown, field: string, root: boolean): string {
  if (typeof value !== "string") {
    throw new HttpError(400, `${field} must be a string`)
  }
  const name = normalise(value)
  if (!(root && name === ".") && !validName(name, false)) {
    throw new HttpError(400, `invalid ${field}`)
  }
  return name
}

// Checks one record object roughly as microdns does (v1 §3.1, v2 §3.1).
function parseRecord(input: unknown): NewRecord & { ttl: number } {
  if (typeof input !== "object" || input === null || Array.isArray(input)) {
    throw new HttpError(400, "a record must be an object")
  }
  const body = input as Record<string, unknown>
  if (typeof body.name !== "string" || !validName(normalise(body.name), true)) {
    throw new HttpError(400, "invalid name")
  }
  const type = typeof body.type === "string" ? body.type.toUpperCase() : ""
  if (!(recordTypes as readonly string[]).includes(type)) {
    throw new HttpError(400, "unsupported type")
  }
  const allowed = new Set(["id", "name", "type", "ttl", "owner", ...fields[type as RecordType]])
  for (const key of Object.keys(body)) {
    if (!allowed.has(key)) {
      throw new HttpError(400, `unexpected field ${key}`)
    }
  }
  for (const field of fields[type as RecordType]) {
    if (!(field in body)) {
      throw new HttpError(400, `missing field ${field}`)
    }
  }
  const ttl = body.ttl ?? 0
  if (!Number.isInteger(ttl) || (ttl as number) < 0 || (ttl as number) > 2147483647) {
    throw new HttpError(400, "ttl must be an integer 0-2147483647")
  }
  const owner = body.owner ?? undefined
  if (owner !== undefined && (typeof owner !== "string" || owner.length < 1 || owner.length > 255)) {
    throw new HttpError(400, "owner must be 1-255 characters")
  }
  const base = { name: normalise(body.name), ttl: ttl as number, ...(owner ? { owner } : {}) }
  switch (type as RecordType) {
    case "A":
      if (typeof body.address !== "string" || !/^(\d{1,3})(\.\d{1,3}){3}$/.test(body.address) ||
        body.address.split(".").some((part) => Number(part) > 255)) {
        throw new HttpError(400, "invalid IPv4 address")
      }
      return { ...base, type: "A", address: body.address }
    case "AAAA":
      if (typeof body.address !== "string" || !/^[0-9a-fA-F:.]*:[0-9a-fA-F:.]*$/.test(body.address)) {
        throw new HttpError(400, "invalid IPv6 address")
      }
      return { ...base, type: "AAAA", address: body.address.toLowerCase() }
    case "CNAME":
    case "PTR":
      return { ...base, type: type as "CNAME" | "PTR", target: target(body.target, "target", false) }
    case "TXT":
      if (typeof body.text !== "string" || new TextEncoder().encode(body.text).length > 4096) {
        throw new HttpError(400, "text must be a string of at most 4096 bytes")
      }
      return { ...base, type: "TXT", text: body.text }
    case "MX":
      return {
        ...base,
        type: "MX",
        preference: u16(body.preference, "preference"),
        exchange: target(body.exchange, "exchange", true),
      }
    case "SRV":
      return {
        ...base,
        type: "SRV",
        priority: u16(body.priority, "priority"),
        weight: u16(body.weight, "weight"),
        port: u16(body.port, "port"),
        target: target(body.target, "target", true),
      }
    case "TLSA":
      if (typeof body.data !== "string" || !/^([0-9a-fA-F]{2}){1,4096}$/.test(body.data)) {
        throw new HttpError(400, "TLSA data must be 1-4096 bytes of hex")
      }
      return {
        ...base,
        type: "TLSA",
        usage: u8(body.usage, "usage"),
        selector: u8(body.selector, "selector"),
        matching_type: u8(body.matching_type, "matching_type"),
        data: body.data.toLowerCase(),
      }
  }
}

function data(record: NewRecord): string {
  return JSON.stringify(fields[record.type].map((field) => record[field as keyof NewRecord]))
}

function duplicate(a: NewRecord, b: NewRecord): boolean {
  return a.name === b.name && a.type === b.type && a.owner === b.owner && data(a) === data(b)
}

// The CNAME rules (v1 §3.3) over a whole record list.
function checkCnames(records: NewRecord[]): void {
  const byName = new Map<string, NewRecord[]>()
  for (const record of records) {
    byName.set(record.name, [...(byName.get(record.name) ?? []), record])
  }
  for (const [name, set] of byName) {
    const cnames = set.filter((record) => record.type === "CNAME")
    if (cnames.length === 0) {
      continue
    }
    if (cnames.length !== set.length) {
      throw new HttpError(409, `a CNAME at ${name} cannot coexist with other records`)
    }
    if (new Set(cnames.map(data)).size > 1) {
      throw new HttpError(409, `the CNAMEs at ${name} must have the same target`)
    }
  }
}

function parent(name: string): string | undefined {
  const dot = name.indexOf(".")
  return dot < 0 ? undefined : name.slice(dot + 1)
}

function atOrBelow(name: string, top: string): boolean {
  return name === top || name.endsWith(`.${top}`)
}

// Drops the cached answers a new record shadows (v3 §3.3).
function shadowRecord(server: FakeServer, name: string, before: DnsRecord[]): void {
  const shadowed = new Set([name])
  for (let up = parent(name); up !== undefined; up = parent(up)) {
    if (!before.some((record) => atOrBelow(record.name, up!))) {
      shadowed.add(up)
    }
  }
  const wildcardParent = name.startsWith("*.") ? name.slice(2) : undefined
  server.cache = server.cache!.filter(
    (answer) =>
      !shadowed.has(answer.name) &&
      !(wildcardParent !== undefined && answer.name.endsWith(`.${wildcardParent}`)),
  )
}

function remaining(answer: CachedAnswer): number {
  return answer.ttl - Math.floor((Date.now() - Date.parse(answer.cached)) / 1000)
}

function compare(a: string, b: string): number {
  return a < b ? -1 : a > b ? 1 : 0
}

function parseFault(body: unknown): Fault {
  const input = (body ?? {}) as Record<string, unknown>
  if (typeof input.name !== "string" || !validName(normalise(input.name), false)) {
    throw new HttpError(400, "invalid name")
  }
  if (input.action !== "servfail" && input.action !== "drop") {
    throw new HttpError(400, "action: must be 'servfail' or 'drop'")
  }
  const type = typeof input.type === "string" ? input.type.toUpperCase() : undefined
  const owner = typeof input.owner === "string" ? input.owner : undefined
  return {
    id: "",
    name: normalise(input.name),
    ...(type ? { type } : {}),
    action: input.action,
    ...(owner ? { owner } : {}),
  }
}

// As the server sorts them: by name, then the fault without a type, then by type.
function sortFaults(faults: Fault[]): Fault[] {
  return faults.sort(
    (a, b) =>
      compare(a.name, b.name) || (a.type === undefined ? -1 : b.type === undefined ? 1 : compare(a.type, b.type)),
  )
}

let nextId = 1

function handle(server: FakeServer, method: string, url: URL, body: unknown): Response {
  const path = url.pathname
  const query = url.searchParams
  const records = server.records!

  if (server.fail?.some((prefix) => path.startsWith(prefix))) {
    return error(500, "internal error")
  }

  if (path === "/records") {
    const name = query.has("name") ? normalise(query.get("name")!) : undefined
    const type = query.get("type")?.toUpperCase() ?? undefined
    const owner = query.get("owner") ?? undefined
    if (type !== undefined && !(recordTypes as readonly string[]).includes(type)) {
      throw new HttpError(400, "unsupported type")
    }
    const matches = (record: DnsRecord) =>
      (name === undefined || record.name === name) &&
      (type === undefined || record.type === type) &&
      (owner === undefined || record.owner === owner)

    if (method === "GET") {
      return json(200, records.filter(matches))
    }
    if (method === "POST") {
      const many = Array.isArray(body)
      const parsed = (many ? (body as unknown[]) : [body]).map(parseRecord)
      const stored: DnsRecord[] = []
      const added: DnsRecord[] = []
      for (const record of parsed) {
        const existing = [...records, ...added].find((other) => duplicate(other, record))
        if (existing) {
          stored.push(existing)
          continue
        }
        const created = { ...record, id: String(nextId++) } as DnsRecord
        added.push(created)
        stored.push(created)
      }
      checkCnames([...records, ...added])
      for (const record of added) {
        shadowRecord(server, record.name, records)
        records.push(record)
      }
      return json(added.length > 0 ? 201 : 200, many ? stored : stored[0])
    }
    if (method === "DELETE") {
      const all = query.get("all")
      if (all !== null && (all !== "true" || name !== undefined || type !== undefined || owner !== undefined)) {
        throw new HttpError(400, "all=true cannot be combined with filters")
      }
      if (all === null && name === undefined && type === undefined && owner === undefined) {
        throw new HttpError(400, "a filter or all=true is required")
      }
      const kept = records.filter((record) => all === null && !matches(record))
      const deleted = records.length - kept.length
      records.splice(0, records.length, ...kept)
      return json(200, { deleted })
    }
    return error(405, "method not allowed")
  }

  const recordPath = /^\/records\/([^/]+)$/.exec(path)
  if (recordPath) {
    const index = records.findIndex((record) => record.id === recordPath[1])
    if (method === "GET") {
      return index < 0 ? error(404, "no such record") : json(200, records[index])
    }
    if (method === "DELETE") {
      if (index < 0) {
        return error(404, "no such record")
      }
      records.splice(index, 1)
      return json(204)
    }
    if (method === "PUT") {
      const record = parseRecord(body)
      if (index < 0) {
        return error(404, "no such record")
      }
      const old = records[index]
      if (record.name !== old.name || record.type !== old.type) {
        throw new HttpError(400, "name and type must equal the stored record's")
      }
      const updated = { ...record, id: old.id } as DnsRecord
      const others = records.filter((_, i) => i !== index)
      if (others.some((other) => duplicate(other, updated))) {
        throw new HttpError(409, "an equal record already exists")
      }
      checkCnames([...others, updated])
      shadowRecord(server, updated.name, records)
      records[index] = updated
      return json(200, updated)
    }
    return error(405, "method not allowed")
  }

  if (path === "/zones") {
    if (method !== "GET") {
      return error(405, "method not allowed")
    }
    return json(200, [...server.zones!].sort((a, b) => compare(a.name, b.name)))
  }

  const zonePath = /^\/zones\/([^/]+)$/.exec(path)
  if (zonePath) {
    const name = normalise(decodeURIComponent(zonePath[1]))
    const zones = server.zones!
    const index = zones.findIndex((zone) => zone.name === name)
    if (method === "PUT") {
      if (!validName(name, false)) {
        throw new HttpError(400, "invalid zone name")
      }
      server.cache = server.cache!.filter((answer) => !atOrBelow(answer.name, name))
      if (index >= 0) {
        return json(200, zones[index])
      }
      const zone: Zone = { name, source: "api" }
      zones.push(zone)
      return json(201, zone)
    }
    if (method === "DELETE") {
      if (index < 0) {
        return error(404, "no such zone")
      }
      if (zones[index].source === "config") {
        return error(409, "config zones cannot be deleted")
      }
      zones.splice(index, 1)
      return json(204)
    }
    return error(405, "method not allowed")
  }

  if (path === "/faults") {
    const faults = server.faults!
    if (method === "GET") {
      return json(200, faults)
    }
    if (method === "POST") {
      const fault = parseFault(body)
      fault.id = String(nextId++)
      const kept = faults.filter((other) => other.name !== fault.name || other.type !== fault.type)
      server.faults = sortFaults([...kept, fault])
      return json(201, fault)
    }
    if (method === "DELETE") {
      const owner = query.get("owner")
      const all = query.get("all")
      if ((owner === null) === (all !== "true")) {
        throw new HttpError(400, "DELETE /faults takes either 'owner' or all=true")
      }
      const kept = faults.filter((fault) => owner !== null && fault.owner !== owner)
      server.faults = kept
      return json(200, { deleted: faults.length - kept.length })
    }
    return error(405, "method not allowed")
  }

  const faultPath = /^\/faults\/([^/]+)$/.exec(path)
  if (faultPath) {
    const index = server.faults!.findIndex((fault) => fault.id === faultPath[1])
    if (method === "PUT") {
      const fault = { ...parseFault(body), id: faultPath[1] }
      if (index < 0) {
        return error(404, "fault not found")
      }
      if (server.faults!.some((other, i) => i !== index && other.name === fault.name && other.type === fault.type)) {
        return error(409, "another fault has this name and type")
      }
      server.faults = sortFaults(server.faults!.map((other, i) => (i === index ? fault : other)))
      return json(200, fault)
    }
    if (method !== "DELETE") {
      return error(405, "method not allowed")
    }
    if (index < 0) {
      return error(404, "fault not found")
    }
    server.faults!.splice(index, 1)
    return json(204)
  }

  if (path === "/queries") {
    if (health(server).query_log_size === 0) {
      return error(404, "the query log is disabled")
    }
    const queries = server.queries!
    if (method === "GET") {
      const after = Number(query.get("after") ?? -Infinity)
      const name = query.has("name") ? normalise(query.get("name")!) : undefined
      const type = query.get("type")?.toUpperCase() ?? undefined
      return json(
        200,
        queries.filter(
          (entry) =>
            entry.seq > after &&
            (name === undefined || entry.name === name) &&
            (type === undefined || entry.type === type),
        ),
      )
    }
    if (method === "DELETE") {
      const deleted = queries.length
      queries.splice(0)
      return json(200, { deleted })
    }
    return error(405, "method not allowed")
  }

  if (path === "/cache") {
    if (health(server).cache_size === 0) {
      return error(404, "the cache is disabled")
    }
    server.cache = server.cache!.filter((answer) => remaining(answer) > 0)
    const name = query.has("name") ? normalise(query.get("name")!) : undefined
    const type = query.get("type")?.toUpperCase() ?? undefined
    const matches = (answer: CachedAnswer) =>
      (name === undefined || answer.name === name) && (type === undefined || answer.type === type)
    if (method === "GET") {
      return json(
        200,
        server.cache
          .filter(matches)
          .sort((a, b) => compare(a.name, b.name) || compare(a.type, b.type))
          .map((answer) => ({ ...answer, remaining: remaining(answer) })),
      )
    }
    if (method === "DELETE") {
      const kept = server.cache.filter((answer) => !matches(answer))
      const deleted = server.cache.length - kept.length
      server.cache = kept
      return json(200, { deleted })
    }
    return error(405, "method not allowed")
  }

  return error(404, "not found")
}

// Answers like microdns: /healthz is open, the rest needs `key` when it's set.
export function fakeServer(server: FakeServer): Seen[] {
  server.records ??= []
  server.zones ??= []
  server.faults ??= []
  server.queries ??= []
  server.cache ??= []
  const seen: Seen[] = []
  vi.stubGlobal(
    "fetch",
    vi.fn(async (input: RequestInfo | URL, init?: RequestInit) => {
      const path = String(input)
      const url = new URL(path, "http://microdns.test")
      const method = (init?.method ?? "GET").toUpperCase()
      const authorization = new Headers(init?.headers).get("Authorization")
      let body: unknown
      if (typeof init?.body === "string") {
        try {
          body = JSON.parse(init.body)
        } catch {
          seen.push({ method, path, authorization })
          return error(400, "invalid JSON")
        }
      }
      seen.push({ method, path, authorization, ...(body === undefined ? {} : { body }) })

      if (url.pathname === "/healthz") {
        const current = health(server)
        return json(current.status === "ok" ? 200 : 503, current)
      }
      if (server.key !== undefined && authorization !== `Bearer ${server.key}`) {
        return error(401, "missing or invalid API key")
      }
      try {
        return handle(server, method, url, body)
      } catch (failure) {
        if (failure instanceof HttpError) {
          return error(failure.status, failure.message)
        }
        throw failure
      }
    }),
  )
  return seen
}
