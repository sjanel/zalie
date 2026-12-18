# Responses

The response appears under the request editor as soon as it is complete. While it is in flight, Zalie runs across the
panel with the elapsed time and the bytes received so far (and a progress bar when the size is announced); ++esc++ or
**Cancel** stops it.

## Summary line

`200 OK  91 ms · 491 B · 15:22:40.302`: the status (green 2xx, blue 3xx, orange 4xx, red 5xx), the total time, the
size of the body (decoded) and the local time it was sent. A body the client decompressed (**Decompress responses**
setting) is followed by its `Content-Encoding` and its size as received, when known: `2.8 MB (br, 16.2 KB)`. Errors
(unknown host, refused connection, TLS failure, timeout...) are explained in plain words just below. A page loaded
with its scripts tells where it ended.

Then three views: **Body**, **Headers** and **Sent**.

## Body

The kind of the body is detected from its `Content-Type`, or from its first bytes:

| Kind | Display |
| ---- | ------- |
| JSON | syntax highlighted; pretty-printed by default (**Raw** for the body as received), filterable with a JSONPath (below) |
| HTML | a preview of its text by default (below); **Raw** for its source, syntax highlighted (tags, attributes, strings, comments); filterable with a CSS selector (below) |
| XML | syntax highlighted |
| JavaScript, text | highlighted / plain text |
| PNG, JPEG, GIF, BMP | the image, fitted to the panel, with its size |
| Other binary | a hex dump (offset, bytes, ASCII) |

- **Find** (++ctrl+f++): case-insensitive, all matches highlighted, ++enter++ / ++shift+enter++ or the arrows to go
  to the next / previous one.
- **Select lines**: click a line, ++shift++ click or drag to extend; ++ctrl+c++ copies them, ++ctrl+a++ selects all.
  Right click for the same actions.
- **Copy** button: the whole body (pretty, preview or raw, as displayed), or the matches of the filter.

Long lines are split in visual lines of 2 KB, so that a minified multi-megabyte document stays smooth.

## Preview of an HTML body

An HTML body opens on its **Preview**: the page as a text browser shows it, without layout nor CSS, to read it at a
glance. **Raw** shows its source.

- The title comes first, then the text in reading order, its whitespace collapsed, wrapped at 80 characters.
- Headings start with `#` (`##` for an `<h2>`...), list items with `-` or their number, table cells are separated by
  `|`, and `<pre>` blocks keep their lines.
- Links, buttons (`[Add to cart]`), form fields (`[email]`, `[x]` for a checked box, the selected option of a list)
  and images (`[image: alt text]`) keep their place in the text, in colors of their own.
- Scripts, styles, templates, SVG, and the elements hidden by a `hidden` attribute or an inline `display: none` are
  left out, as is the `<noscript>` content of a page whose [scripts ran](requests.md#run-the-page-scripts).

Find, line selection and copy work on the preview as displayed. A page without any text (a single script) has no
preview. Like the pretty-printing of JSON, the preview is computed with the response, off the interface thread, and
every build has it. The **Pretty-print JSON and preview HTML responses by default** setting chooses the view of the
next responses.

## Filtering a JSON body

Type a [JSONPath](https://www.rfc-editor.org/rfc/rfc9535) in the `$.filter` field of a JSON body to show only what
it selects; the line below tells how many values matched (or why the path is invalid). Find and copy then work on the
matches. The filter is kept per tab and applied again to the next responses, handy to watch one field across sends.

| Path | Selects |
| ---- | ------- |
| `$.results` | the member `results` of the root object (the leading `$` may be omitted: `results`, `.results`) |
| `$.results[0]`, `$.results[-1]` | the first, the last element |
| `$.results[0:10]`, `$.results[::2]` | a slice (`start:end:step`, negative values count from the end) |
| `$.results[*].id`, `$.results.*` | every element / member |
| `$..price` | every `price`, at any depth |
| `$['content-type']`, `$.items[0,2]` | quoted names (any character), unions |

A path made of names and indexes only shows the value itself; any other path shows the array of the matches. Values
are copied as they are in the body: key order, number precision (big identifiers) and escapes are kept. Filter
expressions (`[?@.price < 10]`) are not supported yet.

Up to 1 MB the filter follows your typing; above, it is applied when you press ++enter++.

## Filtering an HTML body

Type a CSS selector in the `css selector` field of an HTML body to show only the elements it selects, one per line:

| Selector | Shows |
| -------- | ----- |
| `div.price`, `table#fees td:nth-child(2)` | each matching element: its preview, or its HTML with **Raw** |
| `h1::text`, `li.item a::text` | the text of each element, trimmed |
| `a::attr(href)`, `img::attr(src)` | an attribute of each element that has it |
| `script#__NEXT_DATA__::text` | the data embedded in a page: a single text that is JSON is shown pretty-printed |

The selectors are those of [Selectors Level 4](https://www.w3.org/TR/selectors-4/) (`:not()`, `:has()`,
`:nth-child()`, attribute selectors...), matched on the document as a browser parses it (missing tags added,
malformed markup repaired), without running its scripts: see
[Run the page scripts](requests.md#run-the-page-scripts) for the pages built by JavaScript. The body is parsed by the
first selector, then each selector costs a few microseconds. A JSON body and an HTML body keep their own filter.

The released packages have it. A build from source without `ZALIE_ENABLE_HTML`, for the
[smallest executable](../getting-started/install.md#the-smallest-executable), leaves it out.

## Headers

The response headers, as received (names in lower case). Click a value to copy it.

!!! note
    The client decodes the body (de-chunking, decompression): `Content-Length` and `Content-Type` describe what was
    announced. `Content-Encoding` is shown as the server sent it, with a body already decoded (see the
    [summary line](#summary-line)). Disable **Decompress responses** in the request settings to see the bytes as
    received.

## Sent

The request exactly as Zalie built it, as raw HTTP: request line, headers (variables resolved, authentication
applied) and body. The client adds `User-Agent` and `Accept-Encoding` (unless set) and the connection management
headers.

## Timeline

The **Timeline** card of the inspector details the time: waiting for the head (DNS, connection, TLS, upload, server
processing and redirects) versus downloading the body, plus the sizes, and the coding a body was decoded from.
