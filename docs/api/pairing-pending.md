# Pending pairing requests

Status: implemented in src/nvhttp/pairing.cpp and
src/confighttp/pairing.cpp.

## Purpose

Pairing is rare, but when a device is waiting for its PIN the host UI must
come forward immediately. The host already keeps the pairing session and its
PIN state in src/nvhttp/pairing.cpp. The API returns the device name,
connection source and deadline. Only the authenticated local panel receives
the peer address and invitation ID. The client certificate and client-supplied
uniqueid are never returned.

The endpoint is a long poll by default. A panel can wait on one request and
react within a second without a short polling interval.

## Authentication

Both routes use the existing Web UI authentication
(confighttp::authenticate):

- the configured Basic-auth credentials for non-local requests;
- the existing localhost/partner policy;
- the existing Origin, Referer and Sec-Fetch-Site checks for browser
  requests.

An unauthenticated first-run request is redirected to /welcome. A cross-site
browser request is rejected with 403 Forbidden.

## GET /api/pairing/pending

Returns the current pending set.

Query parameters:

| name | value | meaning |
|---|---|---|
| wait | 0..25 seconds | Long-poll window. Absent or 0 returns immediately. Values above 25 are capped at 25. |
| since | unsigned integer | The generation from a previous response. When it equals the current generation, the request waits for the next change. |

Response:

    {
      "pending": true,
      "generation": 42,
      "requests": [
        {
          "id": "6f1c9e44-4f4f-4f5e-9a4c-0f7f8e1d2a3b",
          "device_name": "Living Room",
          "source": { "kind": "overlay", "provider": "EasyTier", "invited": true },
          "started_at": 1793750000,
          "expires_at": 1793750300
        }
      ]
    }

Fields:

- pending: true when requests is non-empty.
- generation: an additive cursor for long polling. It changes when a
  request is added, resolved, rejected or expires. Clients that omit since
  can still use the endpoint; the cursor lets subsequent calls wait for the
  next change instead of returning the same snapshot repeatedly.
- id: an opaque server-generated UUID. It is deliberately independent of
  the client uniqueid and of the certificate hash. Use it for
  DELETE /api/pairing/pending/{id} and for the optional id on the PIN
  request.
- device_name: the pair request's clientname, sanitised to valid UTF-8,
  with C0/C1 controls and bidi controls removed, whitespace collapsed, at most
  64 bytes, and "Unknown device" when the result is empty. Render it as text;
  do not inject it as HTML.
- `source.kind` is `lan` for a verified physical LAN, `overlay` for the
  running provider's verified virtual network, or `unknown` when the host
  cannot verify the interface. The host checks the socket endpoints and
  local interfaces. A client cannot supply this label.
- An overlay includes a provider name and an `invited` flag. Render the
  provider as text and allow new names. A matching invitation identifies
  the connection path only. Confirm the device using its PIN or approval code.
- Only a local panel credential enables `source.ip` (the normalized peer
  address, virtual on an overlay) and the optional top-level `invite_id`.
  Pending `remoteEnrollment` objects on `/api/clients/list` use the same
  source fields and spell the invitation ID `inviteId`.
- The local panel can also recover `remoteConnect.activeInviteId` and a
  device's `recentRemoteApproval` from `/api/clients/list`. The invitation
  ID allows a targeted cancellation retry without storing the QR or secret.
  Absence of the field during an unknown runtime state does not confirm
  cancellation. An empty ID from a known state clears the retry handle.
- A receipt is available for up to three minutes after approval while the
  request is still approved or its grant exists. Match both the device UUID
  and the full request ID. An identical approval retry returns success
  without repeating the grant. A different request cannot use this receipt.
  Receipt recovery is in-memory only and does not extend credential validity.
  A successful undo retains a separate acknowledgement for up to three
  minutes. Retrying that exact undo does not modify the device again. A
  new approval request for the device invalidates the old acknowledgement.
- started_at, expires_at: Unix time in seconds. The default lifetime is
  the existing five-minute pending-PIN session timeout.

Long-poll rules:

1. No wait, or wait=0: return the current snapshot immediately.
2. wait=N with since equal to the current generation: wait up to N
   seconds for a change, then return the latest snapshot.
3. wait=N with a different since: return immediately; the client is
   behind and already has a newer snapshot to render.
4. wait=N without since and with pending requests: return immediately so
   the first paint never waits for a change.
5. wait=N without since and with no pending requests: wait for the first
   request or the timeout.

The response is always 200 OK with Cache-Control: no-store. Waiters are
bounded to eight process-wide and two per source address; when the bound is
reached the handler returns the current snapshot immediately rather than
creating an unbounded thread.

Typical loop:

    let since = 0;
    for (;;) {
      const query = since
        ? '?wait=25&since=' + since
        : '?wait=25';
      const response = await fetch('/api/pairing/pending' + query, {
        credentials: 'same-origin',
      });
      const state = await response.json();
      since = state.generation;
      renderPending(state.requests);
    }

## DELETE /api/pairing/pending/{id}

Rejects or cancels one pending request. The waiting pairing client receives
the GameStream XML response with status_code=403 and paired=0, and the
session is removed.

Successful response:

    { "status": true }

An unknown or already expired id returns 404 Not Found with a JSON error.
The id is restricted to 1-64 characters of [A-Za-z0-9_-] by the route.

## POST /api/pairing/pin

This is the same contract as the existing POST /api/pin, with one optional
field:

    {
      "pin": "1234",
      "name": "Living Room",
      "id": "6f1c9e44-4f4f-4f5e-9a4c-0f7f8e1d2a3b"
    }

- pin: 4-8 digits, as before.
- name: 1-256 characters, as before.
- id: optional; 1-64 characters of [A-Za-z0-9_-]. When present, the PIN
  is applied to that pending request. When absent, the oldest pending request
  is selected, preserving the existing /api/pin behaviour.

The response keeps the existing shape: {"status": true|false} plus an
error string when the request is rejected. A missing or expired id yields
status=false; it does not change the HTTP status of the legacy endpoint.

POST /api/pin accepts the same optional id. A local panel can explicitly
combine pairing and remote access by submitting both the selected request's
`id` and its `invite_id` as `approveInvite`. Only offer this action with a
button that clearly states both permissions. A mismatched invitation leaves
the request pending. The consent applies only after successful pairing and
proof by that device through the same live invitation. Omitting the field
keeps the separate remote approval flow. For combined approval, the local
panel can match `recentRemoteApproval.pairingId` to the selected PIN request.
Use the receipt’s device UUID and approval request ID for undo.

When refreshing an existing remote grant on the LAN, Moonlight can send
`X-EasyTier-Refresh-Only: 1` on the enrollment completion request. A missing
grant then fails without creating a new approval or notifying the host.

## Limits and failure behaviour

- Pending entries expire with the existing five-minute session timeout. Both
  the delayed task and the next snapshot purge send 408 to the waiting
  client and remove the session.
- At most four pending entries per source address and eight total are kept.
  New pairing requests beyond the limit receive the GameStream XML 429
  response; the API itself does not create entries.
- At most twelve pending entries are created per source address in a rolling
  60-second window.
- A second getservercert with the same client uniqueid receives 409 while
  the first request is waiting. After a plain HTTP peer closes its sending
  side, a retry with the same certificate and observed connection source
  may replace that request. A fresh UID can replace a single matching
  half-closed request. When multiple candidates match, no request is
  selected by guesswork. A retry reuses the slot and gets a fresh request ID.
  If creation is rate limited, the original request can still receive its PIN.
- Once the host accepts a PIN, that UID stays reserved for the remainder
  of the handshake (at most 30 seconds). A duplicate getservercert returns
  GameStream status 409 without consuming another preset PIN. Follow-up
  requests must arrive from the same normalized peer address. Completion,
  a terminal handshake failure or timeout releases the UID.
- Clients can choose a fresh uniqueid per pairing attempt and keep it
  across all phases. The PIN queue uses a separate host-generated request
  ID. Once paired, the device record is identified by its certificate and
  host-assigned UUID. The local QR preset PIN is single-use and expires
  after 120 seconds.
- The host closes the connection after the pairing XML. A pipelined request
  does not cancel that response and is not processed on this connection.
- Logs contain only a short request-id prefix, the device-name byte length and
  the source address. Client certificate bytes are not logged.

## Compatibility and adapters

The GameStream pairing protocol is unchanged. The new routes are a host-side
management API and do not change the wire protocol or the Moonlight client
behaviour. This capability is not a transport or a codec; an Adapter for a
different external protocol would translate that protocol's pending-pairing
state into this shape, but no such Adapter is implemented here.

## Tests

tests/unit/test_pairing_pending.cpp is built as
pairing_pending_unit_tests and covers:

- listing, opaque ids, sanitisation, timestamps and PIN-to-chosen-request;
- expiry with the session timeout and the waiting client's 408;
- multiple simultaneous requests and rejection with 403;
- the legacy no-id PIN selecting the oldest request;
- duplicate UIDs before and after PIN entry, phase failure and abandoned handshakes;
- the long poll returning early on change and honouring its timeout;
- the per-source pending limit;
- authentication and cross-site rejection;
- validation of the optional id and the legacy PIN/name limits.

The focused suite links the pairing registry, the route module and their
direct dependencies, so it does not pull the full host graph.

## Sources

| key | source | sections used |
|---|---|---|
| ds5-rfc9110-http-20261031 | RFC 9110, HTTP Semantics | 9.3.1 (GET), 9.3.5 (DELETE), 15.5.4 (403), 15.5.5 (404), 15.5.9 (408), 15.5.10 (409) |
| pair-rfc9111-caching-20261103 | RFC 9111, HTTP Caching | 5.2.2.5 (no-store) |
| pair-rfc6585-status-20261103 | RFC 6585, Additional HTTP Status Codes | 4 (429 Too Many Requests) |
| ds5-rfc8259-json-20261031 | RFC 8259, JSON | 1, 2 and 4 (JSON framing) |
| pair-rfc3629-utf8-20261103 | RFC 3629, UTF-8 | 4 (UTF-8 byte sequences) |
| pair-uax44-unicode-20261103 | Unicode UAX #44 | 5.7.1 (General_Category, Cc/Cf) |
| pair-msvc-condition-variable-20261103 | Microsoft Learn, condition_variable class | class members, wait_for, notify_all |
| pair-libstdcxx-concurrency-20261103 | libstdc++ manual, concurrency | thread-safety and locking requirements |

## Performance

There is no hot path in a streaming sense. A snapshot walks at most eight
sessions, and each pending client costs one session object plus at most one
long-poll thread. The long-poll cap (eight total, two per address) bounds
threads and memory; a waiter that cannot get a slot receives the current
snapshot immediately. Building the response does one JSON serialisation and
one HTTP write per request. No polling interval is required, so an idle host
does not generate periodic requests.
