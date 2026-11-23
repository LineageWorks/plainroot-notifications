#include "notifications.hpp"

#include <plainroot/image/image.h>
#include <plainroot/notifications/client.h>

#include <gio/gdesktopappinfo.h>
#include <glib.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <string_view>

namespace plainroot::notifications {
namespace {

namespace fs = std::filesystem;
constexpr uint32_t extent_limit = PLAINROOT_NOTIFICATION_ICON_MAX_EXTENT_V1;
constexpr int lookup_size = 32;
constexpr std::string_view extensions[] = {".png", ".svg"};

bool icon_file(const fs::path &path) {
  std::error_code error;
  if (!fs::is_regular_file(path, error)) return false;
  const auto bytes = fs::file_size(path, error);
  return !error && bytes > 0 && bytes <= 4 * 1024 * 1024;
}

fs::path find_in(const fs::path &directory, const std::string &name) {
  for (const auto extension : extensions) {
    auto candidate = directory / (name + std::string(extension));
    if (icon_file(candidate)) return candidate;
  }
  return {};
}

fs::path find_in_theme(const std::vector<fs::path> &roots, const char *theme,
                       const std::string &name) {
  const std::unique_ptr<GKeyFile, decltype(&g_key_file_unref)>
      index(g_key_file_new(), g_key_file_unref);
  g_key_file_set_list_separator(index.get(), ',');
  if (!std::ranges::any_of(roots, [&](const auto &root) {
        return g_key_file_load_from_file(index.get(), (root / theme / "index.theme").c_str(),
                                         G_KEY_FILE_NONE, nullptr);
      }))
    return {};

  fs::path match;
  int best_distance = std::numeric_limits<int>::max();
  for (const char *key : {"Directories", "ScaledDirectories"}) {
    const std::unique_ptr<gchar *, decltype(&g_strfreev)> directories(
        g_key_file_get_string_list(index.get(), "Icon Theme", key, nullptr, nullptr), g_strfreev);
    if (!directories) continue;
    for (auto entry = directories.get(); *entry != nullptr; ++entry) {
      const fs::path subdir(*entry);
      if (subdir.is_absolute() || std::ranges::find(subdir, fs::path("..")) != subdir.end())
        continue;
      const int size = g_key_file_get_integer(index.get(), *entry, "Size", nullptr);
      const int scale = std::max(1, g_key_file_get_integer(index.get(), *entry, "Scale", nullptr));
      if (size <= 0 || size > 4096 || scale > 16) continue;
      int min = size, max = size;
      const std::unique_ptr<gchar, decltype(&g_free)>
          type(g_key_file_get_string(index.get(), *entry, "Type", nullptr), g_free);
      if (g_strcmp0(type.get(), "Scalable") == 0) {
        const int lower = g_key_file_get_integer(index.get(), *entry, "MinSize", nullptr);
        const int upper = g_key_file_get_integer(index.get(), *entry, "MaxSize", nullptr);
        if (lower > 0 && upper >= lower && upper <= 4096) {
          min = lower;
          max = upper;
        }
      } else if (g_strcmp0(type.get(), "Fixed") != 0) {
        const int threshold = g_key_file_has_key(index.get(), *entry, "Threshold", nullptr)
            ? std::clamp(g_key_file_get_integer(index.get(), *entry, "Threshold", nullptr), 0, 4096)
            : 2;
        min = std::max(1, size - threshold);
        max = size + threshold;
      }
      const int distance = std::abs(lookup_size - std::clamp(lookup_size, min * scale, max * scale));
      if (distance >= best_distance) continue;
      for (const auto &root : roots) {
        if (auto candidate = find_in(root / theme / subdir, name); !candidate.empty()) {
          if (distance == 0) return candidate;
          match = std::move(candidate);
          best_distance = distance;
          break;
        }
      }
    }
  }
  return match;
}

fs::path resolve(const char *source) {
  if (source == nullptr || *source == '\0' || std::string_view(source).size() > 4096) return {};
  if (g_str_has_prefix(source, "file:")) {
    gchar *host = nullptr;
    const std::unique_ptr<gchar, decltype(&g_free)>
        filename(g_filename_from_uri(source, &host, nullptr), g_free);
    const std::unique_ptr<gchar, decltype(&g_free)> hostname(host, g_free);
    if (filename && (!hostname || g_ascii_strcasecmp(hostname.get(), "localhost") == 0) &&
        icon_file(filename.get()))
      return filename.get();
    return {};
  }
  const fs::path path(source);
  if (path.is_absolute()) return icon_file(path) ? path : fs::path{};
  if (path.has_parent_path() || path == "." || path == "..") return {};

  const auto extension = path.extension().string();
  const std::string name = std::ranges::find(extensions, extension) != std::end(extensions)
      ? path.stem().string() : source;
  std::vector<fs::path> roots{fs::path(g_get_user_data_dir()) / "icons"};
  if (const auto *home = g_get_home_dir()) roots.emplace_back(fs::path(home) / ".icons");
  for (auto dirs = g_get_system_data_dirs(); *dirs != nullptr; ++dirs)
    roots.emplace_back(fs::path(*dirs) / "icons");
  for (const auto *theme : {"Adwaita", "hicolor"})
    if (auto match = find_in_theme(roots, theme, name); !match.empty()) return match;
  for (const auto &root : roots)
    if (auto match = find_in(root, name); !match.empty()) return match;
  for (auto dirs = g_get_system_data_dirs(); *dirs != nullptr; ++dirs)
    if (auto match = find_in(fs::path(*dirs) / "pixmaps", name); !match.empty()) return match;
  return {};
}

}  // namespace

std::shared_ptr<const Icon> copy_icon(uint32_t width, uint32_t height, size_t stride,
                                      uint32_t channels, const uint8_t *source) {
  const uint32_t scale = std::max({width, height, extent_limit});
  auto icon = std::make_shared<Icon>();
  icon->width = std::max(1U, static_cast<uint32_t>(uint64_t(width) * extent_limit / scale));
  icon->height = std::max(1U, static_cast<uint32_t>(uint64_t(height) * extent_limit / scale));
  icon->rgba.resize(size_t(icon->width) * icon->height * 4);
  for (uint32_t y = 0; y < icon->height; ++y) {
    const auto *row = source + size_t((2 * y + 1) * uint64_t(height) / (2 * icon->height)) * stride;
    for (uint32_t x = 0; x < icon->width; ++x) {
      const auto source_x = (2 * x + 1) * uint64_t(width) / (2 * icon->width);
      const auto *pixel = row + size_t(source_x) * channels;
      auto *out = icon->rgba.data() + (size_t(y) * icon->width + x) * 4;
      std::copy_n(pixel, 3, out);
      out[3] = channels == 4 ? pixel[3] : 255;
    }
  }
  return icon;
}

std::shared_ptr<const Icon> load_icon(const char *source) {
  const auto path = resolve(source);
  if (path.empty()) return {};
  const plainroot_image_decode_options_v1 options{sizeof(options), extent_limit, extent_limit};
  plainroot_image *decoded = nullptr;
  if (plainroot_image_load_file_with_options_v1(path.c_str(), &options, &decoded, nullptr, 0) !=
      PLAINROOT_IMAGE_RESULT_OK)
    return {};
  const std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)>
      image(decoded, plainroot_image_destroy);
  plainroot_image_data_v1 pixels{};
  pixels.struct_size = sizeof(pixels);
  if (plainroot_image_get_data_v1(image.get(), &pixels) != PLAINROOT_IMAGE_RESULT_OK)
    return {};
  return copy_icon(pixels.width, pixels.height, pixels.row_stride, 4, pixels.rgba);
}

std::shared_ptr<const Icon> load_desktop_entry_icon(const char *id) {
  if (id == nullptr || *id == '\0') return {};
  const std::string_view name(id);
  if (name.size() > 256 || name.starts_with('.') ||
      !std::ranges::all_of(name, [](char c) {
        return g_ascii_isalnum(c) || c == '.' || c == '-' || c == '_';
      }))
    return {};
  std::string filename(name);
  if (!name.ends_with(".desktop")) filename += ".desktop";

  const std::unique_ptr<GDesktopAppInfo, decltype(&g_object_unref)>
      info(g_desktop_app_info_new(filename.c_str()), g_object_unref);
  if (!info || g_desktop_app_info_get_is_hidden(info.get())) return {};
  auto *icon = g_app_info_get_icon(G_APP_INFO(info.get()));
  if (G_IS_THEMED_ICON(icon)) {
    for (auto names = g_themed_icon_get_names(G_THEMED_ICON(icon)); *names != nullptr; ++names)
      if (auto image = load_icon(*names)) return image;
  } else if (G_IS_FILE_ICON(icon)) {
    const std::unique_ptr<gchar, decltype(&g_free)>
        path(g_file_get_path(g_file_icon_get_file(G_FILE_ICON(icon))), g_free);
    return load_icon(path.get());
  }
  return {};
}

}  // namespace plainroot::notifications
