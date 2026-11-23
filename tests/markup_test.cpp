#include <plainroot/notifications/client.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using Run = std::pair<std::string, uint32_t>;
constexpr auto bold = PLAINROOT_NOTIFICATION_MARKUP_BOLD;
constexpr auto italic = PLAINROOT_NOTIFICATION_MARKUP_ITALIC;
constexpr auto underline = PLAINROOT_NOTIFICATION_MARKUP_UNDERLINE;

bool check(const char* name, std::string_view markup, const std::vector<Run>& expected) {
  std::vector<Run> actual;
  const auto result = plainroot_notification_markup_visit_v1(markup.data(), markup.size(),
      [](void* data, const plainroot_notification_markup_span_v1* spans, size_t count) {
        auto& actual = *static_cast<std::vector<Run>*>(data);
        for (size_t index = 0; index < count; ++index)
          actual.emplace_back(std::string(spans[index].text, spans[index].length), spans[index].style);
      }, &actual);
  if (result == PLAINROOT_NOTIFICATIONS_OK && actual == expected) return true;
  std::fprintf(stderr, "%s produced %zu spans, expected %zu\n", name, actual.size(), expected.size());
  return false;
}

bool check_rich() {
  const std::string_view markup =
      "<a href='https://example.test/?a=1&amp;b=2'>Plain <b>bold</b></a>"
      "<img src='file:///tmp/local%20image.png' alt='[local image]'/>"
      "<img src='https://example.test/no.png' alt='[remote image]'/>"
      "<a href='javascript:ignore'>Inert</a><a href='relative'>Relative</a>";
  using Item = std::tuple<std::string, uint32_t, uint32_t, std::string, uint32_t>;
  std::vector<Item> actual;
  const auto result = plainroot_notification_markup_visit_v2(markup.data(), markup.size(),
      [](void* data, const plainroot_notification_markup_span_v2* spans, size_t count) {
        auto& actual = *static_cast<std::vector<Item>*>(data);
        for (size_t index = 0; index < count; ++index) {
          const auto& span = spans[index];
          actual.emplace_back(std::string(span.base.text, span.base.length), span.base.style,
              span.kind, span.target == nullptr ? "" : span.target, span.link_group);
        }
      }, &actual);
  const std::vector<Item> expected{
      {"Plain ", 0, PLAINROOT_NOTIFICATION_BODY_LINK, "https://example.test/?a=1&b=2", 1},
      {"bold", bold, PLAINROOT_NOTIFICATION_BODY_LINK, "https://example.test/?a=1&b=2", 1},
      {"[local image]", 0, PLAINROOT_NOTIFICATION_BODY_IMAGE, "/tmp/local image.png", 0},
      {"[remote image]InertRelative", 0, PLAINROOT_NOTIFICATION_BODY_TEXT, "", 0}};
  if (result == PLAINROOT_NOTIFICATIONS_OK && actual == expected) return true;
  std::fprintf(stderr, "rich markup produced %zu parts, expected %zu\n", actual.size(), expected.size());
  return false;
}

}  // namespace

int main() {
  const std::string declaration = "<!DOCTYPE b SYSTEM \"file:///etc/passwd\"><b>&external;</b>";
  std::string deep;
  for (int depth = 0; depth < 33; ++depth) deep += "<b>";
  deep += "nested";
  for (int depth = 0; depth < 33; ++depth) deep += "</b>";
  return check("empty", "", {}) &&
      check("plain", "Milk & honey < 10", {{"Milk & honey < 10", 0}}) &&
      check("styles and entities", "Start <b>bold &amp; <i>strong</i></b> <u>&#x05D0;</u>",
          {{"Start ", 0}, {"bold & ", bold}, {"strong", bold | italic}, {" ", 0},
           {"א", underline}}) &&
      check("ignored content", "<div><a href='https://example.test/'>link</a>"
          "<img src='file:///example' alt=' &lt;alt&gt;'/><script>ignored</script></div>",
          {{"link <alt>", 0}}) &&
      check("strip empty image", "<img src='file:///example'/>", {}) &&
      check("control normalization", "<b>A&#9;B&#127;C&#x2028;D</b>", {{"A BC\nD", bold}}) &&
      check("malformed", "<i>missing close", {{"<i>missing close", 0}}) &&
      check("declaration", declaration, {{declaration, 0}}) &&
      check("bounded depth", deep, {{deep, 0}}) && check_rich() ? 0 : 1;
}
