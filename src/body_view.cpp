#include <plainroot/notifications/ui.h>

#include <plainroot/core/filesystem.hpp>
#include <plainroot/core/stream.h>
#include <plainroot/image/image.h>

#include <fribidi.h>
#include <gio/gio.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr uint32_t maximum_image_width = 200;
constexpr uint32_t maximum_image_height = 100;
constexpr size_t maximum_image_bytes = 4 * 1024 * 1024;

struct Image {
  uint32_t width;
  uint32_t height;
  std::vector<uint8_t> rgba;
};

struct Part {
  std::string text;
  std::string uri;
  uint32_t decorations;
  uint32_t link_group;
  std::unique_ptr<Image> image;
};

uint32_t decorations(uint32_t style) {
  uint32_t result = 0;
  if (style & PLAINROOT_NOTIFICATION_MARKUP_BOLD) result |= PLAINROOT_UI_RICH_TEXT_BOLD;
  if (style & PLAINROOT_NOTIFICATION_MARKUP_ITALIC) result |= PLAINROOT_UI_RICH_TEXT_ITALIC;
  if (style & PLAINROOT_NOTIFICATION_MARKUP_UNDERLINE) result |= PLAINROOT_UI_RICH_TEXT_UNDERLINE;
  return result;
}

std::unique_ptr<Image> load_body_image(std::string_view path) {
  const auto extension = std::filesystem::path(path).extension().string();
  plainroot_image_format_v1 format;
  if (g_ascii_strcasecmp(extension.c_str(), ".png") == 0) format = PLAINROOT_IMAGE_FORMAT_PNG;
  else if (g_ascii_strcasecmp(extension.c_str(), ".jpg") == 0 ||
           g_ascii_strcasecmp(extension.c_str(), ".jpeg") == 0) format = PLAINROOT_IMAGE_FORMAT_JPEG;
  else if (g_ascii_strcasecmp(extension.c_str(), ".gif") == 0) format = PLAINROOT_IMAGE_FORMAT_GIF;
  else if (g_ascii_strcasecmp(extension.c_str(), ".webp") == 0) format = PLAINROOT_IMAGE_FORMAT_WEBP;
  else if (g_ascii_strcasecmp(extension.c_str(), ".svg") == 0) format = PLAINROOT_IMAGE_FORMAT_SVG;
  else return {};

  plainroot::core::filesystem::Buffer source;
  if (plainroot::core::filesystem::read_bytes(path, source,
          plainroot::core::filesystem::ReadOptions{maximum_image_bytes}) != PLAINROOT_CORE_FS_OK)
    return {};
  const auto bytes = source.bytes();
  plainroot_core_stream_reader* raw_reader = nullptr;
  if (plainroot_core_stream_reader_open_memory_v1(bytes.data(), bytes.size(), &raw_reader) !=
      PLAINROOT_CORE_STREAM_OK)
    return {};
  const std::unique_ptr<plainroot_core_stream_reader, decltype(&plainroot_core_stream_reader_release_v1)>
      reader(raw_reader, plainroot_core_stream_reader_release_v1);
  plainroot_image* raw_image = nullptr;
  if (plainroot_image_load_reader_v1(reader.get(), format, &raw_image, nullptr, 0) !=
      PLAINROOT_IMAGE_RESULT_OK)
    return {};
  const std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)>
      image(raw_image, plainroot_image_destroy);
  plainroot_image_data_v1 pixels{};
  pixels.struct_size = sizeof(pixels);
  if (plainroot_image_get_data_v1(image.get(), &pixels) != PLAINROOT_IMAGE_RESULT_OK ||
      pixels.width == 0 || pixels.height == 0)
    return {};

  const auto scale = std::min({1.0, static_cast<double>(maximum_image_width) / pixels.width,
                               static_cast<double>(maximum_image_height) / pixels.height});
  auto result = std::make_unique<Image>();
  result->width = std::max(1U, static_cast<uint32_t>(std::floor(scale * pixels.width)));
  result->height = std::max(1U, static_cast<uint32_t>(std::floor(scale * pixels.height)));
  result->rgba.resize(size_t(result->width) * result->height * 4);
  for (uint32_t y = 0; y < result->height; ++y) {
    const auto sy = (2 * y + 1) * pixels.height / (2 * result->height);
    for (uint32_t x = 0; x < result->width; ++x) {
      const auto sx = (2 * x + 1) * pixels.width / (2 * result->width);
      std::copy_n(pixels.rgba + sy * pixels.row_stride + sx * 4, 4,
                  result->rgba.data() + (size_t(y) * result->width + x) * 4);
    }
  }
  return result;
}

}  // namespace

struct plainroot_notification_body {
  std::vector<Part> parts;
  bool has_links = false;
};

extern "C" plainroot_notification_body* plainroot_notification_body_create_v1(
    const char* markup, size_t length) {
  try {
    auto body = std::make_unique<plainroot_notification_body>();
    const auto result = plainroot_notification_markup_visit_v2(markup, length,
        [](void* data, const plainroot_notification_markup_span_v2* spans, size_t count) {
          auto& body = *static_cast<plainroot_notification_body*>(data);
          body.parts.reserve(count);
          size_t images = 0;
          for (size_t index = 0; index < count; ++index) {
            const auto& span = spans[index];
            Part part{{span.base.text, span.base.length}, {}, decorations(span.base.style),
                      span.link_group, nullptr};
            if (span.kind == PLAINROOT_NOTIFICATION_BODY_LINK) {
              part.uri = span.target;
              body.has_links = true;
            } else if (span.kind == PLAINROOT_NOTIFICATION_BODY_IMAGE &&
                       images < PLAINROOT_NOTIFICATION_BODY_IMAGE_LIMIT_V1) {
              ++images;
              part.image = load_body_image(span.target);
            }
            if (part.image || !part.text.empty()) body.parts.push_back(std::move(part));
          }
        }, body.get());
    return result == PLAINROOT_NOTIFICATIONS_OK ? body.release() : nullptr;
  } catch (...) {
    return nullptr;
  }
}

extern "C" void plainroot_notification_body_destroy(plainroot_notification_body* body) {
  delete body;
}

extern "C" int plainroot_notification_body_has_content_v1(const plainroot_notification_body* body) {
  return body != nullptr && !body->parts.empty();
}

extern "C" int plainroot_notification_body_has_links_v1(const plainroot_notification_body* body) {
  return body != nullptr && body->has_links;
}

extern "C" int plainroot_notification_body_has_images_v1(const plainroot_notification_body* body) {
  return body != nullptr && std::ranges::any_of(body->parts, [](const Part& part) {
    return part.image != nullptr;
  });
}

extern "C" plainroot_ui_result_v1 plainroot_notification_body_append_v1(
    const plainroot_notification_body* body, plainroot_ui_widget* widget,
    const plainroot_notification_body_view_v1* options) {
  if (body == nullptr || widget == nullptr || options == nullptr ||
      options->struct_size != sizeof(*options))
    return PLAINROOT_UI_RESULT_INVALID_ARGUMENT;
  try {
    std::vector<plainroot_ui_rich_text_span_v2> spans;
    spans.reserve(body->parts.size());
    size_t image_index = 0;
    uint32_t direction = PLAINROOT_UI_TEXT_DIRECTION_INHERIT;
    for (const auto& part : body->parts) {
      if (direction == PLAINROOT_UI_TEXT_DIRECTION_INHERIT) {
        for (const auto *character = part.text.c_str(); *character; character = g_utf8_next_char(character)) {
          const auto type = fribidi_get_bidi_type(g_utf8_get_char(character));
          if (type == FRIBIDI_TYPE_LTR || type == FRIBIDI_TYPE_RTL || type == FRIBIDI_TYPE_AL) {
            direction = type == FRIBIDI_TYPE_LTR ? PLAINROOT_UI_TEXT_LTR : PLAINROOT_UI_TEXT_RTL;
            break;
          }
        }
      }
      const bool link = !part.uri.empty() && options->link_activated != nullptr;
      plainroot_ui_rich_text_span_v2 span{sizeof(span),
          {sizeof(span.base), part.text.data(), static_cast<uint32_t>(part.text.size()),
           link ? options->link_color : options->text_color,
           part.decorations | (link ? uint32_t{PLAINROOT_UI_RICH_TEXT_LINK_CUSTOM_COLOR} : 0),
           link ? part.uri.c_str() : nullptr, link ? static_cast<uint32_t>(part.uri.size()) : 0,
           link ? options->link_activated : nullptr, options->link_data},
          0, 0, 0, part.link_group};
      if (part.image) {
        const auto& image = *part.image;
        if (options->upload != nullptr) {
          const plainroot_toolkit_image_data_v1 pixels{sizeof(pixels), image.width, image.height,
              size_t(image.width) * 4, image.rgba.data(), image.rgba.size()};
          span.image_id = options->upload(options->upload_data, image_index, &pixels);
        }
        ++image_index;
        if (span.image_id != 0 || options->upload == nullptr) {
          span.image_width = image.width;
          span.image_height = image.height;
        }
      }
      spans.push_back(span);
    }
    const auto result = plainroot_ui_widget_set_text_direction_v1(widget, direction);
    return result == PLAINROOT_UI_RESULT_OK
        ? plainroot_ui_rich_text_append_spans_v2(widget, spans.data(), spans.size()) : result;
  } catch (const std::bad_alloc&) {
    return PLAINROOT_UI_RESULT_OUT_OF_MEMORY;
  } catch (...) {
    return PLAINROOT_UI_RESULT_INTERNAL_ERROR;
  }
}

extern "C" plainroot_notifications_result_v1 plainroot_notification_body_open_link_v1(
    const char* input, size_t length) {
  if (input == nullptr || length == 0 || length > 4096 ||
      std::string_view(input, length).find_first_of(std::string_view("\0\r\n\t", 4)) != std::string_view::npos)
    return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
  try {
    const std::string uri(input, length);
    const std::unique_ptr<GUri, decltype(&g_uri_unref)>
        parsed(g_uri_parse(uri.c_str(), G_URI_FLAGS_NONE, nullptr), g_uri_unref);
    if (!parsed || g_uri_get_scheme(parsed.get()) == nullptr)
      return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
    const std::string_view scheme = g_uri_get_scheme(parsed.get());
    const bool web = scheme == "https" || scheme == "http";
    if (scheme == "file") {
      gchar* host = nullptr;
      const std::unique_ptr<gchar, decltype(&g_free)>
          path(g_filename_from_uri(uri.c_str(), &host, nullptr), g_free);
      const std::unique_ptr<gchar, decltype(&g_free)> hostname(host, g_free);
      if (!path || (hostname && g_ascii_strcasecmp(hostname.get(), "localhost") != 0) ||
          !g_file_test(path.get(), G_FILE_TEST_IS_DIR))
        return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
    } else if (web || scheme == "ftp") {
      const auto* host = g_uri_get_host(parsed.get());
      if (host == nullptr || *host == '\0') return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
    } else if (scheme != "mailto" || g_uri_get_path(parsed.get())[0] == '\0') {
      return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
    }

    if (web) {
      const auto* opener = g_getenv("PLAINROOT_HOST_URI_OPENER");
      const auto* staged = g_getenv("PLAINROOT_STAGED_PREFIX");
      std::unique_ptr<gchar, decltype(&g_free)> staged_opener(nullptr, g_free);
      if ((!opener || !*opener) && staged && *staged) {
        staged_opener.reset(g_build_filename(staged, "libexec", "plainroot-open-host-uri", nullptr));
        if (g_file_test(staged_opener.get(), G_FILE_TEST_IS_EXECUTABLE))
          opener = staged_opener.get();
      }
      if (opener && *opener) {
        auto* process = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, nullptr, opener, uri.c_str(), nullptr);
        if (process == nullptr) return PLAINROOT_NOTIFICATIONS_FAILED;
        g_object_unref(process);
        return PLAINROOT_NOTIFICATIONS_OK;
      }
    }
    return g_app_info_launch_default_for_uri(uri.c_str(), nullptr, nullptr)
        ? PLAINROOT_NOTIFICATIONS_OK : PLAINROOT_NOTIFICATIONS_FAILED;
  } catch (...) {
    return PLAINROOT_NOTIFICATIONS_FAILED;
  }
}
