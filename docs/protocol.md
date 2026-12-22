# Wire protocol reference

This document specifies the HTTP and serial contracts between upstream Magpie, `magpie-adapter`, and the ESP8266 display firmware.

## Transport summary

| Link | Producer | Consumer | Cadence and framing | Authentication |
| :--- | :--- | :--- | :--- | :--- |
| Upstream API | Magpie | `magpie-adapter` | Poll every `--interval` (`1s` to `24h`, default `5s`), 10 s timeout, JSON up to 2 MiB | `Authorization: Bearer <api-key>` |
| LAN snapshot | `magpie-adapter` (`--listen`) | ESP8266 firmware | `GET /snapshot` over HTTP/1.0 every 2000 ms, 3000 ms timeout, v3 NDJSON (`<= 768` bytes) | `Authorization: Bearer <display-token>` |
| LAN details | `magpie-adapter` (`--listen`) | ESP8266 firmware | `GET /details` over HTTP/1.0 every 4000 ms, 3000 ms timeout, JSON (`<= 3072` bytes on device) | `Authorization: Bearer <display-token>` |
| USB fallback | `magpie-adapter` (`--port`) | ESP8266 firmware | UART `115200 8N1`, v1 NDJSON pushed every `--interval` (`<= 768` bytes) | Physical USB link |

## Upstream Magpie API contract

`magpie-adapter` validates `--url` before polling:

- The URL must be an origin without user credentials, path, query string, or fragment.
- HTTPS is accepted for any host.
- Plain HTTP is accepted on loopback (`127.0.0.1`, `localhost`, `::1`) by default, and on non-loopback hosts only when `--allow-insecure-http` is set.
- HTTP redirects are not followed. Any non-`200` status code, response body larger than `2097152` bytes (2 MiB), or trailing bytes after the root JSON object fails the acquisition.

### `GET /v1/magpie/usage?period=today`

`magpie-adapter` sends `Accept: application/json` and `Authorization: Bearer <api-key>`.

| JSON field | Type | Required | Validation and conversion |
| :--- | :--- | :--- | :--- |
| `period` | `string` | Yes | Must equal `"today"`. |
| `calls` | `uint64` | Yes | Non-null integer. Maps to frame `calls`. |
| `errors` | `uint64` | Yes | Non-null integer, `errors <= calls`. Maps to frame `errors`. |
| `input` | `uint64` | Yes | Non-null integer. Maps to frame `input`. |
| `output` | `uint64` | Yes | Non-null integer. Maps to frame `output`. |
| `cache_read` | `uint64` | Yes | Non-null integer. Maps to frame `cache`. |
| `reasoning` | `uint64` | Yes | Non-null integer. Maps to frame `reason`. |
| `ttft_ms` | `uint64` | Yes | Cumulative TTFT in ms. Must be `0` when `timed == 0`. `ttft_ms / timed` must fit `uint32` and maps to `ttft`. |
| `timed` | `uint64` | Yes | Non-null integer, `timed <= calls`. Maps to v3 `timed`. |
| `cost` | `float64` | No | Finite, `0 <= cost < UINT64_MAX / 1e6`. Converted to `cost_usd_micros = uint64(cost * 1e6)`. |
| `retried` | `uint64` | No | Defaults to `0`. Maps to v3 `retries`. |
| `sessionCount` | `uint64` | No | Defaults to `0`. Maps to v3 `sessions`. |
| `unpriced` | `uint64` | No | Defaults to `0`. Maps to v3 `unpriced`. |
| `decode_ms` | `uint64` | No | Cumulative decode duration in ms. When `decode_ms > 0`, `speed_tenths = uint32(decode_out * 10000 / decode_ms)`. |
| `decode_out` | `uint64` | No | Decoded output tokens paired with `decode_ms`. |
| `agents` | `array` | No | Objects `{id, name, calls}`. Entries with `calls > 0` sort descending by `calls` (stable) and cap at 6 rows. |
| `models` | `array` | No | Objects `{id, name, provider, calls}`. Calls sum per `provider` to order `/details` provider rows. |

### `GET /v1/magpie/quotas`

`magpie-adapter` reads `{"data": [...]}` where `data` must be a non-null JSON array of provider objects:

| Provider or window field | Type | Rules |
| :--- | :--- | :--- |
| `data[].provider` | `string` | Primary provider identifier. Falls back to `data[].name` for snapshot `scope`. |
| `data[].stale` | `bool` | Providers with `stale == true` are skipped. |
| `data[].error` | `string` | Providers with non-empty `error` are skipped. |
| `data[].balance` | `string` | Fallback balance when `windows` has no match. Accepted forms are `"$<n>"`, `"<n> USD"`, or `"<n> credits"` with case-insensitive units and finite `n >= 0`. Formats as `"<n.nn> <UNIT> left"` up to `40` bytes. |
| `data[].windows[].name` | `string` | Window identifier appended to provider scope. |
| `data[].windows[].unlimited` | `bool` | Skipped in `/details` and static selection. Eligible as `"Unlimited"` during `--listen` rotation. |
| `data[].windows[].unit` | `string` | `""`, `"%"`, or `"percent"` selects percentage validation. `"usd"` or `"credits"` (case-insensitive) selects balance validation. |
| `data[].windows[].remaining`, `used` | `float64` | Percentage windows require finite values in `0..100` with `abs(remaining + used - 100) <= 0.1`. Snapshot `quota` formats as `"<remaining.1f>% left"`. |
| `data[].windows[].amount`, `limit` | `float64` | Currency and credit windows require finite values with `0 <= amount <= limit`. Snapshot `quota` formats as `"<(limit-amount).2f> <UNIT> left"` up to `40` bytes. |

#### Quota selection and display-mode rotation

- **Serial and stdout mode (`--listen` empty).** Selects the valid percentage window with the lowest `remaining` value, falling back to the first valid currency or credit balance, or `"--"` when `data` is empty. Fails the acquisition if `quotas` errors or contains no usable reading.
- **LAN display mode (`--listen` set).** Rotates across usable windows, holding each raw provider and window identity for `3` acquisitions while recomputing its live value on every poll. Non-zero windows precede exhausted `0.0%` or `0.00` windows. If `/v1/magpie/quotas` fails or yields no usable window, the usage snapshot still publishes with `quota` set to `"Unavailable"`.

#### Label sanitization

Before any upstream string enters `scope` or `/details`, `SafeDisplayName` replaces the string with a generic fallback (`"Provider"`, `"Quota"`, `"Agent"`, or `"quota"`) if it contains `/`, `\`, `@`, `http://`, `https://`, `sk-`, `api_key`, `api-key`, `apikey`, `token`, an IPv4 literal, or a hex substring of 24 or more characters. `ASCIILabel` replaces bytes outside `0x20..0x7E` with `?`, truncates to the field byte limit, trims whitespace, and substitutes `"--"` when empty.

## LAN HTTP `GET /snapshot` (v3 wire contract)

### HTTP behavior

- **Request.** `GET /snapshot HTTP/1.0` with `Authorization: Bearer <display-token>`. Token comparison runs in constant time.
- **Response headers.** `Content-Type: application/x-ndjson` and `Cache-Control: no-store`.
- **Status codes.**
  - `200 OK` returns one v3 NDJSON frame of at most `768` bytes including the trailing `\n`. Each accepted poll increments the HTTP sequence counter `seq` and computes `age` in seconds since the last `ok == true` acquisition.
  - `401 Unauthorized` indicates a missing or mismatched Bearer token.
  - `404 Not Found` indicates a path other than `/snapshot` or `/details`.
  - `405 Method Not Allowed` indicates an HTTP method other than `GET`.
  - `503 Service Unavailable` indicates that no upstream acquisition has finished since adapter startup.
  - `500 Internal Server Error` indicates that frame encoding failed.

### Frame syntax and 19-field v3 schema

The firmware parser (`firmware/include/magpie/protocol.h`) enforces a strict subset of JSON before invoking `ArduinoJson`:

1. Every frame is one flat JSON object terminated by `\n`, with total length `<= 768` bytes (`< 768` bytes excluding `\n`).
2. Values must be quoted printable-ASCII strings (`0x20..0x7E`), `true`, `false`, or unsigned base-10 integers without leading zeros. Floating-point numbers, negative numbers, `null`, nested objects, arrays, and trailing characters are rejected.
3. Member count must equal **19** when `v == 3` (or **13** when `v == 1`).
4. `errors` must not exceed `calls`.

| # | Field | Type | Version | Constraints and meaning |
| :--- | :--- | :--- | :--- | :--- |
| 1 | `v` | `uint32` | v1, v3 | Wire format version (`3` on `GET /snapshot`, `1` on USB serial and stdout). |
| 2 | `seq` | `uint32` | v1, v3 | Monotonic sequence number starting at `1`. |
| 3 | `age` | `uint32` | v1, v3 | Seconds since the last `ok == true` upstream fetch. |
| 4 | `ok` | `bool` | v1, v3 | `true` if the latest upstream fetch succeeded, `false` if serving cached values. |
| 5 | `calls` | `uint64` | v1, v3 | Total calls today. |
| 6 | `errors` | `uint64` | v1, v3 | Failed calls today (`errors <= calls`). |
| 7 | `input` | `uint64` | v1, v3 | Input tokens today. |
| 8 | `output` | `uint64` | v1, v3 | Output tokens today. |
| 9 | `cache` | `uint64` | v1, v3 | Cache-read tokens today. |
| 10 | `reason` | `uint64` | v1, v3 | Reasoning tokens today. |
| 11 | `ttft` | `uint32` | v1, v3 | Mean time-to-first-token in milliseconds. |
| 12 | `quota` | `string` | v1, v3 | Printable ASCII, `1..40` bytes (`"<pct>% left"`, `"<amt> USD left"`, `"<amt> CREDITS left"`, `"Unlimited"`, `"Unavailable"`, or `"--"`). |
| 13 | `scope` | `string` | v1, v3 | Printable ASCII, `1..32` bytes (`"<provider>/<window>"` or `"--"`). |
| 14 | `cost_usd_micros` | `uint64` | v3 only | Total cost today in micro-USD (`1000000` equals `1.00 USD`). |
| 15 | `retries` | `uint64` | v3 only | Retried call count today. |
| 16 | `sessions` | `uint64` | v3 only | Session count today. |
| 17 | `unpriced` | `uint64` | v3 only | Calls without pricing data today. |
| 18 | `speed_tenths` | `uint32` | v3 only | Mean decode speed in `0.1` tokens per second (`425` equals `42.5 tok/s`). |
| 19 | `timed` | `uint64` | v3 only | Timed call count backing `ttft`. |

Example v3 `/snapshot` response line:

```json
{"v":3,"seq":14,"age":1,"ok":true,"calls":128,"errors":2,"input":482100,"output":64300,"cache":1920000,"reason":18400,"ttft":640,"quota":"68.0% left","scope":"openai/5h","cost_usd_micros":3420000,"retries":3,"sessions":9,"unpriced":0,"speed_tenths":512,"timed":125}
```

### Firmware state machine

`firmware/include/magpie/model.h` maps accepted snapshots to four display states:

- `WAITING`: No valid frame accepted since boot.
- `LIVE`: Valid data accepted, `ok == true`, elapsed time since the last frame is `< 45000` ms, and `age < 60` s.
- `STALE`: Same as `LIVE`, with `age >= 60` s.
- `OFFLINE`: At least one frame has been seen, and either `ok == false`, no `ok == true` data exists yet, or `>= 45000` ms elapsed since the last accepted frame.

Frames with a duplicate `seq` or `ok == false` act as heartbeats (`ApplyResult::Heartbeat`) that advance `age` without replacing stored counters. Backwards `seq` numbers greater than `1` are rejected (`ApplyResult::OutOfOrder`) until `45000` ms of silence. A `seq` of `0` or `1` is accepted immediately when an adapter restarts.

## LAN HTTP `GET /details` contract

- **Request.** `GET /details HTTP/1.0` with `Authorization: Bearer <display-token>`, polled every 4000 ms into a 3072-byte buffer on the ESP8266.
- **Response headers.** `Content-Type: application/json` and `Cache-Control: no-store`.
- **Status codes.** Uses the same `200`, `401`, `405`, and `503` status rules as `GET /snapshot`.

### Payload schema

Both top-level fields are required and must encode as JSON arrays, never `null`:

```json
{
	"agents": [
		{"name": "codex", "value": "84 calls"},
		{"name": "opencode", "value": "31 calls"}
	],
	"providers": [
		{"name": "openai / 5h", "value": "Used 32.0% / Left 68.0%"},
		{"name": "deepseek / balance", "value": "14.20 USD left"}
	]
}
```

| Array | Max items | `name` format | `value` format accepted by firmware |
| :--- | :--- | :--- | :--- |
| `agents` | `6` | Printable ASCII, `1..24` bytes from adapter (`<= 48` bytes accepted by firmware) | Exact `<uint64> calls` (full 64-bit integer precision) |
| `providers` | `12` | Printable ASCII, `1..40` bytes (`"<provider> / <window>"` or `"<provider>"`), ranked by model call volume | Either `"Used <pct>% / Left <pct>%"` or `"<amount> <UNIT> left"` (`USD` or `CREDITS`) |

Provider rows that do not match either `value` grammar are dropped by the firmware loader so unparseable entries never create blank pages. When `agents` and `providers` are both empty, the panel rotates 3 pages. When `agents` is non-empty and `providers` is empty, it rotates 4 pages. When `providers` has `N >= 1` renderable rows, it rotates 5 pages, holds the Providers page for `max(8000, ceil(N / 3) * 4000)` ms, and steps 3-row batches every `4000` ms.

## USB NDJSON fallback

When started with `--port <serial-device>` (and without `--once`), `magpie-adapter` configures the POSIX serial device to `115200 8N1` raw mode, streams one **v1** 13-field NDJSON frame (`<= 768` bytes ending in `\n`) every `--interval`, and forwards device diagnostic lines from UART RX to `stderr`.

Example v1 serial frame:

```json
{"v":1,"seq":1,"age":0,"ok":true,"calls":128,"errors":2,"input":482100,"output":64300,"cache":1920000,"reason":18400,"ttft":640,"quota":"68.0% left","scope":"openai/5h"}
```

On the ESP8266, any newline-terminated serial line that does not match a serial CLI command (`WIFI `, `SRV `, `TOK `, `PAGE `, `SCAN`, `CFG`, `RDTEST`) is passed to `magpie::parseSnapshot`. Both v1 (13-field) and v3 (19-field) frames are accepted over UART. Because `/details` is not carried over UART, USB-only operation renders the 3-page schedule (Overview, Tokens, and Quota).
