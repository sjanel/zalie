#include "zalie/html-text.hpp"

#include <aeronet/cctype.hpp>
#include <aeronet/string-equal-ignore-case.hpp>
#include <algorithm>
#include <amc/smallvector.hpp>
#include <amc/vector.hpp>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <system_error>
#include <utility>

#include "zalie/encoding.hpp"
#include "zalie/raw-chars.hpp"
#include "zalie/string-utils.hpp"
#include "zalie/syntax.hpp"

namespace zalie {

namespace {

constexpr std::size_t kNpos = std::string_view::npos;

[[nodiscard]] constexpr bool IsAsciiAlpha(char ch) noexcept {
  return static_cast<unsigned char>((static_cast<unsigned char>(ch) | 0x20U) - 'a') < 26U;
}

// The number of code points of a UTF-8 text: its bytes that are not continuation bytes.
[[nodiscard]] std::uint32_t CountCodePoints(std::string_view text) noexcept {
  return static_cast<std::uint32_t>(
      std::ranges::count_if(text, [](char ch) { return (static_cast<unsigned char>(ch) & 0xC0U) != 0x80U; }));
}

// ---------------------------------------------------------------------------------------------------------------------
// Character references

// The named character references of Latin-1, by code point from U+00A0.
constexpr std::array<std::string_view, 96> kLatin1Entities{
    "nbsp",   "iexcl",  "cent",   "pound",  "curren", "yen",    "brvbar", "sect",   "uml",    "copy",   "ordf",
    "laquo",  "not",    "shy",    "reg",    "macr",   "deg",    "plusmn", "sup2",   "sup3",   "acute",  "micro",
    "para",   "middot", "cedil",  "sup1",   "ordm",   "raquo",  "frac14", "frac12", "frac34", "iquest", "Agrave",
    "Aacute", "Acirc",  "Atilde", "Auml",   "Aring",  "AElig",  "Ccedil", "Egrave", "Eacute", "Ecirc",  "Euml",
    "Igrave", "Iacute", "Icirc",  "Iuml",   "ETH",    "Ntilde", "Ograve", "Oacute", "Ocirc",  "Otilde", "Ouml",
    "times",  "Oslash", "Ugrave", "Uacute", "Ucirc",  "Uuml",   "Yacute", "THORN",  "szlig",  "agrave", "aacute",
    "acirc",  "atilde", "auml",   "aring",  "aelig",  "ccedil", "egrave", "eacute", "ecirc",  "euml",   "igrave",
    "iacute", "icirc",  "iuml",   "eth",    "ntilde", "ograve", "oacute", "ocirc",  "otilde", "ouml",   "divide",
    "oslash", "ugrave", "uacute", "ucirc",  "uuml",   "yacute", "thorn",  "yuml"};

struct NamedEntity {
  std::string_view name;
  char32_t codePoint;
};

// The other common ones: markup, typography, arrows.
constexpr auto kOtherEntities = std::to_array<NamedEntity>(
    {{"amp", U'&'},      {"lt", U'<'},       {"gt", U'>'},       {"quot", U'"'},     {"apos", U'\''},
     {"OElig", 0x152},   {"oelig", 0x153},   {"Scaron", 0x160},  {"scaron", 0x161},  {"Yuml", 0x178},
     {"fnof", 0x192},    {"circ", 0x2C6},    {"tilde", 0x2DC},   {"ensp", 0x2002},   {"emsp", 0x2003},
     {"thinsp", 0x2009}, {"zwnj", 0x200C},   {"zwj", 0x200D},    {"lrm", 0x200E},    {"rlm", 0x200F},
     {"ndash", 0x2013},  {"mdash", 0x2014},  {"lsquo", 0x2018},  {"rsquo", 0x2019},  {"sbquo", 0x201A},
     {"ldquo", 0x201C},  {"rdquo", 0x201D},  {"bdquo", 0x201E},  {"dagger", 0x2020}, {"Dagger", 0x2021},
     {"bull", 0x2022},   {"hellip", 0x2026}, {"permil", 0x2030}, {"prime", 0x2032},  {"lsaquo", 0x2039},
     {"rsaquo", 0x203A}, {"euro", 0x20AC},   {"trade", 0x2122},  {"larr", 0x2190},   {"uarr", 0x2191},
     {"rarr", 0x2192},   {"darr", 0x2193},   {"harr", 0x2194},   {"minus", 0x2212},  {"star", 0x2606},
     {"hearts", 0x2665}, {"check", 0x2713}});

// What browsers show for the numeric references of the C1 controls (U+0080 to U+009F): windows-1252.
constexpr std::array<char16_t, 32> kWindows1252{0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
                                                0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D,   0x017D, 0x8F,
                                                0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
                                                0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178};

constexpr char32_t kReplacement = 0xFFFD;
constexpr char32_t kSpace = U' ';
constexpr char32_t kNothing = 0;  // a code point that shows nothing (soft hyphen, zero width characters)

// Spaces that do not break in a browser are spaces here: the text is not justified. Invisible characters vanish.
[[nodiscard]] constexpr char32_t Displayed(char32_t codePoint) noexcept {
  switch (codePoint) {
    case 0xA0:    // no-break space
    case 0x2002:  // en space
    case 0x2003:  // em space
    case 0x2007:  // figure space
    case 0x2009:  // thin space
    case 0x202F:  // narrow no-break space (French punctuation)
      return kSpace;
    case 0xAD:    // soft hyphen
    case 0x200B:  // zero width space
    case 0x200C:  // zero width non-joiner
    case 0x200D:  // zero width joiner
    case 0x200E:  // left-to-right mark
    case 0x200F:  // right-to-left mark
    case 0xFEFF:  // zero width no-break space (byte order mark)
      return kNothing;
    default:
      return codePoint;
  }
}

// Reads the character reference at the start of 'text' (just after its '&'), terminated by ';'. Returns its length
// (';' included), 0 if it is not one: the '&' is then a character of the text.
[[nodiscard]] std::size_t ReadReference(std::string_view text, char32_t& codePoint) noexcept {
  static constexpr std::size_t kMaxLength = 10;  // "#x10FFFF;", "thinsp;"
  const std::size_t semicolon = text.substr(0, kMaxLength).find(';');
  if (semicolon == kNpos || semicolon < 2) {
    return 0;
  }
  const std::string_view name = text.substr(0, semicolon);
  if (name[0] == '#') {
    const bool hex = (name[1] | 0x20) == 'x';
    const std::string_view digits = name.substr(hex ? 2 : 1);
    char32_t value = 0;
    if (hex) {
      if (digits.empty() || ReadHex(digits, digits.size(), value) != digits.size()) {
        return 0;
      }
    } else {
      for (const char ch : digits) {
        if (!aeronet::isdigit(ch)) {
          return 0;
        }
        value = (value * 10) + static_cast<char32_t>(ch - '0');
      }
    }
    if (value >= 0x80 && value < 0xA0) {
      value = kWindows1252[value - 0x80];
    } else if (value == 0 || value > 0x10FFFF || (value >= 0xD800 && value < 0xE000)) {
      value = kReplacement;
    }
    codePoint = value;
    return semicolon + 1;
  }
  if (const auto it = std::ranges::find(kLatin1Entities, name); it != kLatin1Entities.end()) {
    codePoint = static_cast<char32_t>(0xA0 + (it - kLatin1Entities.begin()));
    return semicolon + 1;
  }
  if (const auto it = std::ranges::find(kOtherEntities, name, &NamedEntity::name); it != kOtherEntities.end()) {
    codePoint = it->codePoint;
    return semicolon + 1;
  }
  return 0;
}

// The UTF-8 sequence of a space or of an invisible character at the start of 'text' (see Displayed()): its length, 0
// for any other character.
[[nodiscard]] std::size_t SpecialSequence(std::string_view text, char32_t& codePoint) noexcept {
  const auto byte = [text](std::size_t idx) { return static_cast<unsigned char>(text[idx]); };
  if (text.size() >= 2 && byte(0) == 0xC2 && (byte(1) == 0xA0 || byte(1) == 0xAD)) {
    codePoint = byte(1);
    return 2;
  }
  if (text.size() >= 3 && ((byte(0) == 0xE2 && byte(1) == 0x80) || (byte(0) == 0xEF && byte(1) == 0xBB))) {
    codePoint = (byte(0) == 0xE2 ? 0x2000 : 0xFEC0) | (byte(2) & 0x3FU);
    if (Displayed(codePoint) != codePoint) {
      return 3;
    }
  }
  return 0;
}

// Replaces the contents of 'out' by 'text' with its character references decoded, its non-breaking spaces turned into
// spaces and its invisible characters removed. The result is never longer than 'text': a single allocation at most.
void Decode(std::string_view text, RawChars& out) {
  out.clear();
  out.ensureAvailableCapacity(text.size());
  char* pOut = out.data();
  for (std::size_t pos = 0; pos < text.size();) {
    const char ch = text[pos];
    char32_t codePoint = 0;
    std::size_t length = 0;
    if (ch == '&') {
      const std::size_t referenceLength = ReadReference(text.substr(pos + 1), codePoint);
      length = referenceLength == 0 ? 0 : referenceLength + 1;
    } else if (static_cast<unsigned char>(ch) >= 0xC2) {
      length = SpecialSequence(text.substr(pos), codePoint);
    }
    if (length == 0) {
      *pOut++ = ch;
      ++pos;
      continue;
    }
    pos += length;
    codePoint = Displayed(codePoint);
    if (codePoint != kNothing) {
      pOut = AppendUtf8(codePoint, pOut);
    }
  }
  out.setSize(static_cast<RawChars::size_type>(pOut - out.data()));
}

// 'value' if it has a non blank character, else 'fallback'.
[[nodiscard]] constexpr std::string_view NonBlankOr(std::string_view value, std::string_view fallback) noexcept {
  return Trim(value).empty() ? fallback : value;
}

// Appends the words of 'text' to 'out', separated by one space.
void AppendCollapsed(std::string_view text, RawChars& out) {
  const std::size_t start = out.size();
  for (std::size_t pos = 0; pos < text.size();) {
    while (pos < text.size() && aeronet::isspace(text[pos])) {
      ++pos;
    }
    std::size_t end = pos;
    while (end < text.size() && !aeronet::isspace(text[end])) {
      ++end;
    }
    if (end != pos) {
      AppendAll(out, std::string_view{out.size() == start ? "" : " "}, text.substr(pos, end - pos));
    }
    pos = end;
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// Tags

struct Attribute {
  std::string_view name;
  std::string_view value;
};

// Reads the attribute of a tag at 'pos' in 'html' and moves 'pos' after it. Returns false at the end of the tag: 'pos'
// is then on its '>', or at the end of 'html'.
bool NextAttribute(std::string_view html, std::size_t& pos, Attribute& attr) noexcept {
  const auto skipSpaces = [html](std::size_t idx) {
    while (idx < html.size() && aeronet::isspace(html[idx])) {
      ++idx;
    }
    return idx;
  };
  while (pos < html.size() && (aeronet::isspace(html[pos]) || html[pos] == '/')) {
    ++pos;
  }
  if (pos >= html.size() || html[pos] == '>') {
    return false;
  }
  const std::size_t nameBegin = pos++;  // a leading '=' is part of the name
  while (pos < html.size() && !aeronet::isspace(html[pos]) && html[pos] != '/' && html[pos] != '>' &&
         html[pos] != '=') {
    ++pos;
  }
  attr.name = html.substr(nameBegin, pos - nameBegin);
  attr.value = {};
  std::size_t idx = skipSpaces(pos);
  if (idx == html.size() || html[idx] != '=') {
    return true;
  }
  idx = skipSpaces(idx + 1);
  if (idx < html.size() && (html[idx] == '"' || html[idx] == '\'')) {
    const std::size_t close = std::min(html.find(html[idx], idx + 1), html.size());
    attr.value = html.substr(idx + 1, close - idx - 1);
    pos = std::min(close + 1, html.size());
    return true;
  }
  const std::size_t valueBegin = idx;
  while (idx < html.size() && !aeronet::isspace(html[idx]) && html[idx] != '>') {
    ++idx;
  }
  attr.value = html.substr(valueBegin, idx - valueBegin);
  pos = idx;
  return true;
}

// A start or an end tag.
struct Tag {
  // Looks for the attribute 'attrName' (ASCII case-insensitive). Returns whether it is present, its raw value in
  // 'attrValue'.
  bool find(std::string_view attrName, std::string_view& attrValue) const noexcept {
    Attribute attr;
    for (std::size_t pos = 0; NextAttribute(attributes, pos, attr);) {
      if (aeronet::CaseInsensitiveEqual(attr.name, attrName)) {
        attrValue = attr.value;
        return true;
      }
    }
    return false;
  }

  [[nodiscard]] bool has(std::string_view attrName) const noexcept {
    std::string_view attrValue;
    return find(attrName, attrValue);
  }

  // The raw value of the attribute 'attrName', empty if absent.
  [[nodiscard]] std::string_view value(std::string_view attrName) const noexcept {
    std::string_view attrValue;
    return find(attrName, attrValue) ? attrValue : std::string_view{};
  }

  std::string_view name;
  std::string_view attributes;  // the raw text of the attributes
  std::size_t end{0};           // position after the '>' in the document
  bool selfClosing{false};
  bool complete{false};  // false for a tag cut by the end of the document (ignored, as by browsers)
};

// Reads the tag whose name starts at 'pos' in 'html' (after "<" or "</").
Tag ReadTag(std::string_view html, std::size_t pos) noexcept {
  Tag tag;
  const std::size_t nameBegin = pos;
  while (pos < html.size() && !aeronet::isspace(html[pos]) && html[pos] != '/' && html[pos] != '>') {
    ++pos;
  }
  tag.name = html.substr(nameBegin, pos - nameBegin);
  const std::size_t attributesBegin = pos;
  Attribute attr;
  while (NextAttribute(html, pos, attr)) {
  }
  tag.attributes = html.substr(attributesBegin, pos - attributesBegin);
  tag.selfClosing = tag.attributes.ends_with('/');
  tag.complete = pos < html.size();
  tag.end = std::min(pos + 1, html.size());
  return tag;
}

// Whether an inline style hides the element: 'display: none' or 'visibility: hidden'.
[[nodiscard]] bool StyleHides(std::string_view style) noexcept {
  static constexpr std::array<std::array<std::string_view, 2>, 2> kHiding{
      {{"display", "none"}, {"visibility", "hidden"}}};
  for (const auto& [property, value] : kHiding) {
    for (std::size_t pos = FindIgnoreCase(style, property); pos != kNpos;
         pos = FindIgnoreCase(style, property, pos + property.size())) {
      const std::string_view rest = Trim(style.substr(pos + property.size()));
      if (rest.starts_with(':') && StartsWithIgnoreCase(Trim(rest.substr(1)), value)) {
        return true;
      }
    }
  }
  return false;
}

// How an element is rendered.
enum class Element : std::uint8_t {
  other,  // inline, or no rendering of its own (span, b, html, body, tbody...)
  block,  // on its own lines
  // The elements whose end tag is optional, from paragraph to option.
  paragraph,  // on its own lines, a blank line around
  listItem,
  descriptionTerm,  // dt
  description,      // dd
  row,
  cell,
  option,
  // The void elements (no contents, no end tag), from lineBreak to empty.
  lineBreak,
  rule,
  image,
  input,
  empty,    // without rendering (meta, link, wbr...)
  heading,  // h1 to h6
  list,     // ul, menu
  orderedList,
  descriptionList,  // dl
  quote,
  pre,
  code,
  table,
  link,
  button,
  select,
  dialog,
  noscript,
  hidden,    // not rendered, with its contents (template, video...)
  foreign,   // svg and math: hidden too, and empty when self-closing (<svg/>)
  rawText,   // its contents are text, not rendered (script, style...)
  textArea,  // its contents are text, shown as a form field
  title,
};

struct ElementInfo {
  std::string_view name;
  Element element;
};

// Sorted by name.
constexpr auto kElements = std::to_array<ElementInfo>({
    {"a", Element::link},
    {"address", Element::block},
    {"area", Element::empty},
    {"article", Element::block},
    {"aside", Element::block},
    {"audio", Element::hidden},
    {"base", Element::empty},
    {"blockquote", Element::quote},
    {"br", Element::lineBreak},
    {"button", Element::button},
    {"canvas", Element::hidden},
    {"caption", Element::block},
    {"center", Element::block},
    {"code", Element::code},
    {"col", Element::empty},
    {"datalist", Element::hidden},
    {"dd", Element::description},
    {"details", Element::block},
    {"dialog", Element::dialog},
    {"div", Element::block},
    {"dl", Element::descriptionList},
    {"dt", Element::descriptionTerm},
    {"embed", Element::empty},
    {"fieldset", Element::block},
    {"figcaption", Element::block},
    {"figure", Element::block},
    {"footer", Element::block},
    {"form", Element::block},
    {"h1", Element::heading},
    {"h2", Element::heading},
    {"h3", Element::heading},
    {"h4", Element::heading},
    {"h5", Element::heading},
    {"h6", Element::heading},
    {"header", Element::block},
    {"hgroup", Element::block},
    {"hr", Element::rule},
    {"iframe", Element::rawText},
    {"img", Element::image},
    {"input", Element::input},
    {"kbd", Element::code},
    {"keygen", Element::empty},
    {"legend", Element::block},
    {"li", Element::listItem},
    {"link", Element::empty},
    {"main", Element::block},
    {"math", Element::foreign},
    {"menu", Element::list},
    {"meta", Element::empty},
    {"nav", Element::block},
    {"noembed", Element::rawText},
    {"noframes", Element::rawText},
    {"noscript", Element::noscript},
    {"object", Element::hidden},
    {"ol", Element::orderedList},
    {"option", Element::option},
    {"p", Element::paragraph},
    {"param", Element::empty},
    {"plaintext", Element::rawText},
    {"pre", Element::pre},
    {"samp", Element::code},
    {"script", Element::rawText},
    {"search", Element::block},
    {"section", Element::block},
    {"select", Element::select},
    {"source", Element::empty},
    {"style", Element::rawText},
    {"summary", Element::block},
    {"svg", Element::foreign},
    {"table", Element::table},
    {"td", Element::cell},
    {"template", Element::hidden},
    {"textarea", Element::textArea},
    {"th", Element::cell},
    {"title", Element::title},
    {"tr", Element::row},
    {"track", Element::empty},
    {"tt", Element::code},
    {"ul", Element::list},
    {"video", Element::hidden},
    {"wbr", Element::empty},
    {"xmp", Element::rawText},
});

static_assert(std::ranges::is_sorted(kElements, {}, &ElementInfo::name));

[[nodiscard]] Element ElementOf(std::string_view name) noexcept {
  static constexpr std::size_t kMaxLength = 10;  // "blockquote", "figcaption"
  if (name.size() > kMaxLength) {
    return name.contains('-') ? Element::block : Element::other;
  }
  std::array<char, kMaxLength> buffer{};
  std::ranges::transform(name, buffer.begin(), [](char ch) { return aeronet::tolower(ch); });
  const std::string_view lower(buffer.data(), name.size());
  const auto it = std::ranges::lower_bound(kElements, lower, {}, &ElementInfo::name);
  if (it != kElements.end() && it->name == lower) {
    return it->element;
  }
  // A custom element (<product-card>) is a component: most often a block.
  return lower.contains('-') ? Element::block : Element::other;
}

// The elements without contents nor end tag.
[[nodiscard]] constexpr bool IsVoid(Element element) noexcept {
  return element >= Element::lineBreak && element <= Element::empty;
}

// The elements whose end tag is optional: a hidden one is shown, it might never be closed.
[[nodiscard]] constexpr bool EndTagOptional(Element element) noexcept {
  return element >= Element::paragraph && element <= Element::option;
}

// ---------------------------------------------------------------------------------------------------------------------
// Rendering

class Renderer {
 public:
  Renderer(RawChars& out, amc::vector<Token>& spans, HtmlTextOptions options)
      : _out(out), _spans(spans), _options(options), _startSize(out.size()) {}

  void render(std::string_view html) {
    std::size_t pos = 0;
    while (pos < html.size()) {
      const std::size_t lt = std::min(html.find('<', pos), html.size());
      text(html.substr(pos, lt - pos));
      pos = lt == html.size() ? lt : markup(html, lt);
    }
  }

 private:
  static constexpr std::uint32_t kMaxIndent = 40;
  static constexpr std::string_view kEmptyField = "[ ]";

  // An open list.
  struct List {
    std::int32_t next;  // the number of its next item
    bool ordered;
  };

  // Reads the markup at 'lt' (a '<'), returns the position after it.
  std::size_t markup(std::string_view html, std::size_t lt) {
    const std::size_t next = lt + 1;
    const char ch = next < html.size() ? html[next] : '\0';
    if (IsAsciiAlpha(ch)) {
      const Tag tag = ReadTag(html, next);
      return tag.complete ? startTag(html, tag) : tag.end;
    }
    if (ch == '/' && next + 1 < html.size() && IsAsciiAlpha(html[next + 1])) {
      const Tag tag = ReadTag(html, next + 1);
      if (tag.complete) {
        endTag(tag.name);
      }
      return tag.end;
    }
    if (ch == '!' && html.substr(next).starts_with("!--")) {
      const std::size_t bodyBegin = next + 3;
      // "<!-->" and "<!--->" are empty comments.
      for (std::string_view abrupt : {std::string_view{">"}, std::string_view{"->"}}) {
        if (html.substr(bodyBegin).starts_with(abrupt)) {
          return bodyBegin + abrupt.size();
        }
      }
      const std::size_t close = html.find("-->", bodyBegin);
      return close == kNpos ? html.size() : close + 3;
    }
    if (ch == '!' || ch == '?' || ch == '/') {
      // A doctype, a processing instruction, a CDATA section, an invalid end tag: ignored up to its '>'.
      return std::min(html.find('>', next), html.size() - 1) + 1;
    }
    text("<");
    return next;
  }

  std::size_t startTag(std::string_view html, const Tag& tag) {
    const Element element = ElementOf(tag.name);
    if (element == Element::rawText || element == Element::textArea || element == Element::title ||
        (element == Element::noscript && _options.scripting)) {
      // The contents up to the end tag are text, whatever they look like.
      const std::size_t contentEnd = FindEndTag(html, tag.end, tag.name);
      const std::size_t end = contentEnd == html.size() ? contentEnd : ReadTag(html, contentEnd + 2).end;
      if (_skipDepth == 0 && !_inSelect) {
        rawText(element, tag, html.substr(tag.end, contentEnd - tag.end));
      }
      return end;
    }
    if (_skipDepth != 0) {
      if (!(_skipForeign && tag.selfClosing) && aeronet::CaseInsensitiveEqual(tag.name, _skipName)) {
        ++_skipDepth;
      }
      return tag.end;
    }
    if (_inSelect) {
      if (element == Element::option) {
        // The selected option is shown, else the first one.
        _captureOption = tag.has("selected") || _nbOptions == 0;
        if (_captureOption) {
          _selectText.clear();
        }
        ++_nbOptions;
      }
      return tag.end;
    }
    const bool hidden = tag.has("hidden") || StyleHides(tag.value("style")) ||
                        (element == Element::dialog && !tag.has("open")) ||
                        (element == Element::input && aeronet::CaseInsensitiveEqual(tag.value("type"), "hidden"));
    if (element == Element::hidden || element == Element::foreign || (hidden && !EndTagOptional(element))) {
      // Browsers ignore the '/' of '<div/>': only a foreign element is empty when self-closing.
      if (!IsVoid(element) && !(element == Element::foreign && tag.selfClosing)) {
        _skipName = tag.name;
        _skipForeign = element == Element::foreign;
        _skipDepth = 1;
      }
      return tag.end;
    }
    openElement(element, tag);
    return tag.end;
  }

  // The position of the end tag of the raw text element 'name' whose contents start at 'pos' ("</name" followed by a
  // space, '/' or '>'), or the end of 'html'.
  static std::size_t FindEndTag(std::string_view html, std::size_t pos, std::string_view name) noexcept {
    for (pos = html.find("</", pos); pos != kNpos; pos = html.find("</", pos + 2)) {
      const std::size_t after = pos + 2 + name.size();
      if (aeronet::CaseInsensitiveEqual(html.substr(pos + 2, name.size()), name) &&
          (after == html.size() || aeronet::isspace(html[after]) || html[after] == '/' || html[after] == '>')) {
        return pos;
      }
    }
    return html.size();
  }

  void rawText(Element element, const Tag& tag, std::string_view content) {
    if (element == Element::title) {
      if (!hasOutput() && !_titleDone) {
        writeFieldText(content, {}, {}, html_text::kHeading);
        requestBreaks(2);
      }
      _titleDone = true;
    } else if (element == Element::textArea) {
      writeFieldText(NonBlankOr(content, tag.value("placeholder")), "[", "]", html_text::kControl, kEmptyField);
    }
  }

  void openElement(Element element, const Tag& tag) {
    switch (element) {
      case Element::block:
      case Element::dialog:
      case Element::noscript:
        requestBreaks(1);
        break;
      case Element::paragraph:
      case Element::table:
        requestBreaks(2);
        break;
      case Element::descriptionList:
        requestBreaks(2);
        _inDescription = false;
        break;
      case Element::descriptionTerm:
        requestBreaks(1);
        _inDescription = false;
        break;
      case Element::heading:
        requestBreaks(2);
        _headingLevel = static_cast<std::uint8_t>(tag.name[1] - '0');
        _headingPrefixPending = true;
        break;
      case Element::list:
      case Element::orderedList: {
        requestBreaks(_lists.empty() ? 2 : 1);
        static constexpr std::int32_t kMaxStart = 1 << 30;  // the numbers never overflow
        const std::string_view start = Trim(tag.value("start"));
        std::int32_t next = 1;
        if (std::from_chars(start.data(), start.data() + start.size(), next).ec != std::errc{}) {
          next = 1;
        }
        _lists.push_back({.next = std::clamp(next, -kMaxStart, kMaxStart), .ordered = element == Element::orderedList});
        break;
      }
      case Element::listItem:
        requestBreaks(1);
        _bullet.clear();
        if (_lists.empty() || !_lists.back().ordered) {
          _bullet.append(std::string_view{"- "});
        } else {
          AppendAll(_bullet, _lists.back().next++, ". ");
        }
        break;
      case Element::description:
        requestBreaks(1);
        _inDescription = true;
        break;
      case Element::quote:
        requestBreaks(2);
        ++_quoteDepth;
        break;
      case Element::pre:
        requestBreaks(2);
        ++_preDepth;
        _preStart = true;
        break;
      case Element::code:
        ++_codeDepth;
        break;
      case Element::row:
        requestBreaks(1);
        _nbCells = 0;
        break;
      case Element::cell:
        _cellSeparatorPending = _nbCells++ != 0;
        break;
      case Element::link:
        _inLink = tag.has("href");
        break;
      case Element::lineBreak:
        addBreak();
        break;
      case Element::rule:
        requestBreaks(2);
        writeWord("---", html_text::kMarker);
        requestBreaks(2);
        break;
      case Element::image:
        writeFieldText(tag.value("alt"), "[image: ", "]", html_text::kImage);
        break;
      case Element::input:
        input(tag);
        break;
      case Element::button:
        _pendingSpace = _pendingSpace || _lineHasContent;
        _inButton = true;
        _buttonWritten = false;
        _buttonLabel = tag.has("aria-label") ? tag.value("aria-label") : tag.value("title");
        break;
      case Element::select:
        _inSelect = true;
        _captureOption = false;
        _nbOptions = 0;
        _selectText.clear();
        break;
      default:
        break;  // inline, or rendered by its contents only
    }
  }

  void endTag(std::string_view name) {
    const Element element = ElementOf(name);
    if (_skipDepth != 0) {
      _skipDepth -= aeronet::CaseInsensitiveEqual(name, _skipName) ? 1U : 0U;
      return;
    }
    if (_inSelect) {
      if (element == Element::select) {
        _inSelect = false;
        writeFieldText(_selectText, "[", "]", html_text::kControl, kEmptyField);
      } else if (element == Element::option) {
        _captureOption = false;
      }
      return;
    }
    switch (element) {
      case Element::block:
      case Element::dialog:
      case Element::noscript:
      case Element::descriptionTerm:
      case Element::listItem:
      case Element::row:
        requestBreaks(1);
        break;
      case Element::paragraph:
      case Element::table:
        requestBreaks(2);
        break;
      case Element::descriptionList:
        requestBreaks(2);
        _inDescription = false;
        break;
      case Element::heading:
        requestBreaks(2);
        _headingLevel = 0;
        _headingPrefixPending = false;
        break;
      case Element::list:
      case Element::orderedList:
        if (!_lists.empty()) {
          _lists.pop_back();
        }
        requestBreaks(_lists.empty() ? 2 : 1);
        break;
      case Element::description:
        requestBreaks(1);
        _inDescription = false;
        break;
      case Element::quote:
        requestBreaks(2);
        _quoteDepth -= _quoteDepth == 0 ? 0U : 1U;
        break;
      case Element::pre:
        requestBreaks(2);
        _preDepth -= _preDepth == 0 ? 0U : 1U;
        break;
      case Element::code:
        _codeDepth -= _codeDepth == 0 ? 0U : 1U;
        break;
      case Element::link:
        _inLink = false;
        break;
      case Element::lineBreak:
        addBreak();  // </br> is a <br> for browsers
        break;
      case Element::button:
        if (std::exchange(_inButton, false)) {
          if (_buttonWritten) {
            append("]", html_text::kControl);
            _pendingSpace = true;
          } else {
            writeFieldText(_buttonLabel, "[", "]", html_text::kControl);  // an icon: its accessible name
          }
        }
        break;
      default:
        break;
    }
  }

  void input(const Tag& tag) {
    const std::string_view type = Trim(tag.value("type"));
    const auto is = [type](std::string_view name) { return aeronet::CaseInsensitiveEqual(type, name); };
    if (is("checkbox") || is("radio")) {
      const bool checked = tag.has("checked");
      writeAtom(is("radio") ? (checked ? "(x)" : "( )") : (checked ? "[x]" : "[ ]"), html_text::kControl);
      return;
    }
    const std::string_view value = tag.value("value");
    if (is("submit") || is("reset") || is("button") || is("image")) {
      const std::string_view byDefault = is("submit") ? "Submit" : is("reset") ? "Reset" : tag.value("alt");
      writeFieldText(NonBlankOr(value, byDefault), "[", "]", html_text::kControl);
      return;
    }
    if (is("file")) {
      writeAtom("[file]", html_text::kControl);
      return;
    }
    // Never the value of a password.
    writeFieldText(is("password") ? tag.value("placeholder") : NonBlankOr(value, tag.value("placeholder")), "[", "]",
                   html_text::kControl, kEmptyField);
  }

  // Writes 'prefix', the decoded and collapsed 'raw', then 'suffix' as one word - or the words of 'raw' without prefix,
  // which can be wrapped. Writes 'whenEmpty' instead when 'raw' is blank (nothing if it is empty too).
  void writeFieldText(std::string_view raw, std::string_view prefix, std::string_view suffix, TokenKind kind,
                      std::string_view whenEmpty = {}) {
    Decode(raw, _text);
    _field.clear();
    _field.append(prefix);
    AppendCollapsed(_text, _field);
    if (_field.size() == prefix.size()) {
      if (!whenEmpty.empty()) {
        writeAtom(whenEmpty, kind);
      }
      return;
    }
    _field.append(suffix);
    if (prefix.empty()) {
      words(_field, kind);
    } else {
      writeAtom(_field, kind);
    }
  }

  // Writes a form field or an image: a word separated by spaces from the text around it on its line.
  void writeAtom(std::string_view atom, TokenKind kind) {
    _pendingSpace = _pendingSpace || _lineHasContent;
    writeWord(atom, kind);
    _pendingSpace = true;
  }

  // A text node.
  void text(std::string_view raw) {
    if (raw.empty() || _skipDepth != 0) {
      return;
    }
    if (_inSelect) {
      if (_captureOption) {
        AppendAll(_selectText, raw, ' ');  // decoded when written
      }
      return;
    }
    Decode(raw, _text);
    if (_preDepth != 0) {
      preText(_text);
    } else {
      words(_text, textKind());
    }
  }

  // Writes the words of 'text', its whitespace collapsed.
  void words(std::string_view text, TokenKind kind) {
    for (std::size_t pos = 0; pos < text.size();) {
      if (aeronet::isspace(text[pos])) {
        _pendingSpace = _pendingSpace || _lineHasContent;
        ++pos;
        continue;
      }
      std::size_t end = pos + 1;
      while (end < text.size() && !aeronet::isspace(text[end])) {
        ++end;
      }
      writeWord(text.substr(pos, end - pos), kind);
      pos = end;
    }
  }

  // The text of a <pre>, as it is: its lines become lines (the first line break, just after <pre>, is ignored).
  void preText(std::string_view text) {
    if (std::exchange(_preStart, false) && text.starts_with('\n')) {
      text.remove_prefix(1);
    }
    for (std::size_t pos = 0;;) {
      const std::size_t newline = std::min(text.find('\n', pos), text.size());
      std::string_view line = text.substr(pos, newline - pos);
      if (line.ends_with('\r')) {
        line.remove_suffix(1);
      }
      if (!line.empty()) {
        beginWord(0, html_text::kCode);
        append(line, html_text::kCode);
        _lineHasContent = true;
      }
      if (newline == text.size()) {
        break;
      }
      if (hasOutput()) {
        ++_pendingBreaks;  // not limited: the blank lines of a <pre> are kept
        _pendingSpace = false;
      }
      pos = newline + 1;
    }
  }

  [[nodiscard]] TokenKind textKind() const noexcept {
    if (_inButton) {
      return html_text::kControl;
    }
    if (_inLink) {
      return html_text::kLink;
    }
    if (_headingLevel != 0) {
      return html_text::kHeading;
    }
    return _codeDepth != 0 ? html_text::kCode : TokenKind::plain;
  }

  [[nodiscard]] bool hasOutput() const noexcept { return _out.size() != _startSize; }

  // Asks for 'count' line breaks (2: a blank line) before the next word. Several requests do not add up.
  void requestBreaks(std::uint32_t count) noexcept {
    if (hasOutput()) {
      _pendingBreaks = std::max(_pendingBreaks, count);
      _pendingSpace = false;
    }
  }

  // A <br>: one more line break (at most a blank line out of a <pre>).
  void addBreak() noexcept {
    if (hasOutput()) {
      _pendingBreaks = _preDepth != 0 ? _pendingBreaks + 1 : std::min(_pendingBreaks + 1, 2U);
      _pendingSpace = false;
    }
  }

  // Writes a word (an unbreakable text: a button label can contain spaces).
  void writeWord(std::string_view word, TokenKind kind) {
    const bool openButton = _inButton && !_buttonWritten && kind == html_text::kControl;
    beginWord(CountCodePoints(word) + (openButton ? 1 : 0), kind);
    if (openButton) {
      append("[", html_text::kControl);
      _buttonWritten = true;
    }
    append(word, kind);
    _lineHasContent = true;
  }

  // Moves to where the next word of 'columns' characters goes: after the pending line breaks, the prefix of a new
  // line, or a space - or a line break if the word does not fit on the line.
  void beginWord(std::uint32_t columns, TokenKind kind) {
    if (_pendingBreaks != 0) {
      for (; _pendingBreaks != 0; --_pendingBreaks) {
        _out.push_back('\n');
      }
      _lineHasContent = false;
      _column = 0;
      _cellSeparatorPending = false;
    }
    if (!_lineHasContent) {
      writeLinePrefix();
    } else if (_cellSeparatorPending) {
      append(" | ", html_text::kMarker);
    } else if (_pendingSpace) {
      if (_preDepth == 0 && _column + 1 + columns > _options.wrapColumns) {
        _out.push_back('\n');
        _column = 0;
        writeLinePrefix();
      } else {
        // Colored when it joins two words of a colored run (the words of a link): one span for the run.
        const bool joins =
            !_spans.empty() && _spans.back().kind == kind && _spans.back().begin + _spans.back().length == _out.size();
        append(" ", joins ? kind : TokenKind::plain);
      }
    }
    _pendingSpace = false;
    _cellSeparatorPending = false;
  }

  // The indentation of a new line, then the bullet of a list item or the '#' of a heading, if pending.
  void writeLinePrefix() {
    static constexpr std::string_view kSpaces = "                                        ";
    static_assert(kSpaces.size() == kMaxIndent);
    std::uint32_t indent =
        (2 * static_cast<std::uint32_t>(_lists.size())) + (2 * _quoteDepth) + (_inDescription ? 2U : 0U);
    if (!_bullet.empty() && !_lists.empty()) {
      indent -= 2;  // the bullet takes the last two columns of its list
    }
    append(kSpaces.substr(0, std::min(indent, kMaxIndent)), TokenKind::plain);
    if (!_bullet.empty()) {
      append(_bullet, html_text::kMarker);
      _bullet.clear();
    }
    if (_headingPrefixPending) {
      static constexpr std::string_view kHashes = "###### ";
      append(kHashes.substr(6 - std::min<std::size_t>(_headingLevel, 6)), html_text::kHeading);
      _headingPrefixPending = false;
    }
  }

  // Appends 'text' to the output, extending the last span or adding one for a colored kind.
  void append(std::string_view text, TokenKind kind) {
    const auto begin = static_cast<std::uint32_t>(_out.size());
    _out.append(text);
    _column += CountCodePoints(text);
    if (kind == TokenKind::plain) {
      return;
    }
    if (!_spans.empty() && _spans.back().kind == kind && _spans.back().begin + _spans.back().length == begin) {
      _spans.back().length += static_cast<std::uint32_t>(text.size());
    } else {
      _spans.push_back({.begin = begin, .length = static_cast<std::uint32_t>(text.size()), .kind = kind});
    }
  }

  RawChars& _out;
  amc::vector<Token>& _spans;
  RawChars _text;        // the decoded text being written
  RawChars _field;       // a form field, an image
  RawChars _selectText;  // the selected option of the current <select>
  RawChars32 _bullet;    // of the list item whose first word is pending
  amc::SmallVector<List, 8> _lists;
  std::string_view _skipName;  // the hidden element being skipped
  std::string_view _buttonLabel;
  HtmlTextOptions _options;
  std::size_t _startSize;
  std::uint32_t _skipDepth{0};
  std::uint32_t _pendingBreaks{0};
  std::uint32_t _column{0};
  std::uint32_t _quoteDepth{0};
  std::uint32_t _preDepth{0};
  std::uint32_t _codeDepth{0};
  std::uint32_t _nbCells{0};
  std::uint32_t _nbOptions{0};
  std::uint8_t _headingLevel{0};
  bool _headingPrefixPending{false};
  bool _pendingSpace{false};
  bool _lineHasContent{false};
  bool _cellSeparatorPending{false};
  bool _inDescription{false};
  bool _inLink{false};
  bool _inButton{false};
  bool _buttonWritten{false};
  bool _inSelect{false};
  bool _captureOption{false};
  bool _preStart{false};
  bool _titleDone{false};
  bool _skipForeign{false};
};

}  // namespace

void RenderHtmlText(std::string_view html, RawChars& out, amc::vector<Token>& spans, HtmlTextOptions options) {
  Renderer(out, spans, options).render(html);
}

}  // namespace zalie
