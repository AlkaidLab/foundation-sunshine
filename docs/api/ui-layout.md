# Home layout document (foundation-ui)

`GET /api/ui/home-layout` and `PUT /api/ui/home-layout` carry the overview
layout document of one host: `{ "v": 1, "at": <ms since epoch>, "layout":
{ ... }, "stacks": { ... } }`. The Panel and the Web UI of the same host read
and write this document (foundation-ui `src/vue/hostLayout.js`,
docs/home-tiles.md "One layout per host") so every device of the host draws
the same cards in the same order and at the same sizes. The later change
(`at`) wins on the clients; the host stores one document and never merges.

The route is registered by `src/confighttp/ui_layout.cpp`; the document is
stored as `ui-home-layout.json` in the configuration directory, next to
`sunshine.conf`.

## Authentication

Both routes use `authenticate()` like every other Web UI call: a session
cookie is required, and the state-changing `PUT` additionally requires the
`X-CSRF-Token` header that matches the session's CSRF cookie.

## Responses

* `GET` answers `200` with the stored document, or `204 No Content` while
  nothing was stored. A stored file that is unreadable or outside the contract
  also answers `204` (the clients keep their local copy, and the next save
  starts a fresh document).
* `PUT` accepts `application/json` bodies of at most 256 KB that match the
  document contract (`v` must be `1`, `layout` must be an object, `at` must be
  a finite number, `stacks` is optional and must be an object). It answers
  `200` with `{"status": true}`, `400` for anything outside the contract,
  `403` for a missing or wrong CSRF token, `413` over the size cap and `500`
  when the document cannot be written.

The document holds no tokens or credentials and is safe to delete: clients
fall back to their local layout and `GET` returns `204` again.
