#include "notifications.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/notifications/client.h>
#include <plainroot/render/canvas.hpp>
#include <plainroot/ui/content.h>
#include <plainroot/ui/style.h>

#include <glib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <new>
#include <string_view>

namespace plainroot::notifications {
namespace {

constexpr uint32_t maximum_width = 360;
constexpr uint32_t maximum_height = 184;
constexpr int32_t edge_margin = 16;
constexpr int32_t top_margin = 12;
constexpr float notification_icon_size = 32;
// Layer-shell positions the stack below the panel, while Toolkit reports the
// full output height. Leave room for the status bar and the lower edge margin.
constexpr int32_t bottom_clearance = 64;

bool right_to_left() {
  return plainroot_i18n_get_layout_direction_for_tag_v1(plainroot_i18n_language_tag_v1()) ==
      PLAINROOT_I18N_LAYOUT_DIRECTION_RTL;
}

std::array<int32_t, 4> margins(int32_t left, int32_t top) { return {top, 0, 0, left}; }

struct Rect {
  int32_t left, top, width, height;

  int32_t bottom() const { return top + height; }
  bool overlaps(const Rect &other, int32_t gap) const {
    return int64_t(left) < int64_t(other.left) + other.width + gap &&
        int64_t(other.left) < int64_t(left) + width + gap &&
        int64_t(top) < int64_t(other.bottom()) + gap &&
        int64_t(other.top) < int64_t(bottom()) + gap;
  }
};

struct OutputLane {
  plainroot_toolkit_output_v1 output;
  int32_t top = top_margin;
  std::vector<Rect> visible;
  bool full = false;

  size_t capacity() const {
    if (output.width_logical < 600) return 2;
    if (output.width_logical >= 1800) return 4;
    return 3;
  }

  int32_t width() const { return static_cast<int32_t>(output.width_logical); }
  int32_t bottom() const { return static_cast<int32_t>(output.height_logical) - bottom_clearance; }

  bool contains(const Placement &point) const {
    return point.x >= output.x && int64_t(point.x) - output.x < width() &&
        point.y >= output.y && int64_t(point.y) - output.y < output.height_logical;
  }

  std::optional<Rect> slot(int32_t w, int32_t h, int32_t gap,
                           const std::optional<Placement> &point) {
    if (visible.size() >= capacity()) return {};
    if (point) {
      const auto left = std::clamp(int64_t(point->x) - output.x - w / 2,
          int64_t(edge_margin), int64_t(width() - w - edge_margin));
      const auto y = int64_t(point->y) - output.y;
      for (auto edge : {y + gap, y - h - gap}) {
        const auto top = std::clamp(edge, int64_t(top_margin), int64_t(bottom() - h));
        const Rect rect{static_cast<int32_t>(left), static_cast<int32_t>(top), w, h};
        if (std::ranges::none_of(visible, [&](const auto &other) { return rect.overlaps(other, gap); }))
          return rect;
      }
    }
    if (full) return {};
    Rect rect{right_to_left() ? edge_margin : width() - w - edge_margin, top, w, h};
    while (rect.top <= bottom() - h) {
      const auto overlap = std::ranges::find_if(visible,
          [&](const auto &other) { return rect.overlaps(other, gap); });
      if (overlap == visible.end()) return rect;
      rect.top = static_cast<int32_t>(std::min(int64_t(INT32_MAX) - h,
                                             int64_t(overlap->bottom()) + gap));
    }
    full = true;
    return {};
  }
};

bool add(plainroot_ui_widget *parent, plainroot_ui_widget *child) {
  return plainroot_ui_widget_add_child_v1(parent, child) == PLAINROOT_UI_RESULT_OK;
}

plainroot_ui_context *create_context(const plainroot_toolkit_font_set *fonts,
                                     const char *language) {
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
  return plainroot_toolkit_ui_context_create_with_fonts_v1(fonts, &options);
}

}  // namespace

Popup::Popup(plainroot_toolkit_application *application, const plainroot_toolkit_font_set *fonts,
             uint32_t id, Callback dismiss,
             Callback shown, PauseCallback pause, ActionCallback action, void *data)
    : application_(application), fonts_(fonts), dismiss_(dismiss), shown_(shown),
      pause_(pause), action_(action), data_(data), id_(id) {}

Popup::~Popup() {
  hide();
  release_context();
}

void Popup::hide() {
  if (window_ != nullptr) {
    pause_(data_, id_, false);
    plainroot_toolkit_window_destroy(window_);
  }
  window_ = nullptr;
  texture_ = 0;
  symbolic_.fill(0);
  body_textures_.fill(0);
  action_textures_.fill(0);
  for (auto &button : action_buttons_) button.uploaded = false;
  ready_ = false;
  keyboard_enabled_ = false;
  keyboard_armed_ = false;
  pointer_present_ = false;
}

bool Popup::release_context() {
  if (context_ == nullptr) return true;
  // Toolkit rejects unfollow while any window still borrows this context.
  if (plainroot_toolkit_application_unfollow_active_theme_v1(application_, context_) !=
      PLAINROOT_TOOLKIT_RESULT_OK)
    return false;
  plainroot_ui_context_destroy(context_);
  context_ = nullptr;
  return true;
}

int32_t Popup::gap() const {
  float gap = 8;
  plainroot_ui_context_spacing_v2(context_, PLAINROOT_UI_SPACE_2, &gap);
  return static_cast<int32_t>(std::ceil(gap));
}

plainroot_ui_result_v1 Popup::observe_pointer(
    void *data, plainroot_ui_widget *, const plainroot_ui_event_v1 *event, uint8_t *) {
  if (event->type == PLAINROOT_UI_EVENT_POINTER_DOWN) {
    auto &popup = *static_cast<Popup *>(data);
    popup.keyboard_armed_ = true;
    popup.update_keyboard();
  }
  return PLAINROOT_UI_RESULT_OK;
}

bool Popup::build_content(const char *language) {
  context_ = create_context(fonts_, language);
  if (context_ == nullptr) return false;
  float gap = 8;
  plainroot_ui_context_spacing_v2(context_, PLAINROOT_UI_SPACE_2, &gap);
  auto *card = plainroot_ui_card_create_v1(context_, PLAINROOT_UI_CARD_FILLED, 0);
  auto *column = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL, 0, 1);
  header_ = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_HORIZONTAL, gap, 0);
  icon_slot_ = plainroot_ui_alignment_create_v1(
      context_, PLAINROOT_UI_ALIGN_CENTER, PLAINROOT_UI_ALIGN_CENTER, 0);
  icon_widget_ = plainroot_ui_image_create_v1(context_, 0, 1, 1,
      notification_icon_size, notification_icon_size, PLAINROOT_UI_IMAGE_FIT_CONTAIN,
      nullptr, 0, 0);
  symbolic_widget_ = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_HORIZONTAL, 0, 0);
  auto *heading = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL, 0, 1);
  summary_ = plainroot_ui_label_create_v1(context_, "", 0, PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0);
  application_label_ = plainroot_ui_label_create_v1(
      context_, "", 0, PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 0);
  timestamp_ = plainroot_ui_label_create_v1(
      context_, "", 0, PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 0);
  default_action_ = plainroot_ui_button_create_v1(context_, "", 0, 0,
      [](void *data, plainroot_ui_widget *) {
        auto &popup = *static_cast<Popup *>(data);
        popup.action_(popup.data_, popup.id_, "default", popup.window_);
      }, this);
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
  details_ = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL, gap, 0);
  body_ = plainroot_ui_rich_text_create_v1(context_, 0, 0);
  auto *icon_overlay = plainroot_ui_overlay_create_v1(context_, 0);
  if (!add(card, column) || !add(column, header_) ||
      !add(header_, icon_slot_) || !add(icon_slot_, icon_overlay) ||
      !add(icon_overlay, icon_widget_) || !add(icon_overlay, symbolic_widget_) ||
      plainroot_ui_widget_set_minimum_size_v1(symbolic_widget_, 28, 28) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_render_callback_v1(symbolic_widget_, [](void *data,
          const plainroot_ui_rect_v1 *bounds, const plainroot_ui_theme_v1 *,
          plainroot_render_command_list_v2 *commands) -> int {
        const auto &popup = *static_cast<Popup *>(data);
        const auto texture = popup.symbolic_[popup.style_];
        if (texture == 0) return 1;
        float rgba[4]{};
        plainroot_ui_context_theme_color_v5(popup.context_, popup.body_color_, rgba);
        plainroot::render::Canvas2D canvas(commands, {bounds->x, bounds->y, bounds->width, bounds->height});
        canvas.draw_image(texture, {bounds->x + (bounds->width - 24) / 2,
            bounds->y + (bounds->height - 24) / 2, 24, 24}, {rgba[0], rgba[1], rgba[2], rgba[3]});
        return canvas.finish();
      }, this) != PLAINROOT_UI_RESULT_OK ||
      !add(header_, heading) || !add(heading, summary_) || !add(heading, default_action_) ||
      !add(heading, application_label_) || !add(heading, timestamp_) || !add(header_, close) ||
      plainroot_ui_widget_set_minimum_size_v1(close, 48, 48) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_label_set_typography_v1(timestamp_, PLAINROOT_UI_LABEL_LABEL_SMALL) !=
          PLAINROOT_UI_RESULT_OK ||
      !add(column, scroll_) ||
      !add(scroll_, body_layout) || !add(body_layout, body_padding) ||
      !add(body_padding, details_) || !add(details_, body_) ||
      plainroot_ui_widget_set_input_callbacks_v1(card, observe_pointer, nullptr, nullptr, this) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_input_callbacks_v1(body_, observe_pointer, nullptr, nullptr, this) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_input_callbacks_v1(scroll_, observe_pointer, nullptr, nullptr, this) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_input_callbacks_v1(default_action_, observe_pointer, nullptr, nullptr,
          this) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_button_set_style_v1(default_action_, PLAINROOT_UI_BUTTON_STYLE_TEXT) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_button_set_text_alignment_v1(default_action_, PLAINROOT_UI_ALIGN_START) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_label_set_typography_v1(summary_, PLAINROOT_UI_LABEL_TITLE_MEDIUM) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_label_set_typography_v1(application_label_, PLAINROOT_UI_LABEL_LABEL_SMALL) !=
          PLAINROOT_UI_RESULT_OK ||
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_context_set_root_v1(context_, card) != PLAINROOT_UI_RESULT_OK) {
    plainroot_ui_context_destroy(context_);
    context_ = nullptr;
    return false;
  }
  return true;
}

uint32_t Popup::measure_height(bool has_body) {
  const plainroot_ui_rect_v1 area{sizeof(area), 0, 0,
      static_cast<float>(bounds_.width), static_cast<float>(height_limit_)};
  if (plainroot_ui_context_layout_v1(context_, &area) != PLAINROOT_UI_RESULT_OK)
    return 0;

  plainroot_ui_rect_v1 header{sizeof(header), 0, 0, 0, 0};
  if (plainroot_ui_widget_bounds_v1(header_, &header) != PLAINROOT_UI_RESULT_OK)
    return 0;
  auto bottom = header.y + header.height;
  if (has_body) {
    // Start alignment keeps the contents at their natural height within the viewport.
    plainroot_ui_rect_v1 details{sizeof(details), 0, 0, 0, 0};
    if (plainroot_ui_widget_bounds_v1(details_, &details) != PLAINROOT_UI_RESULT_OK)
      return 0;
    bottom = details.y + details.height;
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
  options.anchors = PLAINROOT_TOOLKIT_LAYER_ANCHOR_TOP | PLAINROOT_TOOLKIT_LAYER_ANCHOR_LEFT;
  options.width = bounds_.width;
  options.height = bounds_.height;
  options.keyboard_interactivity = PLAINROOT_TOOLKIT_LAYER_KEYBOARD_NONE;
  options.ui_context = context_;
  std::ranges::copy(margins(bounds_.left, bounds_.top), options.margins);
  options.transparent = 1;
  if (plainroot_toolkit_window_create_layer_v1(application_, &options,
          [](void *data, plainroot_toolkit_window *) {
            auto &popup = *static_cast<Popup *>(data);
            popup.dismiss_(popup.data_, popup.id_);
            return 1;
          }, this, &window_, nullptr, 0) != PLAINROOT_TOOLKIT_RESULT_OK)
    return false;
  requested_bounds_ = bounds_;
  if (plainroot_toolkit_window_set_pointer_presence_callback_v1(window_,
          [](void *data, plainroot_toolkit_window *, uint32_t present) {
            auto &popup = *static_cast<Popup *>(data);
            popup.pointer_present_ = present != 0;
            popup.pause_(popup.data_, popup.id_, popup.pointer_present_);
          }, this) != PLAINROOT_TOOLKIT_RESULT_OK)
    return false;
  return plainroot_toolkit_window_set_ready_callback_v1(window_,
      [](void *data, plainroot_toolkit_window *) {
        auto &popup = *static_cast<Popup *>(data);
        popup.ready_ = true;
        popup.update_icon();
        popup.update_action_icons();
        if (plainroot_notification_body_has_images_v1(popup.body_model_.get()) &&
            popup.render_body()) {
          const auto height = popup.measure_height(true);
          if (height != 0) popup.bounds_.height = height;
        }
        (void)popup.resize();
        popup.shown_(popup.data_, popup.id_);
        if (popup.pointer_present_) popup.pause_(popup.data_, popup.id_, true);
      }, this) == PLAINROOT_TOOLKIT_RESULT_OK;
}

bool Popup::set_content(const Notification &notice, bool &has_body) {
  if (icon_ != notice.icon || style_ != notice.style()) icon_dirty_ = true;
  icon_ = notice.icon;
  style_ = notice.style();
  body_color_ = PLAINROOT_UI_COLOR_ON_SURFACE_V3;
  std::array<plainroot_ui_style_rule_v2, 4> rules{};
  size_t rule_count = 0;
  {
    struct Colors { uint32_t surface; uint32_t foreground; };
    auto colors = Colors{PLAINROOT_UI_COLOR_SURFACE_CONTAINER_HIGH_V3, PLAINROOT_UI_COLOR_ON_SURFACE_V3};
    if (style_ == PLAINROOT_NOTIFICATION_STYLE_DANGER)
      colors = {PLAINROOT_UI_COLOR_ERROR_CONTAINER_V3, PLAINROOT_UI_COLOR_ON_ERROR_CONTAINER_V3};
    else if (style_ == PLAINROOT_NOTIFICATION_STYLE_INFO)
      colors = {PLAINROOT_UI_COLOR_INFO_CONTAINER_V5, PLAINROOT_UI_COLOR_ON_INFO_CONTAINER_V5};
    body_color_ = colors.foreground;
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
    summary.declarations.base.text_color_role = body_color_;
    dismiss = summary;
    dismiss.widget_role = PLAINROOT_UI_WIDGET_BUTTON;
    rule_count = rules.size();
  }

  const std::string_view summary = notice.summary.empty()
      ? tr("Notification") : std::string_view(notice.summary);
  const std::string_view application = notice.application == summary
      ? std::string_view{} : std::string_view(notice.application);
  const std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> received(
      notice.timestamp ? g_date_time_new_from_unix_local(notice.timestamp) : nullptr,
      g_date_time_unref);
  const std::unique_ptr<gchar, decltype(&g_free)> formatted(
      received ? g_date_time_format(received.get(), "%X") : nullptr, g_free);
  body_model_.reset(plainroot_notification_body_create_v1(notice.body.data(), notice.body.size()));
  if (!body_model_ || !set_actions(notice)) return false;
  const bool has_text = plainroot_notification_body_has_content_v1(body_model_.get()) != 0;
  has_body = has_text || !action_buttons_.empty();
  plainroot_ui_scroll_area_set_offset_v1(scroll_, 0, 0);
  return plainroot_ui_context_set_style_rules_v2(context_, rules.data(), rule_count) ==
          PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_visible_v1(icon_widget_, icon_ != nullptr) == PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_visible_v1(symbolic_widget_, icon_ == nullptr) == PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_text_v1(summary_, summary.data(), summary.size()) ==
          PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_text_v1(application_label_,
          application.empty() ? "" : application.data(), application.size()) ==
          PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_visible_v1(application_label_, !application.empty()) ==
          PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_text_v1(timestamp_, formatted ? formatted.get() : "",
          formatted ? std::char_traits<char>::length(formatted.get()) : 0) ==
          PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_visible_v1(timestamp_, formatted != nullptr) == PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_text_v1(default_action_, summary.data(), summary.size()) ==
          PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_visible_v1(summary_, !default_action_enabled_) ==
          PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_visible_v1(default_action_, default_action_enabled_) ==
          PLAINROOT_UI_RESULT_OK &&
      plainroot_ui_widget_set_visible_v1(body_, has_text) == PLAINROOT_UI_RESULT_OK &&
      render_body() &&
      plainroot_ui_widget_set_visible_v1(scroll_, has_body) == PLAINROOT_UI_RESULT_OK;
}

bool Popup::set_actions(const Notification &notice) {
  if (actions_ != nullptr) {
    if (plainroot_ui_widget_destroy_subtree_v1(actions_) != PLAINROOT_UI_RESULT_OK) return false;
    actions_ = nullptr;
  }
  action_buttons_.clear();
  default_action_enabled_ =
      std::ranges::find(notice.actions, "default", &Action::key) != notice.actions.end();
  if (notice.actions.size() == static_cast<size_t>(default_action_enabled_)) return true;

  const float spacing = gap();
  actions_ = plainroot_ui_wrap_create_v1(context_, spacing, spacing, 0);
  if (!add(details_, actions_)) return false;
  try {
    action_buttons_.reserve(notice.actions.size());
    for (const auto &action : notice.actions) {
      if (action.key == "default") continue;
      auto &button = action_buttons_.emplace_back(ActionButton{this, action.key, nullptr, {}});
      if (notice.action_icons && action.key.find_first_of("/\\:") == std::string::npos)
        button.icon = load_icon(action.key.c_str());
      const auto clicked = [](void *data, plainroot_ui_widget *) {
        const auto &button = *static_cast<const ActionButton *>(data);
        auto &popup = *button.popup;
        popup.action_(popup.data_, popup.id_, button.key.c_str(), popup.window_);
      };
      if (button.icon) {
        button.widget = plainroot_ui_icon_button_create_v1(context_, PLAINROOT_UI_ICON_ARROW_FORWARD,
            action.label.data(), action.label.size(), 0, clicked, &button);
      } else {
        button.widget = plainroot_ui_button_create_v1(
            context_, action.label.data(), action.label.size(), 0, clicked, &button);
        if (plainroot_ui_button_set_style_v1(button.widget, PLAINROOT_UI_BUTTON_STYLE_TEXT) !=
            PLAINROOT_UI_RESULT_OK) return false;
      }
      if (plainroot_ui_widget_set_minimum_size_v1(button.widget, 48, 48) != PLAINROOT_UI_RESULT_OK ||
          !add(actions_, button.widget) ||
          plainroot_ui_widget_set_input_callbacks_v1(
              button.widget, observe_pointer, nullptr, nullptr, this) != PLAINROOT_UI_RESULT_OK)
        return false;
    }
  } catch (const std::bad_alloc &) {
    return false;
  }
  return true;
}

void Popup::update_action_icons() {
  if (!ready_) return;
  for (size_t index = 0; index < action_buttons_.size(); ++index) {
    auto &button = action_buttons_[index];
    if (!button.icon || button.uploaded) continue;
    const auto &icon = *button.icon;
    auto &texture = action_textures_[index];
    const plainroot_toolkit_image_data_v1 pixels{sizeof(pixels), icon.width, icon.height,
        size_t(icon.width) * 4, icon.rgba.data(), icon.rgba.size()};
    const auto result = texture == 0
        ? plainroot_toolkit_window_create_image_v1(window_, &pixels, &texture, nullptr, 0)
        : plainroot_toolkit_window_update_image_v1(window_, texture, &pixels, nullptr, 0);
    if (result == PLAINROOT_TOOLKIT_RESULT_OK)
      button.uploaded = plainroot_ui_icon_button_set_image_v1(
          button.widget, texture, icon.width, icon.height) == PLAINROOT_UI_RESULT_OK;
  }
}

bool Popup::render_body() {
  plainroot_notification_body_view_v1 options{};
  options.struct_size = sizeof(options);
  options.text_color = body_color_;
  options.link_color = body_color_ == PLAINROOT_UI_COLOR_ON_SURFACE_V3
      ? uint32_t{PLAINROOT_UI_COLOR_PRIMARY_V3} : body_color_;
  options.link_activated = [](void *, const char *uri, uint32_t length) {
    if (plainroot_notification_body_open_link_v1(uri, length) != PLAINROOT_NOTIFICATIONS_OK)
      g_warning("Could not open notification link");
  };
  options.link_data = this;
  options.upload_data = this;
  if (ready_) {
    options.upload = [](void *data, size_t index, const plainroot_toolkit_image_data_v1 *pixels) {
      auto &popup = *static_cast<Popup *>(data);
      auto &texture = popup.body_textures_[index];
      const auto result = texture == 0
          ? plainroot_toolkit_window_create_image_v1(
                popup.window_, pixels, &texture, nullptr, 0)
          : plainroot_toolkit_window_update_image_v1(
                popup.window_, texture, pixels, nullptr, 0);
      return result == PLAINROOT_TOOLKIT_RESULT_OK ? texture : plainroot_render_image_id{};
    };
  }
  return plainroot_ui_rich_text_clear_v1(body_) == PLAINROOT_UI_RESULT_OK &&
      plainroot_notification_body_append_v1(body_model_.get(), body_, &options) == PLAINROOT_UI_RESULT_OK;
}

void Popup::update_keyboard() {
  const bool wants_keyboard = keyboard_armed_ &&
      (plainroot_notification_body_has_links_v1(body_model_.get()) != 0 ||
       default_action_enabled_ || !action_buttons_.empty());
  if (wants_keyboard == keyboard_enabled_) return;
  const auto mode = wants_keyboard ? PLAINROOT_TOOLKIT_LAYER_KEYBOARD_ON_DEMAND
                                   : PLAINROOT_TOOLKIT_LAYER_KEYBOARD_NONE;
  if (plainroot_toolkit_layer_window_set_keyboard_interactivity_v1(window_, mode) ==
      PLAINROOT_TOOLKIT_RESULT_OK)
    keyboard_enabled_ = wants_keyboard;
}

void Popup::update_icon() {
  if (!icon_ && symbolic_[style_] == 0)
    symbolic_[style_] = plainroot_notification_icon_create_symbolic_v1(window_, style_);
  if (!icon_dirty_) return;
  icon_dirty_ = false;
  if (icon_ != nullptr) {
    const plainroot_toolkit_image_data_v1 image{sizeof(image),
        icon_->width, icon_->height, size_t(icon_->width) * 4,
        icon_->rgba.data(), icon_->rgba.size()};
    const auto result = texture_ == 0
        ? plainroot_toolkit_window_create_image_v1(window_, &image, &texture_, nullptr, 0)
        : plainroot_toolkit_window_update_image_v1(window_, texture_, &image, nullptr, 0);
    if (result == PLAINROOT_TOOLKIT_RESULT_OK) {
      plainroot_ui_image_set_resource_v1(icon_widget_, texture_, icon_->width, icon_->height);
      return;
    }
  }
  plainroot_ui_image_set_resource_v1(icon_widget_, 0, 1, 1);
}

bool Popup::resize() {
  if (bounds_ == requested_bounds_) return true;
  const auto insets = margins(bounds_.left, bounds_.top);
  if (plainroot_toolkit_layer_window_set_bounds_v1(
          window_, bounds_.width, bounds_.height, insets.data()) != PLAINROOT_TOOLKIT_RESULT_OK)
    return false;
  requested_bounds_ = bounds_;
  return true;
}

bool Popup::prepare(const Notification &notice, uint32_t width, uint32_t height_limit) {
  if (context_ == nullptr) {
    if (!build_content(plainroot_i18n_language_tag_v1())) return false;
    plainroot_toolkit_application_follow_active_theme_v1(application_, context_, nullptr, 0);
  }
  if (notice.shown && bounds_.height != 0 && bounds_.width == width && height_limit_ == height_limit)
    return true;
  bounds_.width = width;
  height_limit_ = height_limit;
  bool has_body = false;
  bounds_.height = set_content(notice, has_body) ? measure_height(has_body) : 0;
  content_changed_ = bounds_.height != 0;
  return content_changed_;
}

bool Popup::show(uint64_t output_id, int32_t left, int32_t top) {
  output_id_ = output_id;
  bounds_.left = left;
  bounds_.top = top;
  if (window_ == nullptr && !create(output_id)) return false;
  if (ready_) {
    if (!resize()) return false;
    update_keyboard();
    update_icon();
    update_action_icons();
  }
  if (content_changed_ && plainroot_toolkit_window_request_redraw(window_) != PLAINROOT_TOOLKIT_RESULT_OK)
    return false;
  if (content_changed_ && ready_) {
    shown_(data_, id_);
    if (pointer_present_) pause_(data_, id_, true);
  }
  content_changed_ = false;
  return true;
}

PopupStack::PopupStack(plainroot_toolkit_application *application, Popup::Callback dismiss,
                       Popup::Callback shown, Popup::PauseCallback pause, Popup::ActionCallback action,
                       void *data)
    : application_(application), dismiss_(dismiss), shown_(shown),
      pause_(pause), action_(action), data_(data) {}

PopupStack::~PopupStack() {
  if (cleanup_source_ != 0) g_source_remove(cleanup_source_);
}

void PopupStack::refresh(const std::list<Notification> &notifications) {
  std::vector<OutputLane> lanes;
  const auto count = plainroot_toolkit_application_output_count_v1(application_);
  try {
    for (size_t index = 0; index < count; ++index) {
      plainroot_toolkit_output_v1 output{};
      output.struct_size = sizeof(output);
      if (plainroot_toolkit_application_get_output_v1(application_, index, &output) !=
              PLAINROOT_TOOLKIT_RESULT_OK || output.width_logical < 160 ||
          output.height_logical <= top_margin + bottom_clearance ||
          output.width_logical > INT32_MAX || output.height_logical > INT32_MAX)
        continue;
      lanes.push_back(OutputLane{.output = output, .visible = {}});
      lanes.back().visible.reserve(notifications.size());
    }
  } catch (const std::bad_alloc &) {
    return;
  }

  std::list<Popup> next;
  if (!lanes.empty() && !notifications.empty() && !fonts_) {
    plainroot_toolkit_font_resolver_options_v1 options{};
    options.struct_size = sizeof(options);
    options.language = plainroot_i18n_language_tag_v1();
    fonts_.reset(plainroot_toolkit_font_set_create_with_emphasis_v1(&options));
  }
  if (!lanes.empty() && fonts_) {
    for (const auto &notice : notifications) {
      auto lane = lanes.begin();
      if (notice.placement) {
        const auto requested = std::ranges::find_if(lanes,
            [&](const auto &candidate) { return candidate.contains(*notice.placement); });
        if (requested != lanes.end()) lane = requested;
      }
      if (lane->visible.size() >= lane->capacity() || (lane->full && !notice.placement)) continue;
      const auto available = lane->output.width_logical - 2 * edge_margin;
      const auto width = lane->output.width_logical < 600 ? available : std::min(maximum_width, available);
      const auto limit = std::min(maximum_height, static_cast<uint32_t>(lane->bottom() - top_margin));
      auto popup = std::ranges::find_if(visible_, [&](const auto &candidate) {
        return candidate.id() == notice.id && candidate.output_id() == lane->output.output_id;
      });
      if (popup == visible_.end()) {
        try {
          popup = visible_.emplace(visible_.end(), application_, fonts_.get(), notice.id, dismiss_, shown_,
                                   pause_, action_, data_);
        } catch (const std::bad_alloc &) {
          break;
        }
      }
      if (!popup->prepare(notice, width, limit)) continue;
      const auto spacing = popup->gap();
      const auto slot = lane->slot(width, popup->height(), spacing, notice.placement);
      if (!slot || !popup->show(lane->output.output_id, slot->left, slot->top)) continue;
      lane->visible.push_back(*slot);
      if (!notice.placement)
        lane->top = static_cast<int32_t>(std::min(int64_t(INT32_MAX),
                                                 int64_t(slot->bottom()) + spacing));
      next.splice(next.end(), visible_, popup);
    }
  }
  for (auto &popup : visible_) popup.hide();
  retired_.splice(retired_.end(), visible_);
  visible_.swap(next);

  if (!retired_.empty() && cleanup_source_ == 0) {
    cleanup_source_ = g_idle_add([](gpointer data) -> gboolean {
      auto &stack = *static_cast<PopupStack *>(data);
      for (auto popup = stack.retired_.begin(); popup != stack.retired_.end();) {
        if (popup->release_context()) popup = stack.retired_.erase(popup);
        else ++popup;
      }
      if (!stack.retired_.empty()) return G_SOURCE_CONTINUE;
      stack.cleanup_source_ = 0;
      return G_SOURCE_REMOVE;
    }, this);
  }
}

}  // namespace plainroot::notifications
