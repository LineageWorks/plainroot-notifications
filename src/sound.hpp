#pragma once

#include <cstdint>
#include <string>

struct ca_context;

namespace plainroot::notifications {

struct SoundHint {
  std::string file;
  std::string name;
  bool suppressed = false;
};

class NotificationSound {
 public:
  NotificationSound() = default;
  ~NotificationSound();
  NotificationSound(const NotificationSound &) = delete;
  NotificationSound &operator=(const NotificationSound &) = delete;

  void initialize();
  bool available() const { return context_ != nullptr; }
  void play(uint32_t id, const SoundHint &hint);
  void cancel(uint32_t id);

 private:
  ca_context *context_ = nullptr;
};

}  // namespace plainroot::notifications
