#include "retention.hpp"
#include "notifications.hpp"

#include <plainroot/notifications/client.h>

#include <glib.h>
#include <sqlite3.h>

#include <algorithm>
#include <memory>
#include <utility>

namespace plainroot::notifications {
namespace {

using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

bool exec(sqlite3 *db, const char *sql) {
  return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

Statement prepare(sqlite3 *db, const char *sql) {
  sqlite3_stmt *statement = nullptr;
  sqlite3_prepare_v2(db, sql, -1, &statement, nullptr);
  return {statement, sqlite3_finalize};
}

std::string read_text(sqlite3_stmt *statement, int column, int limit) {
  const auto *text = reinterpret_cast<const char *>(sqlite3_column_text(statement, column));
  const int size = sqlite3_column_bytes(statement, column);
  if (!text || size > limit || !g_utf8_validate(text, size, nullptr)) return {};
  return {text, static_cast<size_t>(size)};
}

std::vector<Action> read_actions(sqlite3_stmt *statement, int column) {
  const auto *data = sqlite3_column_blob(statement, column);
  const auto size = sqlite3_column_bytes(statement, column);
  if (!data || size <= 0 || size > 32 * 1024) return {};
  const std::unique_ptr<GBytes, decltype(&g_bytes_unref)> bytes(
      g_bytes_new_static(data, size), g_bytes_unref);
  const std::unique_ptr<GVariant, decltype(&g_variant_unref)> value(
      g_variant_ref_sink(g_variant_new_from_bytes(G_VARIANT_TYPE("a(ss)"), bytes.get(), FALSE)),
      g_variant_unref);
  if (!g_variant_is_normal_form(value.get()) || g_variant_n_children(value.get()) > maximum_actions)
    return {};
  std::vector<Action> actions;
  GVariantIter iterator;
  g_variant_iter_init(&iterator, value.get());
  const char *key = nullptr, *label = nullptr;
  while (g_variant_iter_next(&iterator, "(&s&s)", &key, &label))
    actions.push_back({key, label});
  return actions;
}

bool write_entry(sqlite3 *db, const Notification &notice, const std::string &bus_id) {
  constexpr auto sql =
      "INSERT OR REPLACE INTO notifications (id,bus,sender,summary,body,application,desktop_entry,"
      "category,urgency,resident,action_icons,icon_width,icon_height,icon,actions,received,unread) "
      "VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17)";
  auto statement = prepare(db, sql);
  if (!statement) return false;
  GVariantBuilder builder;
  g_variant_builder_init(&builder, G_VARIANT_TYPE("a(ss)"));
  for (const auto &action : notice.actions)
    g_variant_builder_add(&builder, "(ss)", action.key.c_str(), action.label.c_str());
  const std::unique_ptr<GVariant, decltype(&g_variant_unref)> actions(
      g_variant_ref_sink(g_variant_builder_end(&builder)), g_variant_unref);
  auto *stmt = statement.get();
  const auto bind_text = [&](int index, const std::string &value) {
    return sqlite3_bind_text(stmt, index, value.c_str(), value.size(), SQLITE_STATIC) == SQLITE_OK;
  };
  const auto &icon = notice.icon;
  return sqlite3_bind_int64(stmt, 1, notice.id) == SQLITE_OK &&
      bind_text(2, bus_id) && bind_text(3, notice.sender) && bind_text(4, notice.summary) &&
      bind_text(5, notice.body) && bind_text(6, notice.application) &&
      bind_text(7, notice.desktop_entry) && bind_text(8, notice.category) &&
      sqlite3_bind_int(stmt, 9, notice.urgency) == SQLITE_OK &&
      sqlite3_bind_int(stmt, 10, notice.resident) == SQLITE_OK &&
      sqlite3_bind_int(stmt, 11, notice.action_icons) == SQLITE_OK &&
      sqlite3_bind_int(stmt, 12, icon ? icon->width : 0) == SQLITE_OK &&
      sqlite3_bind_int(stmt, 13, icon ? icon->height : 0) == SQLITE_OK &&
      sqlite3_bind_blob(stmt, 14, icon ? icon->rgba.data() : nullptr,
              icon ? icon->rgba.size() : 0, SQLITE_STATIC) == SQLITE_OK &&
      sqlite3_bind_blob(stmt, 15, g_variant_get_data(actions.get()),
              g_variant_get_size(actions.get()), SQLITE_TRANSIENT) == SQLITE_OK &&
      sqlite3_bind_int64(stmt, 16, notice.timestamp) == SQLITE_OK &&
      sqlite3_bind_int(stmt, 17, notice.unread) == SQLITE_OK &&
      sqlite3_step(stmt) == SQLITE_DONE;
}

}  // namespace

NotificationStore::~NotificationStore() {
  close();
}

void NotificationStore::close() {
  sqlite3_close(db_);
  db_ = nullptr;
}

bool NotificationStore::open(std::string bus_id) {
  constexpr auto schema =
      "BEGIN;"
      "CREATE TABLE IF NOT EXISTS sequence (key INTEGER PRIMARY KEY CHECK(key=1), value INTEGER);"
      "INSERT OR IGNORE INTO sequence VALUES (1,0);"
      "CREATE TABLE IF NOT EXISTS notifications (id INTEGER PRIMARY KEY, bus TEXT, sender TEXT,"
      "summary TEXT, body TEXT, application TEXT, desktop_entry TEXT, category TEXT, urgency INTEGER,"
      "resident INTEGER, action_icons INTEGER, icon_width INTEGER, icon_height INTEGER, icon BLOB,"
      "actions BLOB,received INTEGER NOT NULL DEFAULT 0,unread INTEGER NOT NULL DEFAULT 1);"
      "COMMIT;";
  const auto *state_home = g_getenv("XDG_STATE_HOME");
  const std::unique_ptr<gchar, decltype(&g_free)> directory(
      state_home && g_path_is_absolute(state_home)
          ? g_build_filename(state_home, "plainroot", "notifications", nullptr)
          : g_build_filename(g_get_home_dir(), ".local", "state", "plainroot", "notifications", nullptr),
      g_free);
  if (g_mkdir_with_parents(directory.get(), 0700) != 0) return false;
  const std::unique_ptr<gchar, decltype(&g_free)> path(
      g_build_filename(directory.get(), "history.sqlite", nullptr), g_free);
  sqlite3 *db = nullptr;
  const int status = sqlite3_open_v2(path.get(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                                     nullptr);
  if (status != SQLITE_OK || !exec(db, schema)) {
    sqlite3_close(db);
    return false;
  }
  const auto ensure_column = [&](const char *name, const char *migration) {
    return sqlite3_table_column_metadata(db, nullptr, "notifications", name,
               nullptr, nullptr, nullptr, nullptr, nullptr) == SQLITE_OK || exec(db, migration);
  };
  if (!ensure_column("received", "ALTER TABLE notifications ADD COLUMN received INTEGER NOT NULL DEFAULT 0") ||
      !ensure_column("unread", "ALTER TABLE notifications ADD COLUMN unread INTEGER NOT NULL DEFAULT 1")) {
    sqlite3_close(db);
    return false;
  }
  db_ = db;
  bus_id_ = std::move(bus_id);
  return true;
}

bool NotificationStore::read(uint32_t &sequence, std::list<Notification> &entries) {
  auto counter = prepare(db_, "SELECT value FROM sequence WHERE key=1");
  if (!counter || sqlite3_step(counter.get()) != SQLITE_ROW) return false;
  const auto saved = sqlite3_column_int64(counter.get(), 0);
  if (saved < 0 || saved > UINT32_MAX) return false;
  auto rows = prepare(db_,
      "SELECT id,bus,sender,summary,body,application,desktop_entry,category,urgency,resident,"
      "action_icons,icon_width,icon_height,icon,actions,received,unread FROM notifications ORDER BY id DESC LIMIT 64");
  if (!rows) return false;
  auto *stmt = rows.get();
  std::list<Notification> result;
  int status;
  while ((status = sqlite3_step(stmt)) == SQLITE_ROW) {
    const auto id = sqlite3_column_int64(stmt, 0);
    if (id <= 0 || id > saved) continue;
    auto &notice = result.emplace_back();
    notice.id = static_cast<uint32_t>(id);
    notice.summary = read_text(stmt, 3, 4096);
    notice.body = read_text(stmt, 4, 16384);
    notice.application = read_text(stmt, 5, 1024);
    notice.desktop_entry = read_text(stmt, 6, 256);
    notice.category = read_text(stmt, 7, 128);
    const int urgency = sqlite3_column_int(stmt, 8);
    if (urgency >= PLAINROOT_NOTIFICATION_LOW && urgency <= PLAINROOT_NOTIFICATION_CRITICAL)
      notice.urgency = static_cast<uint8_t>(urgency);
    if (!bus_id_.empty() && read_text(stmt, 1, 32) == bus_id_) {
      notice.sender = read_text(stmt, 2, 255);
      if (notice.sender.starts_with(':')) {
        notice.resident = sqlite3_column_int(stmt, 9) == 1;
        notice.action_icons = sqlite3_column_int(stmt, 10) == 1;
        notice.actions = read_actions(stmt, 14);
      }
    }
    const auto width = sqlite3_column_int(stmt, 11);
    const auto height = sqlite3_column_int(stmt, 12);
    const auto extent = static_cast<int>(PLAINROOT_NOTIFICATION_ICON_MAX_EXTENT_V1);
    const auto *icon = static_cast<const uint8_t *>(sqlite3_column_blob(stmt, 13));
    if (icon && width > 0 && width <= extent && height > 0 && height <= extent &&
        sqlite3_column_bytes(stmt, 13) == width * height * 4)
      notice.icon = copy_icon(width, height, size_t(width) * 4, 4, icon);
    notice.timestamp = std::max<sqlite3_int64>(0, sqlite3_column_int64(stmt, 15));
    notice.unread = sqlite3_column_int(stmt, 16) != 0;
    notice.shown = true;
  }
  if (status != SQLITE_DONE) return false;
  sequence = static_cast<uint32_t>(saved);
  entries = std::move(result);
  return true;
}

bool NotificationStore::write(uint32_t sequence, const Notification &notice) {
  if (!exec(db_, "BEGIN IMMEDIATE")) return false;
  auto counter = prepare(db_, "UPDATE sequence SET value=?1 WHERE key=1");
  const bool updated = counter && sqlite3_bind_int64(counter.get(), 1, sequence) == SQLITE_OK &&
      sqlite3_step(counter.get()) == SQLITE_DONE;
  const bool stored = updated && (notice.transient ? remove(notice.id)
                                                   : write_entry(db_, notice, bus_id_));
  if (stored && exec(db_, "COMMIT")) return true;
  (void)exec(db_, "ROLLBACK");
  return false;
}

bool NotificationStore::mark_read() {
  return exec(db_, "UPDATE notifications SET unread=0 WHERE unread<>0");
}

bool NotificationStore::remove(uint32_t id) {
  auto statement = prepare(db_, "DELETE FROM notifications WHERE id=?1");
  return statement && sqlite3_bind_int64(statement.get(), 1, id) == SQLITE_OK &&
      sqlite3_step(statement.get()) == SQLITE_DONE;
}

}  // namespace plainroot::notifications
