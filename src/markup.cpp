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
constexpr size_t maximum_destination_bytes = 4096;
constexpr unsigned maximum_depth = 32;

struct Run {
  std::string text;
  std::string target;
  uint32_t style;
  uint32_t kind;
  uint32_t link_group;
};

using Attribute = std::unique_ptr<xmlChar, decltype(xmlFree)>;

std::string_view xml_string(const xmlChar* value) {
  return value == nullptr ? std::string_view{} : reinterpret_cast<const char*>(value);
}

Attribute attribute(const xmlNode* node, const char* key) {
  return Attribute(xmlGetNoNsProp(node, reinterpret_cast<const xmlChar*>(key)), xmlFree);
}

bool valid_destination(std::string_view text) {
  if (text.empty() || text.size() > maximum_destination_bytes) return false;
  return text.find_first_of("\r\n\t") == std::string_view::npos;
}

std::string local_path(std::string_view text) {
  if (!valid_destination(text)) return {};
  if (text.front() == '/') return std::string(text);
  gchar* host = nullptr;
  const std::string uri(text);
  const std::unique_ptr<gchar, decltype(&g_free)>
      path(g_filename_from_uri(uri.c_str(), &host, nullptr), g_free);
  const std::unique_ptr<gchar, decltype(&g_free)> hostname(host, g_free);
  if (path && path.get()[0] == '/' &&
      (!hostname || g_ascii_strcasecmp(hostname.get(), "localhost") == 0))
    return path.get();
  return {};
}

std::string link_uri(std::string_view text) {
  if (!valid_destination(text)) return {};
  std::string original(text);
  const std::unique_ptr<GUri, decltype(&g_uri_unref)>
      uri(g_uri_parse(original.c_str(), G_URI_FLAGS_NONE, nullptr), g_uri_unref);
  if (!uri || g_uri_get_scheme(uri.get()) == nullptr) return {};
  const std::string_view scheme = g_uri_get_scheme(uri.get());
  if (scheme == "file")
    return !local_path(text).empty() ? original : std::string{};
  if (scheme == "mailto")
    return g_uri_get_path(uri.get())[0] != '\0' ? original : std::string{};
  if (scheme != "https" && scheme != "http" && scheme != "ftp") return {};
  const auto* host = g_uri_get_host(uri.get());
  return host != nullptr && *host != '\0' ? original : std::string{};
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

bool append(std::vector<Run>& runs, std::string_view text, uint32_t style,
            uint32_t kind, std::string_view target = {}, uint32_t link_group = 0) {
  if (text.empty() && kind != PLAINROOT_NOTIFICATION_BODY_IMAGE) return true;
  if (runs.empty() || kind == PLAINROOT_NOTIFICATION_BODY_IMAGE ||
      runs.back().style != style || runs.back().kind != kind ||
      runs.back().link_group != link_group) {
    if (runs.size() >= maximum_spans) return false;
    runs.push_back({{}, std::string(target), style, kind, link_group});
  }
  append_display_text(runs.back().text, text);
  return true;
}

struct Link {
  std::string uri;
  uint32_t group = 0;
};

bool collect(const xmlNode* node, uint32_t style, unsigned depth, const Link& link,
             bool rich, uint32_t& next_link, std::vector<Run>& runs) {
  if (depth > maximum_depth) return false;
  for (; node != nullptr; node = node->next) {
    if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE) {
      const auto kind = link.uri.empty() ? PLAINROOT_NOTIFICATION_BODY_TEXT
                                        : PLAINROOT_NOTIFICATION_BODY_LINK;
      if (!append(runs, xml_string(node->content), style, kind, link.uri, link.group))
        return false;
    } else if (node->type == XML_ELEMENT_NODE) {
      const auto name = node->ns == nullptr ? xml_string(node->name) : std::string_view{};
      if (name == "script" || name == "style") continue;
      if (name == "img") {
        const auto alt = attribute(node, "alt");
        const auto src = rich ? local_path(xml_string(attribute(node, "src").get())) : std::string{};
        const auto kind = src.empty() ? PLAINROOT_NOTIFICATION_BODY_TEXT
                                     : PLAINROOT_NOTIFICATION_BODY_IMAGE;
        if (!append(runs, xml_string(alt.get()), style, kind, src)) return false;
        continue;
      }
      uint32_t nested = style;
      if (name == "b") nested |= PLAINROOT_NOTIFICATION_MARKUP_BOLD;
      if (name == "i") nested |= PLAINROOT_NOTIFICATION_MARKUP_ITALIC;
      if (name == "u") nested |= PLAINROOT_NOTIFICATION_MARKUP_UNDERLINE;
      if (node->children == nullptr) continue;
      if (rich && name == "a") {
        Link destination{link_uri(xml_string(attribute(node, "href").get())), 0};
        if (!destination.uri.empty()) destination.group = ++next_link;
        if (!collect(node->children, nested, depth + 1, destination, rich, next_link, runs))
          return false;
      } else if (!collect(node->children, nested, depth + 1, link, rich, next_link, runs)) {
        return false;
      }
    }
  }
  return true;
}

std::vector<Run> parse(std::string_view source, bool rich) {
  std::vector<Run> runs;
  if (source.size() <= maximum_body_bytes &&
      source.find_first_of("<&") != std::string_view::npos) {
    // Declarations are invalid inside the XML fragment wrapper.
    std::string wrapped("<notification>");
    wrapped.append(source);
    wrapped.append("</notification>");
    const std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> doc(
        xmlReadMemory(wrapped.data(), static_cast<int>(wrapped.size()), nullptr, "UTF-8",
                      XML_PARSE_NO_XXE | XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING),
        xmlFreeDoc);
    const auto* root = doc ? xmlDocGetRootElement(doc.get()) : nullptr;
    uint32_t next_link = 0;
    if (root != nullptr && doc->intSubset == nullptr && doc->extSubset == nullptr &&
        collect(root->children, 0, 0, {}, rich, next_link, runs))
      return runs;
  }
  runs.clear();
  append(runs, source, 0, PLAINROOT_NOTIFICATION_BODY_TEXT);
  return runs;
}

template<class Span, class Callback, class Convert>
plainroot_notifications_result_v1 visit_markup(const char* body, size_t length,
    Callback visit, void* user_data, bool rich, Convert convert) {
  if (visit == nullptr || (body == nullptr && length != 0))
    return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
  try {
    const auto runs = parse({body == nullptr ? "" : body, length}, rich);
    std::vector<Span> spans;
    spans.reserve(runs.size());
    for (const auto& run : runs)
      if (!run.text.empty() || run.kind == PLAINROOT_NOTIFICATION_BODY_IMAGE)
        spans.push_back(convert(run));
    visit(user_data, spans.data(), spans.size());
    return PLAINROOT_NOTIFICATIONS_OK;
  } catch (...) {
    return PLAINROOT_NOTIFICATIONS_FAILED;
  }
}

plainroot_notification_markup_span_v1 base_span(const Run& run) {
  return {run.text.data(), run.text.size(), run.style};
}

}  // namespace

extern "C" plainroot_notifications_result_v1 plainroot_notification_markup_visit_v1(
    const char* body, size_t length, plainroot_notification_markup_fn visit, void* user_data) {
  return visit_markup<plainroot_notification_markup_span_v1>(body, length, visit, user_data,
                                                            false, base_span);
}

extern "C" plainroot_notifications_result_v1 plainroot_notification_markup_visit_v2(
    const char* body, size_t length, plainroot_notification_markup_v2_fn visit, void* user_data) {
  return visit_markup<plainroot_notification_markup_span_v2>(body, length, visit, user_data, true,
      [](const Run& run) {
        return plainroot_notification_markup_span_v2{base_span(run), run.kind,
            run.target.empty() ? nullptr : run.target.c_str(), run.link_group};
      });
}
