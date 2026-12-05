#include "zalie/html-text.hpp"

#include <gtest/gtest.h>

#include <amc/vector.hpp>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "zalie/exchange.hpp"
#include "zalie/raw-chars.hpp"
#include "zalie/syntax.hpp"
#include "zalie/text-document.hpp"

namespace zalie {
namespace {

struct Rendered {
  // The texts of the spans of 'kind', in order.
  [[nodiscard]] std::vector<std::string> spansOf(TokenKind kind) const {
    std::vector<std::string> texts;
    for (const Token& span : spans) {
      if (span.kind == kind) {
        texts.emplace_back(std::string_view(text).substr(span.begin, span.length));
      }
    }
    return texts;
  }

  RawChars text;
  amc::vector<Token> spans;
};

Rendered Render(std::string_view html, HtmlTextOptions options = {}) {
  Rendered rendered;
  RenderHtmlText(html, rendered.text, rendered.spans, options);
  // The spans are ordered, do not overlap and are within the text.
  std::size_t end = 0;
  for (const Token& span : rendered.spans) {
    EXPECT_GE(span.begin, end);
    EXPECT_GT(span.length, 0U);
    end = span.begin + span.length;
  }
  EXPECT_LE(end, rendered.text.size());
  return rendered;
}

std::string Text(std::string_view html, HtmlTextOptions options = {}) {
  return std::string(std::string_view(Render(html, options).text));
}

using Texts = std::vector<std::string>;

TEST(HtmlText, CollapsesTheWhitespace) {
  EXPECT_EQ(Text(""), "");
  EXPECT_EQ(Text("  Hello \n\t world  "), "Hello world");
  EXPECT_EQ(Text("<span>a</span><b>b</b> <i> c </i>"), "ab c");
  EXPECT_EQ(Text("<div>  </div>"), "");
}

TEST(HtmlText, BlocksParagraphsAndLineBreaks) {
  EXPECT_EQ(Text("<div>a</div><div>b</div><section><div>c</div></section>"), "a\nb\nc");
  EXPECT_EQ(Text("<p>a</p><p>b</p>c"), "a\n\nb\n\nc");
  EXPECT_EQ(Text("<br>a<br>b<br><br><br>c</br>d"), "a\nb\n\nc\nd");
  EXPECT_EQ(Text("<div>a</div><br>b"), "a\n\nb");
  EXPECT_EQ(Text("<product-card>A</product-card><product-card>B</product-card>"), "A\nB");
  EXPECT_EQ(Text("<my-very-long-element>A</my-very-long-element>B"), "A\nB");
  EXPECT_EQ(Text("<verylongunknownname>A</verylongunknownname>B"), "AB");
  EXPECT_EQ(Text("<x-card>A</x-card>B<zzz>C</zzz>"), "A\nBC");
}

TEST(HtmlText, TitleAndHeadings) {
  const Rendered page = Render(
      "<!DOCTYPE html><html><head><title> Shop &amp;\n co </title><meta charset=utf-8><style>p { color: red }</style>"
      "<script>var html = '<p>not shown</p>';</script></head><body><h1>Hello</h1>"
      "<H2>Sub <a href=/x>link</a></H2>text<title>Not a title</title></body></html>");
  EXPECT_EQ(std::string_view(page.text), "Shop & co\n\n# Hello\n\n## Sub link\n\ntext");
  EXPECT_EQ(page.spansOf(html_text::kHeading), (Texts{"Shop & co", "# Hello", "## Sub"}));
  EXPECT_EQ(page.spansOf(html_text::kLink), (Texts{"link"}));

  EXPECT_EQ(Text("<p>x</p><title>Late</title>"), "x");
  EXPECT_EQ(Text("<title> </title><title>Second</title>x"), "x");
  EXPECT_EQ(Text("<h6>Six</h6><h3>T<h4>U</h4>"), "###### Six\n\n### T\n\n#### U");
}

TEST(HtmlText, Lists) {
  EXPECT_EQ(Text("<ul><li>a<li>b<ul><li>c</li></ul></li></ul><ol start=9><li>x</li><li>y</li></ol>after"),
            "- a\n- b\n  - c\n\n9. x\n10. y\n\nafter");
  EXPECT_EQ(Text("<li>orphan</li></ul></ol>x"), "- orphan\n\nx");
  EXPECT_EQ(Text("<ol start=abc><li>a</ol><ol start=' -2 '><li>b<li>c</ol>"), "1. a\n\n-2. b\n-1. c");
  EXPECT_EQ(Text("<menu><li>m</menu>"), "- m");
  // The lines of an item after its first one are aligned on its text.
  EXPECT_EQ(Text("<ul><li><p>a</p><p>b</p></li></ul>"), "- a\n\n  b");
  EXPECT_EQ(Text("<ul><li><h3>T</h3></li></ul>"), "- ### T");
  const Rendered list = Render("<ul><li>a</li></ul><ol><li>b</li></ol>");
  EXPECT_EQ(list.spansOf(html_text::kMarker), (Texts{"- ", "1. "}));
}

TEST(HtmlText, Tables) {
  const Rendered table = Render(
      "<table><caption>Fees</caption><tr><th>Name</th><th>Price</th></tr>"
      "<tr><td>A</td><td></td><td>3 &euro;</td></tr><tr><td><div>block</div></td><td>cell</td></tr></table>after");
  EXPECT_EQ(std::string_view(table.text), "Fees\nName | Price\nA | 3 \xE2\x82\xAC\nblock\ncell\n\nafter");
  EXPECT_EQ(table.spansOf(html_text::kMarker), (Texts{" | ", " | "}));
}

TEST(HtmlText, LinksAndImages) {
  const Rendered rendered = Render(
      "<a href='/x'>Go there</a> <a name=top>anchor</a> <A HREF=/y><img src=logo.png alt=' Zelda \n controller '></A>"
      "<img src=b.png alt=''><img src=c.png>end<img alt=last>");
  EXPECT_EQ(std::string_view(rendered.text), "Go there anchor [image: Zelda controller] end [image: last]");
  EXPECT_EQ(rendered.spansOf(html_text::kLink), (Texts{"Go there"}));
  EXPECT_EQ(rendered.spansOf(html_text::kImage), (Texts{"[image: Zelda controller]", "[image: last]"}));
}

TEST(HtmlText, FormControls) {
  const Rendered form = Render(
      "<form>Email<input type=hidden name=t value=1><input type=text placeholder='Your email'>"
      "<input type=password value=secret placeholder=Password><input type=password><input type=checkbox checked>"
      "<input type=CHECKBOX><input type=radio checked><input type=radio><input type=submit><input type=reset "
      "value=Clear>"
      "<input type=reset><input type=button><input type=image alt=Go><input type=file><input value=prefilled><input>"
      "<textarea placeholder=Comment></textarea><textarea>Some\n <b>text</b></textarea>"
      "<select><option>One<option selected>Two &amp; a half</option><option>Three</select>"
      "<select><optgroup label=g><option>First</option><option>Second</option></optgroup></select>"
      "<select><script>x</script></select>"
      "<button>Add to <b>cart</b></button><button aria-label=Close><svg><path/></svg></button>"
      "<button title=Menu></button><button></button>!</form>",
      {.wrapColumns = 1000, .scripting = false});
  EXPECT_EQ(std::string_view(form.text),
            "Email [Your email] [Password] [ ] [x] [ ] (x) ( ) [Submit] [Clear] [Reset] [Go] [file] [prefilled] [ ] "
            "[Comment] [Some <b>text</b>] [Two & a half] [First] [ ] [Add to cart] [Close] [Menu] !");
  const Texts controls = form.spansOf(html_text::kControl);
  ASSERT_EQ(controls.size(), 1U);  // contiguous: one span
  EXPECT_TRUE(controls[0].starts_with("[Your email]")) << controls[0];
}

TEST(HtmlText, ButtonsInText) {
  EXPECT_EQ(Text("Buy <button>Add <span>now</span></button>, then pay"), "Buy [Add now] , then pay");
  EXPECT_EQ(Text("a<button>b</button>c</button>d"), "a [b] cd");
  EXPECT_EQ(Text("<button><img alt=Cart></button>x"), "[image: Cart] x");
}

TEST(HtmlText, HiddenElements) {
  static constexpr std::string_view kPage =
      "<div hidden>no</div><p hidden>shown</p><div style='color:red; DISPLAY : none'>no<div>nested</div>still no"
      "</div><span style='visibility:hidden'>no</span><span style='display: block'>visible</span>"
      "<template><p>no</p></template><svg><title>no</title><svg/><text>no</text></svg><math>no</math>"
      "<dialog>no</dialog><dialog open>yes</dialog><noscript>enable JS</noscript><img hidden alt=x><br hidden>end"
      "<video><p>fallback</p></video><select hidden><option>no</select><svg/><div hidden/>no<div/>no</div></div>"
      "<span style='display-mode: none'>shown</span>";
  EXPECT_EQ(Text(kPage), "shown\n\nvisible\nyes\nenable JS\nendshown");
  EXPECT_EQ(Text(kPage, {.wrapColumns = 100, .scripting = true}), "shown\n\nvisible\nyes\nendshown");
}

TEST(HtmlText, CommentsAndMarkupDeclarations) {
  EXPECT_EQ(Text("a<!-- <p>hidden</p> -->b<!---->c<!-->d<!--->e<!doctype html><?xml version='1.0'?>f"
                 "<![CDATA[x]]>g</ >h</>i< j 1 < 2 <"),
            "abcdefghi< j 1 < 2 <");
  EXPECT_EQ(Text("x<!-- never closed"), "x");
  EXPECT_EQ(Text("x<!never closed"), "x");
  EXPECT_EQ(Text("x<div class='never closed"), "x");
  EXPECT_EQ(Text("x<input value="), "x");
  EXPECT_EQ(Text("x<div"), "x");
  EXPECT_EQ(Text("x</div"), "x");
  EXPECT_EQ(Text("x</"), "x");
}

TEST(HtmlText, RawTextElements) {
  EXPECT_EQ(Text("<script>if (a</scriptx) { b = '</div>'; }</script>z"), "z");
  EXPECT_EQ(Text("<SCRIPT type=module>x</SCRIPT >y<style>p{}</style/>w"), "yw");
  EXPECT_EQ(Text("<iframe src=x><p>inner</p></iframe>after"), "after");
  EXPECT_EQ(Text("a<script>var x = 1"), "a");
  EXPECT_EQ(Text("a<script>x</script"), "a");
  EXPECT_EQ(Text("<div hidden><script>'</div>'</script>no</div>yes"), "yes");
}

TEST(HtmlText, PreformattedAndCode) {
  const Rendered pre = Render("<p>before</p><pre>\n  line 1\r\n\n  <b>line</b> 2\n</pre>after");
  EXPECT_EQ(std::string_view(pre.text), "before\n\n  line 1\n\n  line 2\n\nafter");
  EXPECT_EQ(pre.spansOf(html_text::kCode), (Texts{"  line 1", "  line 2"}));
  EXPECT_EQ(Text("<pre>a<br><br><br>b</pre>"), "a\n\n\nb");
  EXPECT_EQ(Text("x <pre>y</pre></pre></code>z"), "x\n\ny\n\nz");
  EXPECT_EQ(Text("<pre>\n\nx</pre>"), "x");
  // A field in a <pre> is not wrapped.
  EXPECT_EQ(Text("<pre>a<img alt=x>b</pre>", {.wrapColumns = 5, .scripting = false}), "a [image: x] b");

  const Rendered code = Render("Run <code>make  all</code> or <kbd>Ctrl</kbd>");
  EXPECT_EQ(std::string_view(code.text), "Run make all or Ctrl");
  EXPECT_EQ(code.spansOf(html_text::kCode), (Texts{"make all", "Ctrl"}));
}

TEST(HtmlText, QuotesAndDescriptions) {
  EXPECT_EQ(Text("<blockquote>quoted <p>para</p></blockquote></blockquote><dl><dt>Term</dt><dd>Definition</dd>"
                 "<dt>Next<dd>Second</dl>after"),
            "  quoted\n\n  para\n\nTerm\n  Definition\nNext\n  Second\n\nafter");
  EXPECT_EQ(Text("<dd>a</dd>b"), "  a\nb");
}

TEST(HtmlText, Rules) {
  const Rendered rule = Render("a<hr>b<hr/>");
  EXPECT_EQ(std::string_view(rule.text), "a\n\n---\n\nb\n\n---");
  EXPECT_EQ(rule.spansOf(html_text::kMarker), (Texts{"---", "---"}));
}

TEST(HtmlText, WrapsLongLines) {
  const HtmlTextOptions narrow{.wrapColumns = 20, .scripting = false};
  EXPECT_EQ(Text("<p>The quick brown fox jumps over the lazy dog</p>", narrow),
            "The quick brown fox\njumps over the lazy\ndog");
  EXPECT_EQ(Text("<ul><li>aaaa bbbb cccc dddd eeee</li></ul>", {.wrapColumns = 12, .scripting = false}),
            "- aaaa bbbb\n  cccc dddd\n  eeee");
  EXPECT_EQ(Text("a verylongwordthatoverflows", {.wrapColumns = 10, .scripting = false}),
            "a\nverylongwordthatoverflows");
  // Characters, not bytes.
  EXPECT_EQ(Text("\xC3\xA9\xC3\xA9 \xC3\xA9\xC3\xA9", {.wrapColumns = 5, .scripting = false}),
            "\xC3\xA9\xC3\xA9 \xC3\xA9\xC3\xA9");
  // A link cut by the wrap stays one span.
  const Rendered link = Render("<a href=x>one two three</a>", {.wrapColumns = 8, .scripting = false});
  EXPECT_EQ(std::string_view(link.text), "one two\nthree");
  EXPECT_EQ(link.spansOf(html_text::kLink), (Texts{"one two", "three"}));
}

TEST(HtmlText, DeepNestingIsBounded) {
  std::string html;
  for (int i = 0; i < 50; ++i) {
    html += "<blockquote>";
  }
  html += "deep";
  EXPECT_EQ(Text(html), std::string(40, ' ') + "deep");
}

TEST(HtmlText, CharacterReferences) {
  EXPECT_EQ(Text("&lt;b&gt; &amp;amp; &quot;q&quot; &apos;a&apos;"), "<b> &amp; \"q\" 'a'");
  EXPECT_EQ(Text("&eacute;t&eacute; &Eacute; &yuml; &copy; &frac12; &szlig;"),
            "\xC3\xA9t\xC3\xA9 \xC3\x89 \xC3\xBF \xC2\xA9 \xC2\xBD \xC3\x9F");
  EXPECT_EQ(Text("&euro;&hellip;&rsquo;&mdash;&OElig;&check;"),
            "\xE2\x82\xAC\xE2\x80\xA6\xE2\x80\x99\xE2\x80\x94\xC5\x92\xE2\x9C\x93");
  EXPECT_EQ(Text("&#233;&#xE9;&#X41;&#146;&#0;&#x110000;&#xD800;&#x1F600;"),
            "\xC3\xA9\xC3\xA9"
            "A\xE2\x80\x99\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xF0\x9F\x98\x80");
  // Not references: kept as they are.
  EXPECT_EQ(Text("&#; &#x; &#12a; &#xZZ; &unknown; &amp no semicolon &thisisaverylongname; &"),
            "&#; &#x; &#12a; &#xZZ; &unknown; &amp no semicolon &thisisaverylongname; &");
}

TEST(HtmlText, SpacesAndInvisibleCharacters) {
  // Non-breaking and typographic spaces are spaces, collapsed with the others.
  EXPECT_EQ(Text("a&nbsp;&nbsp;b&ensp;c&emsp;d&thinsp;e&#x2007;f&#x202F;g"), "a b c d e f g");
  EXPECT_EQ(Text("49,99\xC2\xA0\xE2\x82\xAC prix\xE2\x80\xAF:"), "49,99 \xE2\x82\xAC prix :");
  // Soft hyphens, zero width characters and byte order marks vanish.
  EXPECT_EQ(Text("in&shy;vi&zwnj;si&zwj;b&lrm;l&rlm;e&#x200B;!&#xFEFF;"), "invisible!");
  EXPECT_EQ(Text("\xEF\xBB\xBFin\xC2\xADvi\xE2\x80\x8Bsible"), "invisible");
  // Other characters are kept, as the bytes of truncated ones.
  EXPECT_EQ(Text("\xE2\x80\x99 \xEF\xBB\x80 \xC3\xA9 \xC2\xA9 \xEF\xBC\x81 \xE2\x80"),
            "\xE2\x80\x99 \xEF\xBB\x80 \xC3\xA9 \xC2\xA9 \xEF\xBC\x81 \xE2\x80");
  EXPECT_EQ(Text("a\xC2"), "a\xC2");
}

TEST(HtmlText, AttributesSyntax) {
  EXPECT_EQ(Text("<input  TYPE = \"checkbox\"checked><input type='radio' checked/><input value=a/b><input value"),
            "[x] (x) [a/b]");
  EXPECT_EQ(Text("<img =x alt=\"a 'b'\">"), "[image: a 'b']");
}

TEST(HtmlText, AppendsToTheOutput) {
  Rendered rendered;
  rendered.text.append(std::string_view{"prefix|"});
  RenderHtmlText("<p><a href=x>link</a></p><p>y</p>", rendered.text, rendered.spans);
  EXPECT_EQ(std::string_view(rendered.text), "prefix|link\n\ny");
  ASSERT_EQ(rendered.spans.size(), 1U);
  EXPECT_EQ(rendered.spans[0].begin, 7U);
}

TEST(HtmlText, LargeDocument) {
  static constexpr int kNbParagraphs = 20000;
  std::string html = "<html><body>";
  for (int i = 0; i < kNbParagraphs; ++i) {
    html += "<div class=\"row\"><p>Paragraph <a href=\"/p/" + std::to_string(i) + "\">number " + std::to_string(i) +
            "</a></p><script>var x = '<p>" + std::to_string(i) + "</p>';</script></div>";
  }
  html += "</body></html>";
  const Rendered rendered = Render(html);
  const std::string_view text(rendered.text);
  EXPECT_TRUE(text.starts_with("Paragraph number 0\n\nParagraph number 1\n\n"));
  EXPECT_TRUE(text.ends_with("\n\nParagraph number 19999"));
  EXPECT_EQ(static_cast<int>(rendered.spans.size()), kNbParagraphs);
}

TEST(HtmlText, PreviewOfAResponseBody) {
  ResponseBody body;
  body.raw.append(std::string_view{"<h1>Pads</h1><noscript>Enable JavaScript</noscript><p><a href=/x>pro</a></p>"});
  body.analyze("text/html");
  EXPECT_EQ(body.kind, ContentKind::html);
  ASSERT_TRUE(body.hasPretty());
  EXPECT_EQ(body.text(true), "# Pads\n\nEnable JavaScript\n\npro");
  EXPECT_EQ(body.lines(true).size(), 5U);
  EXPECT_EQ(body.language(true), SyntaxLanguage::plain);
  ASSERT_EQ(body.spans(true).size(), 2U);
  EXPECT_EQ(body.spans(true)[1].kind, html_text::kLink);
  // Raw: the source, colored as HTML.
  EXPECT_EQ(body.text(false), std::string_view(body.raw));
  EXPECT_TRUE(body.spans(false).empty());
  EXPECT_EQ(body.language(false), SyntaxFor(ContentKind::html));

  // A page whose scripts ran shows no <noscript>.
  body.analyze("text/html", true);
  EXPECT_EQ(body.text(true), "# Pads\n\npro");

  // Without text: no preview, the source only.
  body.raw.assign(std::string_view{"<html><script>render()</script></html>"});
  body.analyze("text/html");
  EXPECT_FALSE(body.hasPretty());
  EXPECT_TRUE(body.spans(true).empty());
  EXPECT_EQ(body.text(true), std::string_view(body.raw));

  // JSON: pretty-printed, colored by its language.
  body.raw.assign(std::string_view{R"({"a":1})"});
  body.analyze("application/json");
  EXPECT_TRUE(body.hasPretty());
  EXPECT_EQ(body.language(true), SyntaxLanguage::json);
  EXPECT_TRUE(body.spans(true).empty());
}

}  // namespace
}  // namespace zalie
