#include "notifications.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/notifications/client.h>
#include <plainroot/ui/content.h>
#include <plainroot/ui/style.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string_view>

namespace plainroot::notifications {
namespace {

constexpr uint32_t maximum_width = 360;
constexpr uint32_t maximum_height = 184;
constexpr int32_t edge_margin = 16;
constexpr int32_t top_margin = 12;

bool add(plainroot_ui_widget *parent, plainroot_ui_widget *child) {
  return plainroot_ui_widget_add_child_v1(parent, child) == PLAINROOT_UI_RESULT_OK;
}

plainroot_ui_context *create_context(const char *language) {
  plainroot_toolkit_font_resolver_options_v1 fonts_options{};
  fonts_options.struct_size = sizeof(fonts_options);
  fonts_options.language = language;
  const auto fonts = std::unique_ptr<plainroot_toolkit_font_set,
      decltype(&plainroot_toolkit_font_set_destroy)>(
      plainroot_toolkit_font_set_create_v1(&fonts_options), plainroot_toolkit_font_set_destroy);

  plainroot_ui_theme_v3 theme{};
  theme.struct_size = sizeof(theme);
  if (!fonts || plainroot_ui_theme_default_v3(PLAINROOT_UI_THEME_DARK, &theme) !=
                    PLAINROOT_UI_RESULT_OK)
    return nullptr;

  plainroot_ui_context_options_v5 options{};
  options.struct_size = sizeof(options);
  options.base.struct_size = sizeof(options.base);
  options.base.base.struct_size = sizeof(options.base.base);
  options.base.base.base.struct_size = sizeof(options.base.base.base);
  auto &text = options.base.base.base.base;
  text.struct_size = sizeof(text);
  text.language = language;
  text.text_direction = plainroot_i18n_get_layout_direction_for_tag_v1(language) ==
      PLAINROOT_I18N_LAYOUT_DIRECTION_RTL ? PLAINROOT_UI_TEXT_RTL : PLAINROOT_UI_TEXT_LTR;
  options.base.theme = &theme;
  return plainroot_toolkit_ui_context_create_with_fonts_v1(fonts.get(), &options);
}

}  // namespace

Popup::Popup(plainroot_toolkit_application *application, Callback dismiss, Callback shown, void *data)
    : application_(application), dismiss_(dismiss), shown_(shown), data_(data) {}

Popup::~Popup() {
  hide();
  if (context_ != nullptr) {
    plainroot_toolkit_application_unfollow_active_theme_v1(application_, context_);
    plainroot_ui_context_destroy(context_);
  }
}

void Popup::hide() {
  if (window_ != nullptr) plainroot_toolkit_window_destroy(window_);
  window_ = nullptr;
  // Toolkit may defer window destruction until the end of event dispatch.
  // Keep its borrowed UI context alive so another popup can reuse it.
  id_ = 0;
  ready_ = false;
}

bool Popup::build_content(const char *language) {
  context_ = create_context(language);
  if (context_ == nullptr) return false;
  float gap = 8;
  plainroot_ui_context_spacing_v2(context_, PLAINROOT_UI_SPACE_2, &gap);
  auto *card = plainroot_ui_card_create_v1(context_, PLAINROOT_UI_CARD_FILLED, 0);
  auto *column = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL, 0, 1);
  header_ = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_HORIZONTAL, gap, 0);
  summary_ = plainroot_ui_label_create_v1(context_, "", 0, PLAINROOT_UI_COLOR_ON_SURFACE_V3, 1);
  const std::string_view dismiss = tr("Dismiss notification");
  auto *close = plainroot_ui_icon_button_create_v1(context_, PLAINROOT_UI_ICON_CLOSE,
      dismiss.data(), dismiss.size(), 0, [](void *data, plainroot_ui_widget *) {
        auto &popup = *static_cast<Popup *>(data);
        popup.dismiss_(popup.data_, popup.id_);
      }, this);
  scroll_ = plainroot_ui_vertical_scroll_area_create_v1(context_, 0, 1, 1);
  // The body and its spacing can wait inside a zero-height viewport while a
  // summary-only surface is being resized to fit new content.
  auto *body_layout = plainroot_ui_alignment_create_v1(
      context_, PLAINROOT_UI_ALIGN_STRETCH, PLAINROOT_UI_ALIGN_START, 0);
  auto *body_padding = plainroot_ui_padding_create_v1(context_, 0, gap, 0, 0, 0);
  body_ = plainroot_ui_rich_text_create_v1(context_, 0, 0);
  if (!add(card, column) || !add(column, header_) ||
      !add(header_, summary_) || !add(header_, close) || !add(column, scroll_) ||
      !add(scroll_, body_layout) || !add(body_layout, body_padding) ||
      !add(body_padding, body_) ||
      plainroot_ui_label_set_typography_v1(summary_, PLAINROOT_UI_LABEL_TITLE_MEDIUM) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_context_set_root_v1(context_, card) != PLAINROOT_UI_RESULT_OK) {
    plainroot_ui_context_destroy(context_);
    context_ = nullptr;
    return false;
  }
  return true;
}

uint32_t Popup::measure_height(uint32_t limit, bool has_body) {
  const plainroot_ui_rect_v1 area{sizeof(area), 0, 0,
                                  static_cast<float>(width_), static_cast<float>(limit)};
  if (plainroot_ui_context_layout_v1(context_, &area) != PLAINROOT_UI_RESULT_OK)
    return 0;

  plainroot_ui_rect_v1 header{sizeof(header), 0, 0, 0, 0};
  if (plainroot_ui_widget_bounds_v1(header_, &header) != PLAINROOT_UI_RESULT_OK)
    return 0;
  auto bottom = header.y + header.height;
  if (has_body) {
    // Start alignment keeps the wrapped text at its natural height within
    // the viewport, including when the viewport is larger than the text.
    plainroot_ui_rect_v1 body{sizeof(body), 0, 0, 0, 0};
    if (plainroot_ui_widget_bounds_v1(body_, &body) != PLAINROOT_UI_RESULT_OK)
      return 0;
    bottom = body.y + body.height;
  }
  // The filled card uses symmetric vertical padding around its column.
  return static_cast<uint32_t>(std::min(area.height, std::ceil(bottom + header.y)));
}

bool Popup::create(uint64_t output_id) {
  plainroot_toolkit_layer_window_options_v1 options{};
  options.struct_size = sizeof(options);
  options.output_id = output_id;
  options.namespace_name = "org.plainroot.Notifications";
  options.layer = PLAINROOT_TOOLKIT_LAYER_TOP;
  const bool rtl = plainroot_i18n_get_layout_direction_for_tag_v1(
      plainroot_i18n_language_tag_v1()) == PLAINROOT_I18N_LAYOUT_DIRECTION_RTL;
  options.anchors = PLAINROOT_TOOLKIT_LAYER_ANCHOR_TOP |
      (rtl ? PLAINROOT_TOOLKIT_LAYER_ANCHOR_LEFT : PLAINROOT_TOOLKIT_LAYER_ANCHOR_RIGHT);
  options.width = width_;
  options.height = height_;
  options.keyboard_interactivity = PLAINROOT_TOOLKIT_LAYER_KEYBOARD_NONE;
  options.ui_context = context_;
  margins_ = {top_margin, rtl ? 0 : edge_margin, 0, rtl ? edge_margin : 0};
  std::ranges::copy(margins_, options.margins);
  options.transparent = 1;
  if (plainroot_toolkit_window_create_layer_v1(application_, &options,
          [](void *data, plainroot_toolkit_window *) {
            auto &popup = *static_cast<Popup *>(data);
            popup.dismiss_(popup.data_, popup.id_);
            return 1;
          }, this, &window_, nullptr, 0) != PLAINROOT_TOOLKIT_RESULT_OK)
    return false;
  requested_height_ = height_;
  return plainroot_toolkit_window_set_ready_callback_v1(window_,
      [](void *data, plainroot_toolkit_window *) {
        auto &popup = *static_cast<Popup *>(data);
        popup.ready_ = true;
        (void)popup.resize();
        popup.shown_(popup.data_, popup.id_);
      }, this) == PLAINROOT_TOOLKIT_RESULT_OK;
}

bool Popup::set_content(const Notification &notice) {
  uint32_t body_color = PLAINROOT_UI_COLOR_ON_SURFACE_V3;
  std::array<plainroot_ui_style_rule_v2, 4> rules{};
  size_t rule_count = 0;
  if (notice.urgency == PLAINROOT_NOTIFICATION_CRITICAL ||
      notice.urgency == PLAINROOT_NOTIFICATION_LOW) {
    struct Colors { uint32_t surface; uint32_t foreground; };
    const auto colors = notice.urgency == PLAINROOT_NOTIFICATION_CRITICAL
        ? Colors{PLAINROOT_UI_COLOR_ERROR_V3, PLAINROOT_UI_COLOR_ON_ERROR_V3}
        : Colors{PLAINROOT_UI_COLOR_INFO_V5, PLAINROOT_UI_COLOR_ON_INFO_V5};
    body_color = colors.foreground;
    auto &[card, body_scroll, summary, dismiss] = rules;
    for (auto &rule : rules) {
      rule.struct_size = sizeof(rule);
      rule.declarations.struct_size = sizeof(rule.declarations);
      rule.declarations.base.struct_size = sizeof(rule.declarations.base);
    }
    card.widget_role = PLAINROOT_UI_WIDGET_CARD;
    card.declarations.property_mask = PLAINROOT_UI_STYLE_SURFACE_COLOR_ROLE_V2;
    card.declarations.surface_color_role = colors.surface;
    body_scroll = card;
    body_scroll.widget_role = PLAINROOT_UI_WIDGET_SCROLL_AREA;
    summary.widget_role = PLAINROOT_UI_WIDGET_LABEL;
    summary.declarations.base.property_mask = PLAINROOT_UI_STYLE_TEXT_COLOR_ROLE;
    summary.declarations.base.text_color_role = body_color;
    dismiss = summary;
    dismiss.widget_role = PLAINROOT_UI_WIDGET_BUTTON;
    rule_count = rules.size();
  }

  const std::string_view summary = notice.summary.empty()
      ? tr("Notification") : std::string_view(notice.summary);
  const bool has_body = !notice.body.empty();
  plainroot_ui_scroll_area_set_offset_v1(scroll_, 0, 0);
  return plainroot_ui_context_set_style_rules_v2(context_, rules.data(), rule_count) ==
          PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_text_v1(summary_, summary.data(), summary.size()) ==
          PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_visible_v1(scroll_, has_body) == PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_rich_text_clear_v1(body_) == PLAINROOT_UI_RESULT_OK &&
      (!has_body || plainroot_ui_rich_text_append_v1(
          body_, notice.body.data(), notice.body.size(), body_color,
          0, nullptr, 0, nullptr, nullptr) == PLAINROOT_UI_RESULT_OK);
}

bool Popup::resize() {
  if (height_ == requested_height_) return true;
  if (plainroot_toolkit_layer_window_set_bounds_v1(window_, width_, height_, margins_.data()) !=
      PLAINROOT_TOOLKIT_RESULT_OK)
    return false;
  requested_height_ = height_;
  return true;
}

bool Popup::show(const Notification &notice) {
  plainroot_toolkit_output_v1 output{};
  output.struct_size = sizeof(output);
  if (plainroot_toolkit_application_get_output_v1(application_, 0, &output) !=
          PLAINROOT_TOOLKIT_RESULT_OK || output.width_logical < 160 ||
      output.height_logical <= 2 * top_margin)
    return false;

  if (context_ == nullptr) {
    if (!build_content(plainroot_i18n_language_tag_v1())) return false;
    plainroot_toolkit_application_follow_active_theme_v1(application_, context_, nullptr, 0);
  }
  if (window_ == nullptr)
    width_ = std::min(maximum_width, output.width_logical - 2 * edge_margin);

  const auto limit = std::min(maximum_height, output.height_logical - 2 * top_margin);
  height_ = set_content(notice) ? measure_height(limit, !notice.body.empty()) : 0;
  if (height_ == 0 || (window_ == nullptr && !create(output.output_id)) ||
      (ready_ && !resize()) ||
      plainroot_toolkit_window_request_redraw(window_) != PLAINROOT_TOOLKIT_RESULT_OK) {
    hide();
    return false;
  }
  id_ = notice.id;
  if (ready_) shown_(data_, id_);
  return true;
}

}  // namespace plainroot::notifications
