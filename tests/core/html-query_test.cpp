#include "zalie/html-query.hpp"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <utility>

#include "zalie/raw-chars.hpp"

namespace zalie {
namespace {

#ifdef ZALIE_ENABLE_HTML

constexpr std::string_view kShop = R"(<html><head><title>Shop</title></head><body>
<ul id="items">
  <li class="item"><a href="/a">Apple</a> <b>1.20</b></li>
  <li class="item sale"><a href="/b" data-id="7">Banana</a> <b>0.80</b></li>
  <li class="item"><a>Cherry</a></li>
</ul>
<script id="__NEXT_DATA__" type="application/json">{"props":{"price":42}}</script>
</body></html>)";

class HtmlQueryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    EXPECT_FALSE(_query.parsed());
    _query.parse(kShop, "text/html");
    EXPECT_TRUE(_query.parsed());
  }

  // The values of 'expression', and its outcome.
  std::string_view select(std::string_view expression, std::size_t maxBytes = 1UL << 20U) {
    _out.clear();
    auto result = _query.select(expression, _out, maxBytes);
    EXPECT_TRUE(result.has_value()) << std::string_view(result.error());
    if (result) {
      _selection = *result;
    }
    return _out;
  }

  HtmlQuery _query;
  RawChars _out;
  HtmlSelection _selection;
};

TEST_F(HtmlQueryTest, OuterHtmlByDefault) {
  EXPECT_EQ(select("li.sale a"), R"(<a href="/b" data-id="7">Banana</a>)");
  EXPECT_EQ(_selection.nbMatches, 1U);
  EXPECT_EQ(_selection.extract, HtmlExtract::outerHtml);
  EXPECT_EQ(select("  title  "), "<title>Shop</title>");
  EXPECT_EQ(select("table"), "");
  EXPECT_EQ(_selection.nbMatches, 0U);
}

TEST_F(HtmlQueryTest, TextOfEachMatchOnItsLine) {
  EXPECT_EQ(select("li.item a::text"), "Apple\nBanana\nCherry");
  EXPECT_EQ(_selection.nbMatches, 3U);
  EXPECT_EQ(_selection.nbWritten, 3U);
  EXPECT_EQ(_selection.extract, HtmlExtract::text);
  // The text of the whole element, from several text nodes, trimmed.
  EXPECT_EQ(select("li.sale::text"), "Banana 0.80");
  EXPECT_EQ(select("li.sale ::text"), "Banana 0.80");
  EXPECT_EQ(select("script#__NEXT_DATA__::text"), R"({"props":{"price":42}})");
}

TEST_F(HtmlQueryTest, AttributesOfTheElementsHavingThem) {
  EXPECT_EQ(select("a::attr(href)"), "/a\n/b");
  EXPECT_EQ(_selection.nbMatches, 2U);  // Cherry has no href
  EXPECT_EQ(_selection.extract, HtmlExtract::attribute);
  EXPECT_EQ(select("a::attr( data-id )"), "7");
}

TEST_F(HtmlQueryTest, CustomSeparator) {
  auto result = _query.select("a::text", _out, 1UL << 20U, " | ");
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(std::string_view(_out), "Apple | Banana | Cherry");
}

TEST_F(HtmlQueryTest, OutputLimitKeepsCounting) {
  EXPECT_EQ(select("a::text", 12), "Apple\nBanana");
  EXPECT_EQ(_selection.nbMatches, 3U);
  EXPECT_EQ(_selection.nbWritten, 2U);
  EXPECT_EQ(select("li", 10), "");
  EXPECT_EQ(_selection.nbMatches, 3U);
  EXPECT_EQ(_selection.nbWritten, 0U);
}

TEST_F(HtmlQueryTest, InvalidExpressions) {
  for (const auto& [expression, error] :
       {std::pair{std::string_view{"li["}, std::string_view{"Invalid CSS selector: li["}},
        std::pair{std::string_view{"  "}, std::string_view{"Empty CSS selector"}},
        std::pair{std::string_view{"::text"}, std::string_view{"Empty CSS selector"}},
        std::pair{std::string_view{"a::attr()"}, std::string_view{"Missing attribute name in ::attr()"}},
        std::pair{std::string_view{"a::attr(href"}, std::string_view{"Invalid CSS selector: a::attr(href"}}}) {
    auto result = _query.select(expression, _out);
    ASSERT_FALSE(result.has_value()) << expression;
    EXPECT_EQ(std::string_view(result.error()), error);
  }
}

TEST_F(HtmlQueryTest, EncodingAndReparse) {
  // windows-1252 from the Content-Type: decoded to UTF-8.
  _query.parse("<p>caf\xE9</p>", "text/html; charset=windows-1252");
  EXPECT_EQ(select("p::text"), "caf\xC3\xA9");
  HtmlQuery moved = std::move(_query);
  EXPECT_TRUE(moved.parsed());
  HtmlQuery assigned;
  assigned = std::move(moved);
  EXPECT_TRUE(assigned.parsed());
  assigned.clear();
  EXPECT_FALSE(assigned.parsed());
}

#else

TEST(HtmlQuery, NeedsItsBuildOption) {
  HtmlQuery query;
  query.parse("<p>x</p>", {});
  RawChars out;
  EXPECT_FALSE(query.select("p", out).has_value());
}

#endif

}  // namespace
}  // namespace zalie
