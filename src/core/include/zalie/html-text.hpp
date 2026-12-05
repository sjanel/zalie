#pragma once

#include <amc/vector.hpp>
#include <cstdint>
#include <string_view>

#include "zalie/raw-chars.hpp"
#include "zalie/syntax.hpp"

namespace zalie {

// Colors of the spans of an HTML text rendering (RenderHtmlText), as syntax token kinds.
namespace html_text {
inline constexpr TokenKind kHeading = TokenKind::keyword;
inline constexpr TokenKind kLink = TokenKind::tag;
inline constexpr TokenKind kControl = TokenKind::attribute;  // buttons and form fields
inline constexpr TokenKind kImage = TokenKind::comment;
inline constexpr TokenKind kCode = TokenKind::string;
inline constexpr TokenKind kMarker = TokenKind::punctuation;  // list bullets, table cell separators, rules
}  // namespace html_text

// Options of RenderHtmlText.
struct HtmlTextOptions {
  // Lines are wrapped at this number of characters (code points), at a space. A longer word overflows.
  std::uint32_t wrapColumns{80};
  // The document is a page whose scripts ran: <noscript> elements are not shown.
  bool scripting{false};
};

// Appends to 'out' a minimal text rendering of 'html', as a text browser shows a page: no layout, no CSS, but the text
// in reading order, whitespace collapsed, blocks on their own lines, headings prefixed by '#', list items by '-' or
// their number, table cells separated by '|', links, buttons and form fields kept inline ([Add to cart], [x], [email]),
// images as [image: alt text], <pre> kept as it is. The title, if any, comes first. Scripts, styles, templates, SVG
// and the elements with a 'hidden' attribute or an inline 'display: none' are left out.
// Appends to 'spans' the colored spans of what it writes (headings, links, controls...), in order and without overlap,
// their offsets counted from the start of 'out'. Linear in the size of 'html', never fails: malformed markup is read
// as browsers would, approximately (a tokenizer, not a tree builder: unclosed elements stay open). 'html' is UTF-8 (the
// bytes of another charset are copied as they are).
void RenderHtmlText(std::string_view html, RawChars& out, amc::vector<Token>& spans, HtmlTextOptions options = {});

}  // namespace zalie
