#include "search_coordinator.h"

#include "controller.h"

#include <QMimeDatabase>
#include <QtConcurrent>

#include <algorithm>
#include <fcntl.h>
#include <unistd.h>
#include <utility>

namespace Portal {
namespace {
class Descriptor {
 public:
  explicit Descriptor(int descriptor) : fd_(descriptor) {}
  Descriptor(const Descriptor&) = delete;
  Descriptor& operator=(const Descriptor&) = delete;
  Descriptor(Descriptor&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  Descriptor& operator=(Descriptor&&) = delete;
  ~Descriptor() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  [[nodiscard]] int get() const { return fd_; }

 private:
  int fd_;
};

QString probeMime(const HolonightFileBrowser::FolderSearchEntry& entry, const std::function<void()>& onRead) {
  // POSIX open is variadic even when O_CREAT is absent.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  const Descriptor descriptor(::open(entry.path.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
  if (descriptor.get() < 0) {
    return {};
  }
  QByteArray bytes(4096, Qt::Uninitialized);
  if (onRead) {
    onRead();
  }
  const auto size = ::read(descriptor.get(), bytes.data(), static_cast<size_t>(bytes.size()));
  if (size < 0) {
    return {};
  }
  bytes.resize(size);
  return QMimeDatabase().mimeTypeForFileNameAndData(entry.name, bytes).name();
}
void classifyMissing(const QList<HolonightFileBrowser::FolderSearchEntry>& records, const std::atomic_bool& cancelled,
                     QHash<QByteArray, QString>& names, const QSet<QByteArray>* matches,
                     const std::function<void()>& onRead) {
  for (const auto& entry : records) {
    if (cancelled.load()) {
      return;
    }
    if (entry.directory || (matches != nullptr && !matches->contains(entry.path)) || names.contains(entry.path)) {
      continue;
    }
    const auto mime = probeMime(entry, onRead);
    if (!mime.isEmpty()) {
      names.insert(entry.path, mime);
    }
  }
}
}  // namespace

SearchCoordinator::SearchCoordinator(HolonightFileBrowser::DirectoryReader& reader, EntryFilter& filter)
    : reader_(reader), filter_(filter) {
  timer_.setSingleShot(true);
  timer_.setTimerType(Qt::PreciseTimer);
  connect(&timer_, &QTimer::timeout, this, &SearchCoordinator::start);
  connect(&watcher_, &QFutureWatcherBase::finished, this, &SearchCoordinator::finished);
}

SearchCoordinator::~SearchCoordinator() { stop(); }

void SearchCoordinator::stop() {
  stopped_ = true;
  timer_.stop();
  pending_ = false;
  if (active_) {
    active_->store(true);
  }
}

void SearchCoordinator::reset() {
  timer_.stop();
  pending_ = false;
  if (active_) {
    active_->store(true);
  }
  query_.clear();
  records_.clear();
  metadata_.clear();
  dirty_ = true;
  scanning_ = false;
  filter_.matches_.clear();
  filter_.mime_names_.clear();
  filter_.searching_ = false;
  filter_.refresh();
}

void SearchCoordinator::queryChanged(const QString& query) {
  query_ = query;
  if (query_.isEmpty()) {
    filter_.searching_ = false;
    filter_.matches_.clear();
    filter_.refresh();
  }
  schedule(query_.isEmpty() ? 0 : 120);
}

void SearchCoordinator::filterChanged() {
  filter_.refresh();
  schedule(0);
}

void SearchCoordinator::directoryChanged() {
  if (reader_.scanning() && !scanning_) {
    // A full refresh can replace content without changing the exposed metadata.
    filter_.mime_names_.clear();
  }
  scanning_ = reader_.scanning();
  dirty_ = true;
  // Directory notifications must not cut short a typing delay.
  if (!timer_.isActive()) {
    schedule(0);
  }
}

void SearchCoordinator::schedule(int delay) {
  if (stopped_) {
    return;
  }
  if (active_) {
    active_->store(true);
  }
  pending_ = false;
  timer_.start(delay);
}

void SearchCoordinator::snapshot() {
  records_.clear();
  records_.reserve(reader_.rowCount());
  QHash<QByteArray, Metadata> next;
  for (int row = 0; row < reader_.rowCount(); ++row) {
    const auto index = reader_.index(row, 0);
    const auto path = index.data(DirectoryRoles::NativePathRole).toByteArray();
    const bool directory = index.data(DirectoryRoles::IsDirRole).toBool();
    records_.append({.path = path, .name = index.data(DirectoryRoles::NameRole).toString(), .directory = directory});
    if (!directory) {
      next.insert(path, {
                            .size = index.data(DirectoryRoles::SizeRole).toLongLong(),
                            .modified = index.data(DirectoryRoles::ModifiedRole).toDateTime(),
                            .mode = index.data(DirectoryRoles::ModeRole).toUInt(),
                        });
    }
  }
  filter_.mime_names_.removeIf([&](const auto& entry) {
    return !next.contains(entry.key()) || next.value(entry.key()) != metadata_.value(entry.key());
  });
  metadata_ = std::move(next);
  dirty_ = false;
}

void SearchCoordinator::start() {
  const bool mimeNeeded = filter_.needsMime();
  if (scanning_) {
    return;
  }
  if (query_.isEmpty() && !mimeNeeded) {
    if (dirty_ && !filter_.mime_names_.isEmpty()) {
      snapshot();
    }
    return;
  }
  if (active_) {
    pending_ = true;
    return;
  }
  if (dirty_) {
    snapshot();
  }
  active_ = std::make_shared<std::atomic_bool>(false);
  watcher_.setFuture(
      QtConcurrent::run([records = records_, query = query_, token = active_, mimeNeeded, cached = filter_.mime_names_,
                         beforeWork = before_work_for_test_, onRead = on_read_for_test_] {
        if (beforeWork) {
          beforeWork();
        }
        Result result{.matches = {}, .mime_names = cached};
        if (!query.isEmpty()) {
          result.matches = HolonightFileBrowser::matchFolder(records, query, *token);
        }
        if (mimeNeeded) {
          classifyMissing(records, *token, result.mime_names, query.isEmpty() ? nullptr : &result.matches, onRead);
        }
        return result;
      }));
}

void SearchCoordinator::finished() {
  const bool current = !active_->load();
  active_.reset();
  if (current) {
    const auto result = watcher_.result();
    filter_.matches_ = result.matches;
    filter_.mime_names_ = result.mime_names;
    filter_.searching_ = !query_.isEmpty();
    filter_.refresh();
  }
  if (pending_) {
    pending_ = false;
    start();
  }
}
}  // namespace Portal
