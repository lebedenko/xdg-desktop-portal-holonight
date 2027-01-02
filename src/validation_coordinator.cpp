#include "validation_coordinator.h"

#include <QFutureWatcher>
#include <QtConcurrent>

namespace Portal {
void ValidationCoordinator::invalidate() {
  if (active_) {
    active_->store(true);
    active_.reset();
    ++generation_;
  }
  overwrite_path_.clear();
}

void ValidationCoordinator::start(Operation operation, bool directory, const Names& paths, const Names& names) {
  invalidate();
  run(operation, directory, paths, names, false);
}

void ValidationCoordinator::confirmOverwrite(bool confirm) {
  if (!overwritePending()) {
    return;
  }
  const auto path = std::exchange(overwrite_path_, {});
  if (confirm) {
    run(Operation::Save, false, {path}, {}, true);
  } else {
    emit changed();
  }
}

void ValidationCoordinator::run(Operation operation, bool directory, const Names& paths, const Names& names,
                                bool confirmed) {
  const auto token = active_ = std::make_shared<std::atomic_bool>(false);
  auto* watcher = new QFutureWatcher<ValidationResult>(this);
  connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation = ++generation_, confirmed] {
    watcher->deleteLater();
    if (generation != generation_) {
      return;
    }
    // Pending model reconciliation can invalidate this generation.
    emit aboutToFinish();
    if (generation != generation_) {
      return;
    }
    active_.reset();
    const auto result = watcher->result();
    if (!result) {
      emit failed(result.error());
    } else if (result->overwrite && !confirmed) {
      overwrite_path_ = result->paths.first();
    } else {
      emit accepted(result->paths);
    }
    emit changed();
  });
  watcher->setFuture(QtConcurrent::run([operation, directory, paths, names, token, after = after_work_for_test_] {
    auto result = validate(operation, directory, paths, names, token);
    if (after) {
      after();
    }
    return result;
  }));
  emit changed();
}
}  // namespace Portal
