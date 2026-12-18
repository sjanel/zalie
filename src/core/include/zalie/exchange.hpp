#pragma once

#include <amc/vector.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "zalie/raw-chars.hpp"
#include "zalie/resolved-request.hpp"
#include "zalie/string-pool.hpp"
#include "zalie/syntax.hpp"
#include "zalie/text-document.hpp"

namespace zalie {

enum class ExchangeState : std::uint8_t { pending, completed, failed, cancelled };

// When the exchange happened and how long it took.
struct Timings {
  std::chrono::system_clock::time_point startedAt;
  // Time to the response head: connection (DNS, TCP, TLS), request upload, server processing and redirects included.
  std::chrono::nanoseconds head{0};
  // Time to the end of the body.
  std::chrono::nanoseconds total{0};
};

// A response body and everything needed to display it smoothly, computed once on a worker thread (never on the UI
// thread): kind, pretty-printed JSON or text preview of HTML, line indexes for virtualized rendering.
struct ResponseBody {
  // Detects the kind of the body, pretty-prints it if it is JSON, renders it as text if it is HTML (a page whose
  // scripts ran when 'scripted': its <noscript> elements are left out), and indexes its lines.
  void analyze(std::string_view contentType, bool scripted = false);

  // Text to display: the pretty-printed JSON or the HTML preview if available and wanted, the raw body otherwise.
  [[nodiscard]] std::string_view text(bool wantPretty) const noexcept {
    return hasPretty() && wantPretty ? std::string_view(pretty) : std::string_view(raw);
  }
  [[nodiscard]] const LineIndex& lines(bool wantPretty) const noexcept {
    return hasPretty() && wantPretty ? prettyLines : rawLines;
  }
  // The colors of text(wantPretty) when they are not those of its language: the spans of the HTML preview.
  [[nodiscard]] std::span<const Token> spans(bool wantPretty) const noexcept {
    return hasPretty() && wantPretty ? std::span<const Token>(prettySpans) : std::span<const Token>{};
  }
  // Language of text(wantPretty).
  [[nodiscard]] SyntaxLanguage language(bool wantPretty) const noexcept {
    return hasPretty() && wantPretty && kind == ContentKind::html ? SyntaxLanguage::plain : SyntaxFor(kind);
  }
  [[nodiscard]] bool hasPretty() const noexcept { return !pretty.empty(); }

  // Decoded body bytes, as received (the sink appends the network chunks in place, reserved once from Content-Length).
  RawChars raw;
  // The pretty-printed JSON, or the text rendering of HTML (see RenderHtmlText), with its colors.
  RawChars pretty;
  LineIndex rawLines;
  LineIndex prettyLines;
  amc::vector<Token> prettySpans;
  ContentKind kind{ContentKind::empty};
};

// Result of an exchange. Its small strings (reason, error, headers, warnings) share one StringPool.
struct Response {
  // Content-Type of the body of a page load: the DOM serialized by Zalie, in UTF-8.
  static constexpr std::string_view kPageContentType = "text/html; charset=utf-8";

  [[nodiscard]] std::string_view headerValue(std::string_view name) const noexcept { return FindHeader(headers, name); }

  // The Content-Type of the body: the one of the headers, or kPageContentType for a page load.
  [[nodiscard]] std::string_view contentType() const noexcept {
    return pageUrl.empty() ? headerValue("content-type") : kPageContentType;
  }

  // Whether the response is a page loaded with its scripts (RequestSettings::runScripts).
  [[nodiscard]] bool pageLoad() const noexcept { return !pageUrl.empty(); }

  [[nodiscard]] bool ok() const noexcept { return state == ExchangeState::completed; }

  StringPool strings;
  std::string_view reason;
  // Why the exchange failed or was cancelled (empty when completed).
  std::string_view error;
  // For a page load, the URL of the document after the redirects and the navigations of its scripts (empty otherwise).
  // A page load has no headers: the web client does not expose them.
  std::string_view pageUrl;
  // The Content-Encoding of a body the client decoded (gzip, br...): 'body' holds the decoded bytes. Empty when the
  // body is as received.
  std::string_view originalEncoding;
  HeaderViews headers;
  // Headers of the request that were not sent (managed by the client, or invalid).
  amc::vector<std::string_view> warnings;
  ResponseBody body;
  Timings timings;
  // Size of the response head as received (status line and headers).
  std::size_t headBytes{0};
  // Size of a decoded body as received, before its decoding (see originalEncoding): 0 when unknown.
  std::size_t encodedBytes{0};
  std::int16_t status{0};
  ExchangeState state{ExchangeState::pending};
};

// A request as it was sent, with its response.
struct Exchange {
  ResolvedRequest request;
  Response response;
  // Identifier returned by Executor::submit.
  std::uint64_t ticket{0};
  // Id of the request of the collection it was sent for (0 for an unsaved request).
  std::uint64_t requestId{0};
};

}  // namespace zalie
