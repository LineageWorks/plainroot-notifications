#include "notifications.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/content.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string_view>

namespace plainroot::notifications {
namespace {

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
  auto *column = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL, gap, 1);
  auto *header = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_HORIZONTAL, gap, 0);
  application_label_ = plainroot_ui_label_create_v1(context_, "", 0,
      PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 1);
  const std::string_view dismiss = tr("Dismiss notification");
  auto *close = plainroot_ui_icon_button_create_v1(context_, PLAINROOT_UI_ICON_CLOSE,
      dismiss.data(), dismiss.size(), 0, [](void *data, plainroot_ui_widget *) {
        auto &popup = *static_cast<Popup *>(data);
        popup.dismiss_(popup.data_, popup.id_);
      }, this);
  scroll_ = plainroot_ui_vertical_scroll_area_create_v1(context_, 0, 72, 1);
  auto *details = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL, gap, 0);
  summary_ = plainroot_ui_label_create_v1(context_, "", 0, PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0);
  body_ = plainroot_ui_rich_text_create_v1(context_, 0, 0);
  if (!add(card, column) || !add(column, header) ||
      !add(header, application_label_) || !add(header, close) || !add(column, scroll_) ||
      !add(scroll_, details) || !add(details, summary_) || !add(details, body_) ||
      plainroot_ui_label_set_typography_v1(application_label_, PLAINROOT_UI_LABEL_LABEL_MEDIUM) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_label_set_typography_v1(summary_, PLAINROOT_UI_LABEL_TITLE_MEDIUM) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_context_set_root_v1(context_, card) != PLAINROOT_UI_RESULT_OK) {
    plainroot_ui_context_destroy(context_);
    context_ = nullptr;
    return false;
  }
  return true;
}

bool Popup::create() {
  plainroot_toolkit_output_v1 output{};
  output.struct_size = sizeof(output);
  if (plainroot_toolkit_application_get_output_v1(application_, 0, &output) !=
          PLAINROOT_TOOLKIT_RESULT_OK || output.width_logical < 160 || output.height_logical < 208)
    return false;

  const char *language = plainroot_i18n_language_tag_v1();
  if (context_ == nullptr) {
    if (!build_content(language)) return false;
    plainroot_toolkit_application_follow_active_theme_v1(application_, context_, nullptr, 0);
  }
  plainroot_toolkit_layer_window_options_v1 options{};
  options.struct_size = sizeof(options);
  options.output_id = output.output_id;
  options.namespace_name = "org.plainroot.Notifications";
  options.layer = PLAINROOT_TOOLKIT_LAYER_TOP;
  const bool rtl = plainroot_i18n_get_layout_direction_for_tag_v1(language) ==
      PLAINROOT_I18N_LAYOUT_DIRECTION_RTL;
  options.anchors = PLAINROOT_TOOLKIT_LAYER_ANCHOR_TOP |
      (rtl ? PLAINROOT_TOOLKIT_LAYER_ANCHOR_LEFT : PLAINROOT_TOOLKIT_LAYER_ANCHOR_RIGHT);
  options.width = std::min(360u, output.width_logical - 32);
  options.height = 184;
  options.keyboard_interactivity = PLAINROOT_TOOLKIT_LAYER_KEYBOARD_NONE;
  options.ui_context = context_;
  options.margins[0] = 12;
  options.margins[rtl ? 3 : 1] = 16;
  options.transparent = 1;
  if (plainroot_toolkit_window_create_layer_v1(application_, &options,
          [](void *data, plainroot_toolkit_window *) {
            auto &popup = *static_cast<Popup *>(data);
            popup.dismiss_(popup.data_, popup.id_);
            return 1;
          }, this, &window_, nullptr, 0) != PLAINROOT_TOOLKIT_RESULT_OK)
    return false;
  return plainroot_toolkit_window_set_ready_callback_v1(window_,
      [](void *data, plainroot_toolkit_window *) {
        auto &popup = *static_cast<Popup *>(data);
        popup.ready_ = true;
        popup.shown_(popup.data_, popup.id_);
      }, this) == PLAINROOT_TOOLKIT_RESULT_OK;
}

bool Popup::set_content(const Notification &notice) {
  const auto set_text = [](plainroot_ui_widget *widget, std::string_view value) {
    return plainroot_ui_widget_set_text_v1(widget, value.data(), value.size()) ==
        PLAINROOT_UI_RESULT_OK;
  };
  const std::string_view application = notice.application.empty()
      ? tr("Notification") : std::string_view(notice.application);
  plainroot_ui_scroll_area_set_offset_v1(scroll_, 0, 0);
  return set_text(application_label_, application) && set_text(summary_, notice.summary) &&
      plainroot_ui_rich_text_clear_v1(body_) == PLAINROOT_UI_RESULT_OK &&
      (notice.body.empty() || plainroot_ui_rich_text_append_v1(
          body_, notice.body.data(), notice.body.size(), PLAINROOT_UI_COLOR_ON_SURFACE_V3,
          0, nullptr, 0, nullptr, nullptr) == PLAINROOT_UI_RESULT_OK);
}

bool Popup::show(const Notification &notice) {
  if ((window_ == nullptr && !create()) || !set_content(notice) ||
      plainroot_toolkit_window_request_redraw(window_) != PLAINROOT_TOOLKIT_RESULT_OK) {
    hide();
    return false;
  }
  id_ = notice.id;
  if (ready_) shown_(data_, id_);
  return true;
}

}  // namespace plainroot::notifications
