# Agate search-plugin API v1

This document describes the search-plugin side of the Agate plugin ABI: the C
entry points (see `agate_plugin.h`) and the JSON message protocol carried over
the host process's stdin/stdout.

A search plugin is a **long-lived service**. Agate starts exactly one host
process per plugin for the whole session:

```
agate --plugin-host serve <library> --config <plugin.toml> --data-dir <index dir>
```

The host loads the library, calls `agate_plugin_search_v1`, then `start`, and
from then on pumps frames:

```
application --(stdin)--> host --handle()--> plugin
application <--(stdout)- host <-emit()---- plugin
```

The library is never loaded into the application process.

> This document describes the search-plugin **API** and no particular implementation of it: an implementation, its configuration and any external service addresses are not part of the public documentation.

## Framing

A frame is a `u32` big-endian length followed by exactly one UTF-8 JSON object
(up to `SEARCH_FRAME_MAX_BYTES` = 4 MiB).

- **Frame error** (only): `len == 0`, `len > SEARCH_FRAME_MAX_BYTES`, or a
  truncated body. The stream cannot be re-synchronised; the host is closed.
- **Invalid message**: not JSON, not an object, or a plugin frame above
  `SEARCH_PLUGIN_FRAME_MAX_BYTES` (1 MiB). The connection stays intact, the frame
  is dropped and counted; the host is restarted when too many arrive within a
  minute.

Every message carries `"src"`: `"app"` (application → plugin), `"plugin"`
(plugin → application), or `"host"` (pump control: `ping` → `pong`,
`shutdown` → `stopped`; never delivered to the plugin).

Application requests carry `"req": <u64>` (monotonic per host session). Replies
and events echo it when they belong to a request. An unknown `type` is ignored
by the receiver (version compatibility); unknown fields are ignored too.

## Application → plugin

| `index` | one document: `doc { doc_id, group, prio, path, name, media, size }` |
|---|---|
| `search` | `query`, `limit_groups`, `hits_per_group`, `boxes`, `refine` |
| `cancel` | `target: <search req>` |
| `forget` | `docs: [{ doc_id, group }]` (≤ 500) |
| `update` | `docs: [{ doc_id, group, prio }]` (≤ 500) |
| `status` | a snapshot request |
| `rebuild` | drop and rebuild the index |

`index.doc`:

- `doc_id` and `group` are **opaque strings assigned by the application**; the
  plugin must return them unchanged (echo). The application assigns `doc_id` =
  64 lowercase hex characters (the version manifest hash) and `group` =
  `<32 hex area>.<32 hex file>`.
- `prio` is 0 (current), 1 (pinned) or 2 (history).
- `path` is a read-only UTF-8 path to a temporary copy of the version content;
  it is valid until the terminal reply to that request. The plugin must read the
  file before replying.
- `name` is the original file name, `media` a media type from `accept`, `size`
  the byte length.

Repeating `index` for the same `(doc_id, group)` is idempotent: it replaces the
previous content.

`search`: `query` is 2..256 trimmed characters; `limit_groups` is 1..50;
`hits_per_group` is 1..8; `boxes` asks whether page rectangles are wanted.
`refine` is optional and defaults to `true`: it tells whether the refinement
phase may run. With `refine: false` the plugin sends the `fast` page and then
immediately the `final` page with the **same groups**, then `done` — no LLM
call, no rerank and no embedding request beyond the one for the query. The
application sends `refine: false` for the intermediate searches it issues while
the user is still typing.

## Plugin → application

| `ready` | `generation`, `indexed_docs`, `passages`, `index_bytes`, `dim`, `data_destinations[]` |
|---|---|
| `unconfigured` | `missing[]`, `message` |
| `indexed` | `req`, `doc_id`, `group`, `ok`, `pages`, `passages`, `error?` |
| `results` | `req`, `phase` (`fast`/`final`), `partial`, `groups[]` |
| `done` | `req`, `took_ms` |
| `failed` | `req`, `error { code, message }` |
| `cancelled` | `req` |
| `forgotten` | `req`, `docs`, `locations`, `passages`, `embeddings` |
| `updated` | `req` |
| `rebuilt` | `req`, `generation` |
| `status` | `req`, `state`, `indexed_docs`, `pending_docs`, `failed_docs`, `last_error?`, `data_destinations[]`, `unconfigured[]`, `index_bytes`, `generation` |
| `progress` | `indexed_docs`, `pending_docs`, `failed_docs` |
| `log` | `level` (`info`/`warn`/`error`), `message` |

`ready` is emitted once per host start, after the index is open.
`unconfigured` means the plugin cannot search until its configuration is fixed.

`error.code` is one of `extract`, `password`, `unsupported`, `quota`, `network`,
`config`, `internal`, `cancelled`. The application retries `network` and `quota`;
other `index` failures are not retried.

`progress` is an event (at most once per second); `log` is an event (at most
five per second). The application never copies a plugin `log` message into its
own log: it only counts lines per level.

## Result group contract

A result is a group per file:

```json
{"group":"<file group key>","score":0.87,"hits":[
  {"doc_id":"<version>","prio":0,"page":3,"score":0.87,
   "snippet":[{"t":"Tests were run ","b":false},{"t":"on the DP-1000 deaerator","b":true},{"t":" …","b":false}],
   "boxes":[{"x0":0.12,"y0":0.40,"x1":0.55,"y1":0.43}],
   "why":"the deaerator test report was found"}]}
```

- `score` is a descending relevance value (0..1) used only for ordering; the UI
  never shows the number.
- `hits[]` are the file's hits, best first; `page` ≥ 1; `prio` echoes the last
  known version priority.
- `snippet[]` is 1..24 pre-split segments, at most 320 characters in total;
  `b: true` marks the matched phrase. Segments are sent ready-made (no shared
  offsets, no byte/char/UTF-16 ambiguity). The text is data, never markup.
- `boxes[]` is 0..64 rectangles in **normalized coordinates of the displayed
  page**: `[x0,y0,x1,y1]` in `[0,1]`, origin top-left, y down, `/Rotate`
  applied. One rectangle per matched line. Omitted when no geometry exists.
- `why` is an optional explanation, at most 200 characters.
- At most `limit_groups` groups and `hits_per_group` hits per group; groups are
  ordered by `score`.
- `partial: true` marks an incomplete page (e.g. the embedding service is down).

## Terminality

Every `search.req` has exactly one terminal: `done`, `failed` or `cancelled`.
After the terminal there are no messages with that `req`. `cancel(target)` for an
unknown or finished `req` is ignored without a reply. The application closes a
request at its own deadline if no terminal arrives.

`search` produces `results` (one per phase, at most), then the terminal. `fast`
is the first page; `final` replaces it. A plugin without two phases may send a
single `final` page.

A plugin may answer `final` with the same groups as `fast`, without running its
refinement, when the query cannot benefit from one. A reasonable rule
is a **trivial query**: fewer than 2 meaningful tokens (after
normalisation and stop-word removal), no date range and no compound token such
as `ДП-1000`. The `fast` page is still a full search; only the refinement is
skipped.

## Forgetting documents

`forget` is a physical purge, finished before `forgotten` is emitted:

- The locations and the document rows of the named documents are removed, then
  every passage left without a location — whatever its state was — with its
  text, geometry, embedding and lexical entry. A passage shared with a document
  that is still indexed survives until its last document is forgotten.
- `forgotten` reports the removed rows: `docs`, `locations`, `passages` and
  `embeddings`. Forgetting an unknown document is answered with zero counters;
  repeating a `forget` removes nothing.
- After `forgotten` no search returns the forgotten documents, and `status`
  reports the reduced counts and `index_bytes`.
- A removed vector never reaches a result (it is filtered at once). It leaves
  the vector graph through a rebuild that the plugin runs in the background
  once its share of dead nodes reaches the plugin's configured ratio.

## ABI rules

- Create the runtime only in `start`; keep the service in
  `static SERVICE: Mutex<Option<Service>>` and take it in `shutdown`.
- `shutdown` must return within `AGATE_SEARCH_SHUTDOWN_MS` (5000 ms) and call
  `Runtime::shutdown_timeout(AGATE_SEARCH_SHUTDOWN_MS - 500)` from any thread
  (`Runtime` is `Send + Sync`). After it returns, no `emit` call is in flight.
- Never call `block_on` inside a Tokio worker (it panics); use `Runtime::spawn`
  or `spawn_blocking`.
- The host does **not** unload the library after `shutdown` (plugin threads may
  still be alive; `FreeLibrary` then is UB). The process simply exits.
- Wrap every exported call in `catch_unwind(AssertUnwindSafe(..))`; a plugin
  panic is a rejection, never a host crash.
- The plugin owns only its own index files under `data_dir`; never load foreign
  files (untrusted index files can allocate unbounded memory).

## Minimal plugin (Rust)

```rust
use std::ffi::{c_char, c_void, CStr, CString};

#[repr(C)]
pub struct Host { user: *mut c_void, emit: unsafe extern "system" fn(*mut c_void, *const u8, usize) -> i32 }

#[repr(C)]
pub struct Plugin {
    abi_version: u32,
    id: *const c_char,
    name: *const c_char,
    version: *const c_char,
    accept_count: u32,
    accept: *const *const c_char,
    start: Option<unsafe extern "system" fn(*const Host, *const c_char, *const c_char, *mut c_char, usize) -> i32>,
    handle: Option<unsafe extern "system" fn(*const u8, usize, *mut c_char, usize) -> i32>,
    shutdown: Option<unsafe extern "system" fn()>,
}

static ACCEPT: [*const c_char; 1] = [c"application/pdf".as_ptr()];

unsafe extern "system" fn start(_host: *const Host, _config: *const c_char, _data: *const c_char, _err: *mut c_char, _cap: usize) -> i32 { 0 }
unsafe extern "system" fn handle(_msg: *const u8, _len: usize, _err: *mut c_char, _cap: usize) -> i32 { 0 }
unsafe extern "system" fn shutdown() {}

static DESCRIPTOR: Plugin = Plugin {
    abi_version: 1,
    id: c"example.search".as_ptr(),
    name: c"Example search".as_ptr(),
    version: c"1.0.0".as_ptr(),
    accept_count: 1,
    accept: ACCEPT.as_ptr(),
    start: Some(start),
    handle: Some(handle),
    shutdown: Some(shutdown),
};

#[unsafe(no_mangle)]
pub extern "system" fn agate_plugin_search_v1() -> *const Plugin { &DESCRIPTOR }
```
