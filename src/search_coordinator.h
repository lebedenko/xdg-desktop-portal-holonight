#pragma once

#include <QDateTime>
#include <QFutureWatcher>
#include <QTimer>

#include <HolonightFileBrowser/directory_reader.h>
#include <HolonightFileBrowser/search/folder_search.h>
#include <atomic>
#include <functional>
#include <memory>

class PortalTests;

namespace Portal {
class EntryFilter;

class SearchCoordinator final : public QObject {
 public:
  SearchCoordinator(HolonightFileBrowser::DirectoryReader& reader, EntryFilter& filter);
  ~SearchCoordinator() override;
  SearchCoordinator(const SearchCoordinator&) = delete;
  SearchCoordinator& operator=(const SearchCoordinator&) = delete;
  SearchCoordinator(SearchCoordinator&&) = delete;
  SearchCoordinator& operator=(SearchCoordinator&&) = delete;
  void queryChanged(const QString& query);
  void filterChanged();
  void directoryChanged();
  void reset();
  void stop();

 private:
  friend class ::PortalTests;
  struct Metadata {
    qint64 size = 0;
    QDateTime modified;
    uint mode = 0;
    bool operator==(const Metadata&) const = default;
  };
  struct Result {
    QSet<QByteArray> matches;
    QHash<QByteArray, QString> mime_names;
  };
  void schedule(int delay);
  void snapshot();
  void start();
  void finished();

  HolonightFileBrowser::DirectoryReader& reader_;
  EntryFilter& filter_;
  QTimer timer_;
  QFutureWatcher<Result> watcher_;
  std::shared_ptr<std::atomic_bool> active_;
  QString query_;
  QList<HolonightFileBrowser::FolderSearchEntry> records_;
  QHash<QByteArray, Metadata> metadata_;
  bool dirty_ = true;
  bool scanning_ = false;
  bool pending_ = false;
  bool stopped_ = false;
  std::function<void()> before_work_for_test_;
  std::function<void()> on_read_for_test_;
};
}  // namespace Portal
