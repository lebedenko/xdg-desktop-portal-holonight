#include "controller.h"

#include <QDir>
#include <QFutureWatcher>
#include <QMimeDatabase>
#include <QStandardPaths>
#include <QtConcurrent>

#include <HolonightFileBrowser/places/place_list.h>
#include <algorithm>
#include <fnmatch.h>

namespace Portal {
namespace {
QString validationMessage(ValidationError error) {
  switch (error) {
    case ValidationError::Unavailable:
      return "A selected entry is unavailable or has changed type.";
    case ValidationError::InvalidName:
      return "Enter a valid filename.";
    case ValidationError::InspectionFailed:
      return "Cannot inspect the destination.";
    case ValidationError::NotWritable:
      return "The existing destination is not a writable file.";
    case ValidationError::MissingNames:
      return "No filenames were supplied.";
    case ValidationError::InvalidComponent:
      return "A filename is empty or contains an invalid path component.";
    case ValidationError::NotAbsolute:
      return "Select an absolute local path.";
    case ValidationError::InvalidFolder:
      return "The destination folder is unavailable or not writable.";
    case ValidationError::SelectFolder:
      return "Select a folder.";
    case ValidationError::SelectFile:
      return "Select a file.";
    case ValidationError::Cancelled:
      return {};
  }
  std::unreachable();
}
}  // namespace

bool EntryFilter::updateSelection(const QList<QByteArray>& paths) {
  // SelectionSession also reports cursor and mode changes. Keep an implicitly shared snapshot.
  if (previous_ == paths) {
    return false;
  }
  previous_ = paths;
  QSet<QByteArray> next(paths.cbegin(), paths.cend());
  if (selected_ != next) {
    selected_.swap(next);
    if (rowCount() > 0) {
      emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {SelectedRole});
    }
  }
  return true;
}

void EntryFilter::prepare(const Filter& filter) {
  globs_.clear();
  mime_types_.clear();
  mime_prefixes_.clear();
  unrestricted_ = filter.patterns.isEmpty();
  for (const auto& pattern : filter.patterns) {
    if (pattern.kind == 0) {
      globs_.append(pattern.value.toUtf8());
    } else if (pattern.kind == 1) {
      if (pattern.value.endsWith("/*")) {
        mime_prefixes_.append(pattern.value.chopped(1));
      } else {
        mime_types_.append(pattern.value);
      }
    }
  }
}

bool EntryFilter::filterAcceptsRow(int row, const QModelIndex& parent) const {
  if (!searching_ && unrestricted_) {
    return true;
  }
  const auto index = sourceModel()->index(row, 0, parent);
  const auto native = index.data(DirectoryRoles::NativePathRole).toByteArray();
  if (searching_ && !matches_.contains(native)) {
    return false;
  }
  if (unrestricted_ || index.data(DirectoryRoles::IsDirRole).toBool()) {
    return true;
  }
  if (!globs_.isEmpty()) {
    const auto basename = native.mid(native.lastIndexOf('/') + 1);
    if (std::ranges::any_of(globs_, [&](const QByteArray& glob) {
          return ::fnmatch(glob.constData(), basename.constData(), 0) == 0;
        })) {
      return true;
    }
  }
  if (!needsMime()) {
    return false;
  }
  const auto cached = mime_names_.constFind(native);
  const auto mime = cached == mime_names_.cend()
                        ? QMimeDatabase().mimeTypeForFile(index.data(DirectoryRoles::NameRole).toString(),
                                                          QMimeDatabase::MatchExtension)
                        : QMimeDatabase().mimeTypeForName(*cached);
  return std::ranges::any_of(mime_prefixes_, [&](const QString& prefix) { return mime.name().startsWith(prefix); }) ||
         std::ranges::any_of(mime_types_, [&](const QString& type) { return mime.inherits(type); });
}

Controller::Controller(Options options, QObject* parent)
    : Controller(std::move(options), HolonightFileBrowser::defaultImageRuntimeOptions(), parent) {}
Controller::Controller(Options options, HolonightFileBrowser::ImageRuntimeOptions runtime, QObject* parent)
    : QObject(parent),
      preview_(new PreviewService(std::move(runtime))),
      options_(std::move(options)),
      choices_(std::move(options_.choices)),
      reader_(new HolonightFileBrowser::DirectoryReader),
      search_(*reader_, filter_) {
  connect(preview_, &PreviewService::shutdownFinished, this, [this] { preview_retired_ = true; });
  sorted_.setSourceModel(reader_);
  filter_.setSourceModel(&sorted_);
  connect(&sorted_, &DirectoryProxyModel::hiddenVisibleChanged, this, &Controller::hiddenVisibleChanged);
  const auto standard = PlaceList::standardPlaces(
      QDir::homePath(), QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) + "/user-dirs.dirs");
  reader_->setPlaceIcons(PlaceList::iconMap(standard));
  connect(reader_, &HolonightFileBrowser::DirectoryReader::shutdownFinished, this, [this] { reader_retired_ = true; });
  for (const auto& item : standard) {
    places_.append(QVariantMap{{"name", item.name}, {"path", item.path}, {"iconName", item.icon_name}});
  }
  connect(reader_, &HolonightFileBrowser::DirectoryReader::changed, this, [this] {
    if (stopped_) {
      return;
    }
    if (!reader_->scanning()) {
      directory_error_ = reader_->directoryError();
    }
    search_.directoryChanged();
    ++preview_revision_;
    directory_dirty_ = true;
    scheduleReconciliation();
    notifyState();
  });
  const auto directoryChanged = [this] {
    directory_dirty_ = true;
    scheduleReconciliation();
    search_.directoryChanged();
  };
  connect(reader_, &QAbstractItemModel::rowsInserted, this, directoryChanged);
  connect(reader_, &QAbstractItemModel::rowsRemoved, this, directoryChanged);
  connect(reader_, &QAbstractItemModel::modelReset, this, directoryChanged);
  connect(reader_, &QAbstractItemModel::dataChanged, this, directoryChanged);
  // Let the view finish structural notifications before cursor changes can create delegates.
  reconciliation_.setSingleShot(true);
  connect(&reconciliation_, &QTimer::timeout, this, &Controller::reconcileRows);
  connect(&filter_, &QAbstractItemModel::modelReset, this, &Controller::scheduleReconciliation);
  connect(&filter_, &QAbstractItemModel::rowsRemoved, this, &Controller::scheduleReconciliation);
  connect(&filter_, &QAbstractItemModel::rowsInserted, this, &Controller::scheduleReconciliation);
  connect(&filter_, &QAbstractItemModel::layoutChanged, this, &Controller::scheduleReconciliation);
  connect(&filter_, &QAbstractItemModel::dataChanged, this,
          [this](const QModelIndex&, const QModelIndex&, const QList<int>& roles) {
            if (roles.size() == 1 && roles.first() == EntryFilter::SelectedRole) {
              return;
            }
            ++preview_revision_;
            scheduleReconciliation();
          });
  if (!options_.filters.isEmpty()) {
    int index = static_cast<int>(options_.filters.indexOf(options_.current_filter));
    setFilterIndex(index < 0 ? 0 : index);
  } else if (!options_.current_filter.name.isEmpty()) {
    options_.filters.append(options_.current_filter);
    setFilterIndex(0);
  }
  connect(&selection_, &HolonightFileBrowser::SelectionSession::changed, this, [this] {
    if (filter_.updateSelection(selection_.selected()) && !navigating_ && !save()) {
      invalidateValidation();
      notifyState();
    }
  });
  connect(&validation_, &ValidationCoordinator::aboutToFinish, this, [this] {
    if (!implicit_target_.isEmpty()) {
      flushReconciliation();
      checkImplicitTarget();
    }
  });
  connect(&validation_, &ValidationCoordinator::changed, this, &Controller::notifyState);
  connect(&validation_, &ValidationCoordinator::accepted, this, &Controller::finish);
  connect(&validation_, &ValidationCoordinator::failed, this,
          [this](ValidationError error) { validation_error_ = validationMessage(error); });
  initializeLocation();
}
// Qt parents own watchers, including when the controller is cancelled before completion.
// NOLINTBEGIN(clang-analyzer-cplusplus.NewDeleteLeaks)
void Controller::initializeLocation() {
  auto* watcher = new QFutureWatcher<QPair<QByteArray, QByteArray>>(this);
  connect(watcher, &QFutureWatcherBase::finished, this,
          [this, watcher, navigation = navigation_generation_, filename = filename_generation_] {
            const auto result = watcher->result();
            watcher->deleteLater();
            if (stopped_) {
              return;
            }
            initializing_ = false;
            if (navigation != navigation_generation_) {
              notifyState();
              return;
            }
            if (filename == filename_generation_ && filename_ != result.second) {
              filename_ = result.second;
              emit filenameChanged();
            }
            if (result.first.isEmpty()) {
              navigateNative(QFile::encodeName(QDir::homePath()));
              initial_notice_ = "The suggested location is unavailable; showing Home.";
              notifyState();
            } else {
              navigateNative(result.first);
            }
          });
  watcher->setFuture(QtConcurrent::run([options = options_] {
    auto folder = unterminate(options.folder);
    auto name = options.name.toUtf8();
    const auto file = unterminate(options.file);
    if (options.operation == Operation::Save && !file.isEmpty()) {
      if (!absolutePath(file)) {
        return qMakePair(QByteArray{}, name);
      }
      folder = parentPath(file);
      name = file.mid(file.lastIndexOf('/') + 1);
    }
    if (folder.isEmpty()) {
      folder = QFile::encodeName(QDir::homePath());
    }
    return qMakePair(directoryExists(folder) ? folder : QByteArray{}, name);
  }));
}
// NOLINTEND(clang-analyzer-cplusplus.NewDeleteLeaks)
Controller::~Controller() {
  stop();
  if (preview_retired_) {
    preview_->deleteLater();
  } else {
    connect(preview_, &PreviewService::shutdownFinished, preview_, &QObject::deleteLater);
  }
  filter_.setSourceModel(nullptr);
  sorted_.setSourceModel(nullptr);
  // The provider must survive its possibly blocked worker. UI ownership ends now.
  if (reader_retired_) {
    reader_->deleteLater();
  } else {
    connect(reader_, &HolonightFileBrowser::DirectoryReader::shutdownFinished, reader_, &QObject::deleteLater);
  }
}
void Controller::stop() {
  if (stopped_) {
    return;
  }
  stopped_ = true;
  reconciliation_.stop();
  search_.stop();
  invalidateValidation();
  preview_->clear();
  preview_->shutdown();
  reader_->shutdown();
}
void Controller::checkImplicitTarget() {
  if (!implicit_target_.isEmpty() && (!selectable(cursor()) || rowPath(cursor()) != implicit_target_)) {
    invalidateValidation();
    notifyState();
  }
}
void Controller::invalidateValidation() {
  implicit_target_.clear();
  validation_error_.clear();
  validation_.invalidate();
}
QStringList Controller::filterNames() const {
  QStringList names;
  for (const auto& filter : options_.filters) {
    names.append(filter.name);
  }
  return names;
}
void Controller::setChoice(int index, const QString& identifier) { choices_.select(index, identifier); }
void Controller::notifyState() {
  const auto message = explanation();
  if (reported_explanation_ != message) {
    reported_explanation_ = message;
    emit explanationChanged();
  }
  if (reported_busy_ != busy()) {
    reported_busy_ = busy();
    emit busyChanged();
  }
  if (reported_overwrite_ != overwritePending()) {
    reported_overwrite_ = overwritePending();
    emit overwritePendingChanged();
  }
}
void Controller::setFilename(const QString& value) {
  // Preserve initial non-UTF-8 bytes when an unchanged display value is committed.
  if (value == filename()) {
    return;
  }
  invalidateValidation();
  ++filename_generation_;
  filename_ = value.toUtf8();
  emit filenameChanged();
  notifyState();
}
void Controller::scheduleReconciliation() {
  if (!stopped_ && !reconciliation_.isActive()) {
    reconciliation_.start(0);
  }
}
void Controller::flushReconciliation() {
  if (reconciliation_.isActive()) {
    reconciliation_.stop();
    reconcileRows();
  }
}
void Controller::reconcileRows() {
  QList<QByteArray> ids;
  QList<QByteArray> ineligible;
  ids.reserve(filter_.rowCount());
  for (int row = 0; row < filter_.rowCount(); ++row) {
    ids.append(rowPath(row));
    if (!selectable(row)) {
      ineligible.append(ids.back());
    }
  }
  selection_.setVisibleEntries(ids, ineligible);
  if (directory_dirty_ && !reader_->scanning() && reader_->directoryError().isEmpty() && !navigating_) {
    directory_dirty_ = false;
    QList<QByteArray> available;
    available.reserve(reader_->rowCount());
    for (int row = 0; row < reader_->rowCount(); ++row) {
      available.append(reader_->index(row, 0).data(DirectoryRoles::NativePathRole).toByteArray());
    }
    selection_.reconcile(available, true);
  }
  cursor_.reconcile(std::move(ids));
  selection_.restoreCursor(rowPath(cursor()));
  checkImplicitTarget();
  syncPreview();
  emit cursorChanged();
}
void Controller::setCursor(int value) {
  flushReconciliation();
  cursor_.setIndex(value);
  selection_.restoreCursor(rowPath(cursor()));
  checkImplicitTarget();
  syncPreview();
  emit cursorChanged();
}
void Controller::setFilterIndex(int value) {
  if (value == filter_index_ || value < 0 || value >= options_.filters.size()) {
    return;
  }
  filter_index_ = value;
  filter_.prepare(options_.filters[value]);
  search_.filterChanged();
  emit filterIndexChanged();
}
void Controller::setHiddenVisible(bool visible) { sorted_.setHiddenVisible(visible); }
void Controller::navigate(const QString& path) {
  navigateNative(path == location() ? folder_ : QFile::encodeName(path));
}
void Controller::goBack() {
  if (!stopped_ && canGoBack()) {
    --history_index_;
    navigateTo(history_.at(history_index_), false);
  }
}
void Controller::goForward() {
  if (!stopped_ && canGoForward()) {
    ++history_index_;
    navigateTo(history_.at(history_index_), false);
  }
}
void Controller::navigateNative(const QByteArray& path) { navigateTo(path, true); }
void Controller::navigateTo(const QByteArray& path, bool recordHistory) {
  if (stopped_) {
    return;
  }
  initial_notice_.clear();
  directory_error_.clear();
  invalidateValidation();
  if (!absolutePath(path)) {
    directory_error_ = "Enter an absolute local path.";
    notifyState();
    return;
  }
  if (recordHistory && (history_index_ < 0 || history_.at(history_index_) != path)) {
    history_.resize(history_index_ + 1);
    history_.append(path);
    history_index_ = static_cast<int>(history_.size()) - 1;
  }
  navigating_ = true;
  reconciliation_.stop();
  directory_dirty_ = false;
  preview_->clear();
  initializing_ = false;
  folder_ = path;
  breadcrumbs_.setPath(folder_);
  ++navigation_generation_;
  selection_.clear();
  cursor_.clear();
  const bool hadQuery = !query_.isEmpty();
  query_.clear();
  search_.reset();
  reader_->loadNative(folder_);
  navigating_ = false;
  emit locationChanged();
  if (hadQuery) {
    emit queryChanged();
  }
  emit cursorChanged();
  notifyState();
}
void Controller::activateBreadcrumb(int index) {
  const auto path = breadcrumbs_.nativePathAt(index);
  if (!path.isEmpty()) {
    navigateNative(path);
  }
}
void Controller::syncPreview() {
  if (stopped_ || navigating_) {
    return;
  }
  const auto index = filter_.index(cursor(), 0);
  if (!index.isValid()) {
    preview_->clear();
    return;
  }
  const auto path = index.data(DirectoryRoles::NativePathRole).toByteArray();
  preview_->setTarget(
      QString::fromUtf8(path), index.data(DirectoryRoles::IsDirRole).toBool(),
      index.data(DirectoryRoles::SizeRole).toLongLong(), index.data(DirectoryRoles::ModifiedRole).toDateTime(),
      index.data(DirectoryRoles::ModeRole).toUInt(), index.data(DirectoryRoles::StatFailedRole).toBool(),
      index.data(DirectoryRoles::StatErrorRole).toString(), index.data(DirectoryRoles::IconNameRole).toString(),
      preview_revision_, index.data(DirectoryRoles::NameRole).toString(), path);
}
void Controller::parentFolder() { navigateNative(parentPath(folder_)); }
void Controller::move(int delta) {
  flushReconciliation();
  select(std::clamp(cursor() + delta, 0, std::max(0, filter_.rowCount() - 1)));
}
QByteArray Controller::rowPath(int row) const {
  return filter_.index(row, 0).data(DirectoryRoles::NativePathRole).toByteArray();
}
bool Controller::selectable(int row) const {
  auto index = filter_.index(row, 0);
  return index.isValid() && !index.data(DirectoryRoles::StatFailedRole).toBool() &&
         (options_.directory == index.data(DirectoryRoles::IsDirRole).toBool());
}
void Controller::select(int row) {
  flushReconciliation();
  if (row < 0 || row >= filter_.rowCount()) {
    return;
  }
  setCursor(row);
  if (!multiple() && !save()) {
    if (selectable(row)) {
      selection_.pointer(row);
    } else {
      selection_.clear();
    }
  } else {
    selection_.move(row);
  }
}
void Controller::pointerSelect(int row, int modifiers) {
  flushReconciliation();
  if (row < 0 || row >= filter_.rowCount()) {
    return;
  }
  setCursor(row);
  if (!selectable(row)) {
    if ((modifiers & (Qt::ControlModifier | Qt::ShiftModifier)) == 0) {
      selection_.clear();
    }
    return;
  }
  selection_.pointer(row, multiple() && ((modifiers & Qt::ControlModifier) != 0),
                     multiple() && ((modifiers & Qt::ShiftModifier) != 0));
}
bool Controller::selectionKey(int key, int modifiers, bool repeat) {
  flushReconciliation();
  if (key == Qt::Key_Escape &&
      (selection_.selectedCount() > 0 || selection_.mode() != HolonightFileBrowser::SelectionSession::Mode::Normal)) {
    selection_.clear();
    return true;
  }
  if (!multiple()) {
    return false;
  }
  if (key == Qt::Key_V && modifiers == Qt::ControlModifier) {
    selection_.beginMark(cursor());
    return true;
  }
  if (modifiers != Qt::NoModifier) {
    return false;
  }
  if (key == Qt::Key_V) {
    selection_.beginRange(cursor());
    return true;
  }
  if (key == Qt::Key_O && selection_.mode() == HolonightFileBrowser::SelectionSession::Mode::Visual) {
    selection_.swapEnds();
    setCursor(selection_.cursorRow());
    return true;
  }
  if (key == Qt::Key_Space && selection_.mode() == HolonightFileBrowser::SelectionSession::Mode::Mark) {
    if (!repeat) {
      selection_.toggle(cursor());
    }
    return true;
  }
  return false;
}
void Controller::activate(int row) {
  flushReconciliation();
  if (row < 0 || row >= filter_.rowCount()) {
    return;
  }
  if (filter_.index(row, 0).data(DirectoryRoles::IsDirRole).toBool()) {
    navigateNative(rowPath(row));
  } else if (save()) {
    const auto path = rowPath(row);
    const auto name = path.mid(path.lastIndexOf('/') + 1);
    if (filename_ == name) {
      return;
    }
    ++filename_generation_;
    filename_ = name;
    emit filenameChanged();
    invalidateValidation();
    notifyState();
  } else if (!multiple() && selectable(row)) {
    select(row);
    accept();
  }
}
void Controller::toggle(int row) {
  flushReconciliation();
  if (!selectable(row)) {
    return;
  }
  if (multiple()) {
    selection_.toggle(row);
  } else if (selection_.isRowSelected(row)) {
    selection_.clear();
  } else {
    selection_.pointer(row);
  }
}
void Controller::search(const QString& query) {
  if (query_ == query) {
    return;
  }
  query_ = query;
  emit queryChanged();
  search_.queryChanged(query);
}
void Controller::accept() {
  flushReconciliation();
  if (!busy() && options_.operation == Operation::Open && !options_.directory && selection_.selected().isEmpty() &&
      cursorIsDirectory()) {
    activate(cursor());
    return;
  }
  startValidation();
}
void Controller::startValidation() {
  if (stopped_ || busy() || overwritePending()) {
    return;
  }
  QList<QByteArray> paths;
  if (save()) {
    if (!validName(filename_)) {
      validation_error_ = "Enter a filename without path separators.";
      notifyState();
      return;
    }
    paths.append(joinPath(folder_, filename_));
  } else if (options_.operation == Operation::SaveMany) {
    paths.append(selection_.selected().isEmpty() ? folder_ : selection_.selected().front());
  } else if (!selection_.selected().isEmpty()) {
    paths = selection_.selected();
  } else if (options_.directory) {
    paths.append(folder_);
  } else if (!multiple() && selectable(cursor())) {
    implicit_target_ = rowPath(cursor());
    paths.append(implicit_target_);
  }
  validation_error_.clear();
  validation_.start(options_.operation, options_.directory, paths, options_.files);
}
void Controller::confirmOverwrite(bool confirm) {
  if (!stopped_) {
    validation_.confirmOverwrite(confirm);
  }
}
void Controller::finish(const QList<QByteArray>& paths) {
  QStringList uris;
  for (const auto& path : paths) {
    uris.append(localUri(path));
  }
  QVariantMap results{{"uris", uris}};
  const auto choices = choices_.results();
  if (!choices.isEmpty()) {
    results.insert("choices", QVariant::fromValue(choices));
  }
  if (filter_index_ >= 0) {
    results.insert("current_filter", QVariant::fromValue(options_.filters[filter_index_]));
  }
  stop();
  emit completed(0, results);
}
void Controller::cancel() {
  if (!stopped_) {
    stop();
    emit completed(1, {});
  }
}
}  // namespace Portal
