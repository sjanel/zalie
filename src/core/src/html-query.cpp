#include "zalie/html-query.hpp"

#include <cassert>
#include <cstddef>
#include <expected>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "zalie/raw-chars.hpp"
#include "zalie/string-utils.hpp"

#ifdef ZALIE_ENABLE_HTML
#include <aeronet/html-document.hpp>
#include <aeronet/html-element.hpp>
#else
namespace aeronet {
class HtmlDocument {};
}  // namespace aeronet
#endif

namespace zalie {

HtmlQuery::HtmlQuery() noexcept = default;
HtmlQuery::HtmlQuery(HtmlQuery&& other) noexcept = default;
HtmlQuery& HtmlQuery::operator=(HtmlQuery&& other) noexcept = default;
HtmlQuery::~HtmlQuery() = default;

void HtmlQuery::clear() noexcept { _pDocument.reset(); }

#ifdef ZALIE_ENABLE_HTML

namespace {

// A query split into its CSS selector and what it extracts.
struct HtmlExpression {
  std::string_view selector;
  std::string_view attribute;
  HtmlExtract extract{HtmlExtract::outerHtml};
};

HtmlExpression ParseExpression(std::string_view expression) noexcept {
  static constexpr std::string_view kText = "::text";
  static constexpr std::string_view kAttribute = "::attr(";
  HtmlExpression parts{.selector = Trim(expression), .attribute = {}, .extract = HtmlExtract::outerHtml};
  if (parts.selector.ends_with(kText)) {
    parts.selector.remove_suffix(kText.size());
    parts.extract = HtmlExtract::text;
  } else if (const std::size_t pos = parts.selector.rfind(kAttribute);
             pos != std::string_view::npos && parts.selector.ends_with(')')) {
    const std::size_t nameBegin = pos + kAttribute.size();
    parts.attribute = Trim(parts.selector.substr(nameBegin, parts.selector.size() - 1 - nameBegin));
    parts.selector = parts.selector.substr(0, pos);
    parts.extract = HtmlExtract::attribute;
  }
  parts.selector = Trim(parts.selector);
  return parts;
}

}  // namespace

void HtmlQuery::parse(std::string_view html, std::string_view contentType) {
  _pDocument = std::make_unique<aeronet::HtmlDocument>(html, contentType);
}

std::expected<HtmlSelection, RawChars32> HtmlQuery::select(std::string_view expression, RawChars& out,
                                                           std::size_t maxBytes, std::string_view separator) const {
  assert(parsed());
  const HtmlExpression parts = ParseExpression(expression);
  if (parts.selector.empty()) {
    return std::unexpected(RawChars32(std::string_view{"Empty CSS selector"}));
  }
  if (parts.extract == HtmlExtract::attribute && parts.attribute.empty()) {
    return std::unexpected(RawChars32(std::string_view{"Missing attribute name in ::attr()"}));
  }
  HtmlSelection selection{.nbMatches = 0, .nbWritten = 0, .extract = parts.extract};
  std::string buffer;  // reused by the serializations, and by the texts spread over several text nodes
  bool full = false;
  try {
    _pDocument->forEach(parts.selector, [&](aeronet::HtmlElement element) {
      if (parts.extract == HtmlExtract::attribute && !element.hasAttribute(parts.attribute)) {
        return;
      }
      ++selection.nbMatches;
      if (full) {
        return;  // only counted
      }
      std::string_view value;
      if (parts.extract == HtmlExtract::text) {
        value = Trim(element.textContent(buffer));
      } else if (parts.extract == HtmlExtract::attribute) {
        value = element.attribute(parts.attribute);
      } else {
        buffer.clear();
        element.appendOuterHtml(buffer);
        value = buffer;
      }
      const std::string_view before = selection.nbWritten == 0 ? std::string_view{} : separator;
      if (out.size() + before.size() + value.size() > maxBytes) {
        full = true;
        return;
      }
      AppendAll(out, before, value);
      ++selection.nbWritten;
    });
  } catch (const std::invalid_argument&) {
    return std::unexpected(Concat<RawChars32>({"Invalid CSS selector: ", parts.selector}));
  }
  return selection;
}

#else

void HtmlQuery::parse(std::string_view /*html*/, std::string_view /*contentType*/) {}

std::expected<HtmlSelection, RawChars32> HtmlQuery::select(std::string_view /*expression*/, RawChars& /*out*/,
                                                           std::size_t /*maxBytes*/,
                                                           std::string_view /*separator*/) const {
  return std::unexpected(RawChars32(std::string_view{"This build of Zalie has no HTML support (ZALIE_ENABLE_HTML)"}));
}

#endif

}  // namespace zalie
