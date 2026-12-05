#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>

#include "zalie/raw-chars.hpp"

namespace aeronet {
class HtmlDocument;
}  // namespace aeronet

namespace zalie {

// What HtmlQuery::select() extracts from each element.
enum class HtmlExtract : std::uint8_t { outerHtml, text, attribute };

// Outcome of HtmlQuery::select().
struct HtmlSelection {
  // Values selected: the matching elements, those with the attribute for '::attr(name)'.
  std::size_t nbMatches{0};
  // Values written (fewer than nbMatches once the output limit is reached).
  std::size_t nbWritten{0};
  HtmlExtract extract{HtmlExtract::outerHtml};
};

// An HTML document parsed once (aeronet HtmlDocument: the DOM of a browser, no script run), then queried with CSS
// selectors. Without the HTML support of the build (ZALIE_ENABLE_HTML off), kAvailable is false and select() fails.
class HtmlQuery {
 public:
#ifdef ZALIE_ENABLE_HTML
  static constexpr bool kAvailable = true;
#else
  static constexpr bool kAvailable = false;
#endif

  HtmlQuery() noexcept;
  HtmlQuery(const HtmlQuery&) = delete;
  HtmlQuery& operator=(const HtmlQuery&) = delete;
  HtmlQuery(HtmlQuery&& other) noexcept;
  HtmlQuery& operator=(HtmlQuery&& other) noexcept;
  ~HtmlQuery();

  // Parses 'html', decoded with the charset of 'contentType' (else of a <meta>, else sniffed), replacing the previous
  // document. Malformed markup is repaired as browsers do.
  void parse(std::string_view html, std::string_view contentType);

  // Drops the document.
  void clear() noexcept;

  [[nodiscard]] bool parsed() const noexcept { return _pDocument != nullptr; }

  // Appends to 'out' what 'expression' selects in the parsed document, in document order, separated by 'separator'
  // (one value per line by default). 'expression' is a CSS selector ('div.price', 'table#fees td:nth-child(2)'),
  // optionally followed by '::text' (the text of each element, trimmed) or '::attr(name)' (the value of an attribute),
  // as in Scrapy; by default, the outer HTML of each element. Stops writing values once 'out' would exceed 'maxBytes'.
  // Fails with the reason for an invalid expression.
  [[nodiscard]] std::expected<HtmlSelection, RawChars32> select(std::string_view expression, RawChars& out,
                                                                std::size_t maxBytes = 1UL << 30U,
                                                                std::string_view separator = "\n") const;

 private:
  std::unique_ptr<aeronet::HtmlDocument> _pDocument;
};

}  // namespace zalie
