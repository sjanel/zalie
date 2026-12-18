# Requests

## URL bar

- **Method**: GET, POST, PUT, PATCH, DELETE, HEAD, OPTIONS, TRACE, CONNECT, each with its color.
- **URL**: absolute, or without scheme (`localhost:8080/x` means `http://localhost:8080/x`). It may contain
  `{{variables}}`: the resolved URL is shown below the bar, with the undefined variables in orange.
- **Fetch** (++ctrl+enter++, from anywhere) sends it; **Cancel** (++esc++) while it is in flight.
- **Performance** (++ctrl+shift+enter++) opens its [Performance tab](performance.md), to send it many times.
- Pasting a **curl command** in the URL bar converts it into the request (see [Import](import.md)).

## Params

The query parameters of the URL, as an editable table. The table and the URL are kept in sync both ways: editing one
updates the other. Unchecking a parameter removes it from the URL but keeps it in the table, ready to be re-enabled.
Parameters are stored raw (not decoded): what you type is what is sent.

## Headers

Editable table of headers. Disabled rows are kept but not sent. The headers of the collection (see
[Collections](collections.md)) are sent too; a request header with the same name replaces it.

A few headers are managed by the HTTP client and cannot be set by hand: `Host`, `Content-Length`,
`Transfer-Encoding`, `TE`, `Trailer`, `Upgrade`, `Expect` and `Connection`. If you add one, it is not sent and a
warning is shown with the response. `User-Agent` defaults to `zalie/<version>`, and `Accept-Encoding` to the decoders
compiled in (gzip, deflate, zstd, br) while **Decompress responses** is on ([Settings](#settings)). A request header
of the same name replaces the default value, which is then not sent. The response is decoded all the same (the
[summary line](responses.md#summary-line) tells it): turn **Decompress responses** off to see the coded body.

## Body

| Mode | Sent as | Default `Content-Type` |
| ---- | ------- | ---------------------- |
| None | no body | - |
| JSON | the text, variables resolved | `application/json` |
| Text | the text | `text/plain` |
| XML | the text | `application/xml` |
| Form URL-encoded | `key=value&...`, percent-encoded | `application/x-www-form-urlencoded` |

A `Content-Type` header of the request overrides the default. For JSON, Zalie tells whether the body is valid (bodies
with variables are not checked) and **Beautify** pretty-prints it.

## Auth

| Type | Effect |
| ---- | ------ |
| Inherit from the collection | the default: uses the authentication of the collection |
| No authentication | nothing |
| Basic | `Authorization: Basic base64(user:password)` |
| Bearer token | `Authorization: Bearer <token>` |
| API key | a header, or a query parameter, with the given name and value |

All the values may use variables (keep secrets in an environment). An explicit `Authorization` header wins over the
Basic and Bearer settings.

## Settings

| Setting | Default | |
| ------- | ------- | - |
| Timeout | 30000 ms | Connection, TLS handshake and the whole exchange |
| Follow redirects | on | Up to 10. HTTPS to HTTP redirects are never followed; `Authorization` and `Cookie` are dropped on a redirect to another origin |
| Verify TLS certificate | on | Turn off for self-signed certificates (local servers) |
| Decompress responses | on | Off shows the bytes as received |
| HTTP version | Automatic | HTTP/2 negotiated with ALPN over https, HTTP/1.1 otherwise. HTTP/2 forces h2 (h2c prior knowledge over http) |
| Run the page scripts | off | `GET` only: loads the URL as a web page and runs its scripts (see below) |

### Run the page scripts

Some pages show their content only to a browser: a waiting room that checks the visitor with a script and then
navigates back to the site, a page whose table is built by JavaScript. A plain request gets the waiting room, or an
empty `<div id="root">`. With **Run the page scripts**, Fetch loads the URL as a browser would, without rendering it
(the [web client](https://github.com/sjanel/aeronet/blob/v1.8.0/docs/modules/web.md) of aeronet, on QuickJS-ng):

- it runs the scripts of the page, external ones included, follows the navigations they start, and stops at the
  `load` event of the page (or at the timeout, showing the page as it was then);
- the response is the resulting HTML, shown as a [preview](responses.md#preview-of-an-html-body) or as it is, which
  the [CSS selector](responses.md#filtering-an-html-body) can filter, with the status of the document and the URL
  where the page ended;
- the cookies stay from one load to the next while Zalie runs: once a waiting room let you in, the next loads go
  straight to the page;
- only the URL is sent: not the headers, the body nor the authentication of the request. There are no response
  headers either, and the first script errors appear as warnings;
- a page of the Internet cannot make Zalie reach this machine nor its local network.

It is not a browser: nothing is rendered, the layout is empty, and some Web APIs are missing. The scripts run inside
Zalie, with bounded memory and time: load the pages you trust. The pages are loaded one at a time, on a thread of
their own.

The released packages have it. A build from source without `ZALIE_ENABLE_JS`, for the
[smallest executable](../getting-started/install.md#the-smallest-executable), leaves it out.

## Docs

Free notes (markdown) about the request, and its name. They also appear in the **Notes** card of the inspector.

## How a request is sent

The request is resolved first (variables, collection headers, authentication), on the UI thread, in a few
microseconds. It then goes to a pool of worker threads, each with its own aeronet HTTP clients and keep-alive
connections: the interface never waits for the network. See [Architecture](../development/architecture.md).
