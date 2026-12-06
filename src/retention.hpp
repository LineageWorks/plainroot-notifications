#pragma once

#include <cstdint>
#include <list>
#include <string>

struct sqlite3;

namespace plainroot::notifications {

struct Notification;

class NotificationStore {
 public:
  NotificationStore() = default;
  ~NotificationStore();
  NotificationStore(const NotificationStore &) = delete;
  NotificationStore &operator=(const NotificationStore &) = delete;

  bool open(std::string bus_id);
  bool read(uint32_t &sequence, std::list<Notification> &entries);
  void close();
  bool write(uint32_t sequence, const Notification &notice);
  bool remove(uint32_t id);
  bool mark_read();
  bool available() const { return db_ != nullptr; }

 private:
  sqlite3 *db_ = nullptr;
  std::string bus_id_;
};

}  // namespace plainroot::notifications
