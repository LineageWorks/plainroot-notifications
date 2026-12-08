/**
 * @file
 * @brief Rendering notification body markup, links, and images with Toolkit widgets.
 */

#ifndef PLAINROOT_NOTIFICATIONS_UI_H
#define PLAINROOT_NOTIFICATIONS_UI_H

#include <plainroot/notifications/client.h>
#include <plainroot/toolkit/toolkit.h>
#include <plainroot/ui/content.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Upload an approved symbolic notification glyph as a white alpha mask.
 * The caller may tint it with semantic colors and owns the returned image
 * in the supplied window. Returns zero if the upload fails. */
PLAINROOT_NOTIFICATIONS_API plainroot_render_image_id
plainroot_notification_icon_create_symbolic_v1(
    plainroot_toolkit_window *window, plainroot_notification_style_v1 style);

typedef struct plainroot_notification_body plainroot_notification_body;

enum { PLAINROOT_NOTIFICATION_BODY_IMAGE_LIMIT_V1 = 4 };

/** The body owns its parsed runs and decoded local image pixels. Failed image
 * loads retain alternative text. Create on the owning UI thread. */
PLAINROOT_NOTIFICATIONS_API plainroot_notification_body *
plainroot_notification_body_create_v1(const char *markup, size_t length);
PLAINROOT_NOTIFICATIONS_API void
plainroot_notification_body_destroy(plainroot_notification_body *body);
PLAINROOT_NOTIFICATIONS_API int
plainroot_notification_body_has_content_v1(const plainroot_notification_body *body);
PLAINROOT_NOTIFICATIONS_API int
plainroot_notification_body_has_links_v1(const plainroot_notification_body *body);
PLAINROOT_NOTIFICATIONS_API int
plainroot_notification_body_has_images_v1(const plainroot_notification_body *body);

typedef plainroot_render_image_id (*plainroot_notification_body_upload_fn)(
    void *user_data, size_t index, const plainroot_toolkit_image_data_v1 *pixels);

typedef struct {
  uint32_t struct_size;
  uint32_t text_color;
  uint32_t link_color;
  plainroot_ui_link_activated_fn link_activated;
  void *link_data;
  plainroot_notification_body_upload_fn upload;
  void *upload_data;
} plainroot_notification_body_view_v1;

/** A null upload callback reserves image space during layout. A callback
 * returning zero displays the alternative text instead. The host manages
 * returned image IDs through its normal render-resource lifecycle. */
PLAINROOT_NOTIFICATIONS_API plainroot_ui_result_v1
plainroot_notification_body_append_v1(const plainroot_notification_body *body,
    plainroot_ui_widget *rich_text, const plainroot_notification_body_view_v1 *options);

/** Open a destination from an explicit user interaction. Uses the staged
 * host opener for HTTP(S) when configured and the desktop handler otherwise. */
PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notification_body_open_link_v1(const char *uri, size_t length);

#ifdef __cplusplus
}
#endif
#endif
