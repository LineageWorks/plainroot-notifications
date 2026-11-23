#include <plainroot/notifications/client.h>

#include <glib.h>
#include <libxml/parser.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr size_t maximum_body_bytes = 16384;
constexpr size_t maximum_spans = 256;
constexpr unsigned maximum_depth = 32;

struct Run {
  std::string text;
  uint32_t style;
};

std::string_view xml_string(const xmlChar* value) {
  return value == nullptr ? std::string_view{} : reinterpret_cast<const char*>(value);
}

void append_display_text(std::string& out, std::string_view text) {
  while (!text.empty()) {
    const auto codepoint = g_utf8_get_char_validated(text.data(), text.size());
    if (codepoint == static_cast<gunichar>(-1) || codepoint == static_cast<gunichar>(-2)) {
      out.append("\xef\xbf\xbd");
      text.remove_prefix(1);
      continue;
    }
    const auto bytes = static_cast<size_t>(g_utf8_next_char(text.data()) - text.data());
    if (codepoint == '\t') out.push_back(' ');
    else if (codepoint == 0x2028 || codepoint == 0x2029) out.push_back('\n');
    else if (codepoint == '\n' || codepoint == '\r' ||
             (codepoint >= 0x20 && (codepoint < 0x7f || codepoint > 0x9f)))
      out.append(text.substr(0, bytes));
    text.remove_prefix(bytes);
  }
}

bool append(std::vector<Run>& runs, std::string_view text, uint32_t style) {
  if (text.empty()) return true;
  if (runs.empty() || runs.back().style != style) {
    if (runs.size() >= maximum_spans) return false;
    runs.push_back({{}, style});
  }
  append_display_text(runs.back().text, text);
  return true;
}

bool collect(const xmlNode* node, uint32_t style, unsigned depth, std::vector<Run>& runs) {
  if (depth > maximum_depth) return false;
  for (; node != nullptr; node = node->next) {
    if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE) {
      if (!append(runs, xml_string(node->content), style)) return false;
    } else if (node->type == XML_ELEMENT_NODE) {
      const auto name = node->ns == nullptr ? xml_string(node->name) : std::string_view{};
      if (name == "script" || name == "style") continue;
      if (name == "img") {
        const std::unique_ptr<xmlChar, decltype(xmlFree)> alt(
            xmlGetNoNsProp(node, BAD_CAST "alt"), xmlFree);
        if (!append(runs, xml_string(alt.get()), style)) return false;
        continue;
      }
      uint32_t nested = style;
      if (name == "b") nested |= PLAINROOT_NOTIFICATION_MARKUP_BOLD;
      if (name == "i") nested |= PLAINROOT_NOTIFICATION_MARKUP_ITALIC;
      if (name == "u") nested |= PLAINROOT_NOTIFICATION_MARKUP_UNDERLINE;
      if (node->children != nullptr && !collect(node->children, nested, depth + 1, runs))
        return false;
    }
  }
  return true;
}

}  // namespace

extern "C" plainroot_notifications_result_v1 plainroot_notification_markup_visit_v1(
    const char* body, size_t length, plainroot_notification_markup_fn visit, void* user_data) {
  if (visit == nullptr || (body == nullptr && length != 0))
    return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
  try {
    if (length == 0) {
      visit(user_data, nullptr, 0);
      return PLAINROOT_NOTIFICATIONS_OK;
    }
    const std::string_view source(body, length);
    if (length <= maximum_body_bytes && source.find_first_of("<&") != std::string_view::npos) {
      // Parse a single XML fragment. Declarations are invalid inside the wrapper.
      std::string wrapped("<notification>");
      wrapped.append(source);
      wrapped.append("</notification>");
      const std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> doc(
          xmlReadMemory(wrapped.data(), static_cast<int>(wrapped.size()), nullptr, "UTF-8",
                        XML_PARSE_NO_XXE | XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING),
          xmlFreeDoc);
      const auto* root = doc ? xmlDocGetRootElement(doc.get()) : nullptr;
      std::vector<Run> runs;
      if (root != nullptr && doc->intSubset == nullptr && doc->extSubset == nullptr &&
          collect(root->children, 0, 0, runs)) {
        std::vector<plainroot_notification_markup_span_v1> spans;
        spans.reserve(runs.size());
        for (const auto& run : runs)
          if (!run.text.empty()) spans.push_back({run.text.data(), run.text.size(), run.style});
        visit(user_data, spans.data(), spans.size());
        return PLAINROOT_NOTIFICATIONS_OK;
      }
    }
    std::string literal;
    literal.reserve(length);
    append_display_text(literal, source);
    const plainroot_notification_markup_span_v1 plain{literal.data(), literal.size(), 0};
    visit(user_data, literal.empty() ? nullptr : &plain, literal.empty() ? 0 : 1);
    return PLAINROOT_NOTIFICATIONS_OK;
  } catch (...) {
    return PLAINROOT_NOTIFICATIONS_FAILED;
  }
}
