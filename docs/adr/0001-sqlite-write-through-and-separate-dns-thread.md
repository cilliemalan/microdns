# SQLite write-through store, in-memory index, DNS on its own thread

Records persist in SQLite (`MICRODNS_DB`; an in-memory SQLite database when unset, so there is one code path). DNS queries are answered from an in-memory index guarded by a `std::shared_mutex`, never from SQLite directly. Every API write commits to SQLite first and then updates the index. The HTTP API runs on the uWebSockets event loop. SQLite is only ever touched by one thread at a time: the starting thread opens the database and loads the index before the servers start, and from then on only the HTTP thread uses it. DNS runs on its own epoll thread serving UDP and TCP.

## Considered Options

- **Serve DNS from the uWebSockets loop** via uSockets' UDP API: rejected because that API is less mature and uSockets offers no plain-TCP DNS framing, which would tie the DNS core to uWS internals.
- **Query SQLite on every DNS lookup**: rejected because it puts disk I/O and SQLite locking on the query hot path and couples the DNS thread to the database.
- **In-memory only, no persistence**: rejected because records must survive restarts.

## Consequences

The index and the database must stay consistent: on startup the index is rebuilt from SQLite, and a write that fails to commit must not reach the index.
