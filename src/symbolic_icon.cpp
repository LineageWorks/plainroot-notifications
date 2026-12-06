#include <plainroot/notifications/ui.h>

#include <plainroot/core/stream.h>
#include <plainroot/image/image.h>

#include <gio/gio.h>

#include <array>
#include <memory>
#include <vector>

plainroot_render_image_id plainroot_notification_icon_create_symbolic_v1(
    plainroot_toolkit_window *window, plainroot_notification_style_v1 style) {
  constexpr std::array paths{
      "/org/plainroot/Notifications/icons/normal.svg",
      "/org/plainroot/Notifications/icons/info.svg",
      "/org/plainroot/Notifications/icons/danger.svg"};
  const auto index = static_cast<size_t>(style);
  if (!window || index >= paths.size()) return 0;
  try {
    const std::unique_ptr<GBytes, decltype(&g_bytes_unref)> bytes(
        g_resources_lookup_data(paths[index], G_RESOURCE_LOOKUP_FLAGS_NONE, nullptr),
        g_bytes_unref);
    if (!bytes) return 0;
    gsize length = 0;
    const auto *svg = g_bytes_get_data(bytes.get(), &length);
    plainroot_core_stream_reader *raw = nullptr;
    if (plainroot_core_stream_reader_open_memory_v1(svg, length, &raw) != PLAINROOT_CORE_STREAM_OK)
      return 0;
    const std::unique_ptr<plainroot_core_stream_reader, decltype(&plainroot_core_stream_reader_release_v1)>
        reader(raw, plainroot_core_stream_reader_release_v1);
    plainroot_image *decoded = nullptr;
    if (plainroot_image_load_reader_v1(reader.get(), PLAINROOT_IMAGE_FORMAT_SVG, &decoded,
            nullptr, 0) != PLAINROOT_IMAGE_RESULT_OK)
      return 0;
    const std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)>
        image(decoded, plainroot_image_destroy);
    plainroot_image_data_v1 pixels{};
    pixels.struct_size = sizeof(pixels);
    if (plainroot_image_get_data_v1(image.get(), &pixels) != PLAINROOT_IMAGE_RESULT_OK)
      return 0;
    std::vector<uint8_t> mask(pixels.width * pixels.height * 4, 255);
    for (size_t y = 0; y < pixels.height; ++y)
      for (size_t x = 0; x < pixels.width; ++x)
        mask[(y * pixels.width + x) * 4 + 3] = pixels.rgba[y * pixels.row_stride + x * 4 + 3];
    const plainroot_toolkit_image_data_v1 data{sizeof(data), pixels.width, pixels.height,
        size_t(pixels.width) * 4, mask.data(), mask.size()};
    plainroot_render_image_id icon = 0;
    if (plainroot_toolkit_window_create_image_v1(window, &data, &icon, nullptr, 0) ==
        PLAINROOT_TOOLKIT_RESULT_OK) return icon;
  } catch (const std::bad_alloc &) {
  }
  return 0;
}
