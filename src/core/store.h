// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Persistent state (reading positions, settings) in one SQLite file. No GTK, no crengine.
// Not thread-safe: use from one thread (the UI thread).
#include <memory>
#include <optional>
#include <string>

namespace er {

struct BookState {
  std::string position;  // engine position string (crengine XPointer); survives re-layout
  double progress = 0;   // 0..1
};

class Store {
 public:
  // $XDG_DATA_HOME/pagewren/pagewren.db (default ~/.local/share/pagewren/pagewren.db).
  static std::string defaultPath();
  // Opens or creates the database, creating parent directories. Returns null on failure
  // (including a database written by a newer schema version).
  static std::unique_ptr<Store> open(const std::string& path);
  ~Store();
  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;

  std::optional<BookState> bookState(const std::string& bookPath);
  bool saveBookState(const std::string& bookPath, const BookState& state);

  std::optional<int> intSetting(const std::string& key);
  bool setIntSetting(const std::string& key, int value);

 private:
  struct Impl;
  explicit Store(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace er
