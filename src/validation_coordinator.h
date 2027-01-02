#pragma once
#include "filesystem.h"

#include <QObject>

#include <functional>

class PortalTests;

namespace Portal {
class ValidationCoordinator final : public QObject {
  Q_OBJECT
 public:
  void start(Operation operation, bool directory, const Names& paths, const Names& names);
  void invalidate();
  void confirmOverwrite(bool confirm);
  [[nodiscard]] bool busy() const { return active_ != nullptr; }
  [[nodiscard]] bool overwritePending() const { return !overwrite_path_.isEmpty(); }
 signals:
  void aboutToFinish();
  void changed();
  void failed(ValidationError error);
  void accepted(const Names& paths);

 private:
  friend class ::PortalTests;
  std::function<void()> after_work_for_test_;
  void run(Operation operation, bool directory, const Names& paths, const Names& names, bool confirmed);
  quint64 generation_ = 0;
  std::shared_ptr<std::atomic_bool> active_;
  QByteArray overwrite_path_;
};
}  // namespace Portal
