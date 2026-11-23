#include "sound.hpp"

#include <canberra.h>
#include <sys/stat.h>

namespace plainroot::notifications {
namespace {

bool local_sound_file(const std::string &filename) {
  if (filename.empty() || filename.front() != '/') return false;
  struct stat info {};
  return stat(filename.c_str(), &info) == 0 && S_ISREG(info.st_mode) &&
      info.st_size > 0 && info.st_size <= 8 * 1024 * 1024;
}

}  // namespace

NotificationSound::~NotificationSound() {
  if (context_ != nullptr) ca_context_destroy(context_);
}

void NotificationSound::initialize() {
  ca_context *context = nullptr;
  if (ca_context_create(&context) != CA_SUCCESS) return;
  if (ca_context_change_props(context, CA_PROP_APPLICATION_ID, "org.plainroot.Notifications",
                              CA_PROP_APPLICATION_NAME, "PlainrootDE Notifications", nullptr) !=
          CA_SUCCESS ||
      ca_context_open(context) != CA_SUCCESS) {
    ca_context_destroy(context);
    return;
  }
  context_ = context;
}

void NotificationSound::play(uint32_t id, const SoundHint &hint) {
  if (!context_ || hint.suppressed) return;
  if (local_sound_file(hint.file) &&
      ca_context_play(context_, id, CA_PROP_MEDIA_FILENAME, hint.file.c_str(), nullptr) == CA_SUCCESS)
    return;
  if (!hint.name.empty() && hint.name != "." && hint.name != ".." &&
      hint.name.find('/') == std::string::npos)
    (void)ca_context_play(context_, id, CA_PROP_EVENT_ID, hint.name.c_str(), nullptr);
}

void NotificationSound::cancel(uint32_t id) {
  if (context_ != nullptr) (void)ca_context_cancel(context_, id);
}

}  // namespace plainroot::notifications
