#pragma once
#include "choice_model.h"
#include "filesystem.h"
#include "search_coordinator.h"
#include "validation_coordinator.h"

#include <QSet>
#include <QSortFilterProxyModel>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include <HolonightFileBrowser/breadcrumb_adapter.h>
#include <HolonightFileBrowser/directory_proxy_model.h>
#include <HolonightFileBrowser/directory_reader.h>
#include <HolonightFileBrowser/preview/preview_service.h>
#include <HolonightFileBrowser/selection_session.h>
#include <holonight/navigation.h>

namespace Portal {
class EntryFilter : public QSortFilterProxyModel {
 public:
  static constexpr int SelectedRole = Qt::UserRole + 100;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override {
    if (role == SelectedRole) {
      return selected_.contains(QSortFilterProxyModel::data(index, DirectoryRoles::NativePathRole).toByteArray());
    }
    return QSortFilterProxyModel::data(index, role);
  }
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override {
    auto roles = QSortFilterProxyModel::roleNames();
    roles.insert(SelectedRole, "committedSelection");
    return roles;
  }
  bool updateSelection(const QList<QByteArray>& paths);
  void prepare(const Filter& filter);
  [[nodiscard]] bool needsMime() const { return !mime_types_.isEmpty() || !mime_prefixes_.isEmpty(); }

 private:
  friend class SearchCoordinator;
  friend class ::PortalTests;
  bool searching_ = false;
  QSet<QByteArray> matches_;
  QHash<QByteArray, QString> mime_names_;
  void refresh() {
    beginFilterChange();
    endFilterChange(Direction::Rows);
  }

  QList<QByteArray> globs_;
  QStringList mime_types_;
  QStringList mime_prefixes_;
  bool unrestricted_ = true;
  QList<QByteArray> previous_;
  QSet<QByteArray> selected_;

 protected:
  [[nodiscard]] bool filterAcceptsRow(int row, const QModelIndex& parent) const override;
};
class Controller : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Created per portal request")
  Q_PROPERTY(PreviewService* preview READ preview CONSTANT)
  Q_PROPERTY(QStringList breadcrumbLabels READ breadcrumbLabels NOTIFY locationChanged)
  Q_PROPERTY(QAbstractItemModel* entries READ entries CONSTANT)
  Q_PROPERTY(QString query READ query NOTIFY queryChanged)
  Q_PROPERTY(QString location READ location NOTIFY locationChanged)
  Q_PROPERTY(QString filename READ filename WRITE setFilename NOTIFY filenameChanged)
  Q_PROPERTY(QString explanation READ explanation NOTIFY explanationChanged)
  Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
  Q_PROPERTY(bool overwritePending READ overwritePending NOTIFY overwritePendingChanged)
  Q_PROPERTY(bool canGoBack READ canGoBack NOTIFY locationChanged)
  Q_PROPERTY(bool canGoForward READ canGoForward NOTIFY locationChanged)
  Q_PROPERTY(bool multiple READ multiple CONSTANT)
  Q_PROPERTY(bool directoryMode READ directoryMode CONSTANT)
  Q_PROPERTY(bool save READ save CONSTANT)
  Q_PROPERTY(bool saveMany READ saveMany CONSTANT)
  Q_PROPERTY(bool hiddenVisible READ hiddenVisible WRITE setHiddenVisible NOTIFY hiddenVisibleChanged)
  Q_PROPERTY(QString title READ title CONSTANT)
  Q_PROPERTY(QString acceptLabel READ acceptLabel CONSTANT)
  Q_PROPERTY(int cursor READ cursor WRITE setCursor NOTIFY cursorChanged)
  Q_PROPERTY(HolonightFileBrowser::SelectionSession* selection READ selection CONSTANT)
  Q_PROPERTY(QVariantList places READ places CONSTANT)
  Q_PROPERTY(QStringList filterNames READ filterNames CONSTANT)
  Q_PROPERTY(int filterIndex READ filterIndex WRITE setFilterIndex NOTIFY filterIndexChanged)
  Q_PROPERTY(QAbstractItemModel* choices READ choices CONSTANT)
  Q_PROPERTY(bool hasChoices READ hasChoices CONSTANT)
 public:
  explicit Controller(Options options, QObject* parent = nullptr);
  Controller(Options options, HolonightFileBrowser::ImageRuntimeOptions runtime, QObject* parent = nullptr);
  ~Controller() override;
  Controller(const Controller&) = delete;
  Controller& operator=(const Controller&) = delete;
  Controller(Controller&&) = delete;
  Controller& operator=(Controller&&) = delete;
  PreviewService* preview() { return preview_; }
  [[nodiscard]] QStringList breadcrumbLabels() const { return breadcrumbs_.labels(); }
  Q_INVOKABLE void activateBreadcrumb(int index);
  QAbstractItemModel* entries() { return &filter_; }
  [[nodiscard]] QString query() const { return query_; }
  [[nodiscard]] QString location() const { return QString::fromUtf8(folder_); }
  [[nodiscard]] QString filename() const { return QString::fromUtf8(filename_); }
  [[nodiscard]] QString explanation() const {
    if (!validation_error_.isEmpty()) {
      return validation_error_;
    }
    return directory_error_.isEmpty() ? initial_notice_ : directory_error_;
  }
  [[nodiscard]] bool busy() const { return validation_.busy() || initializing_ || reader_->scanning(); }
  [[nodiscard]] bool overwritePending() const { return validation_.overwritePending(); }
  [[nodiscard]] bool canGoBack() const { return history_index_ > 0; }
  [[nodiscard]] bool canGoForward() const { return history_index_ + 1 < history_.size(); }
  Q_INVOKABLE void goBack();
  Q_INVOKABLE void goForward();
  [[nodiscard]] bool multiple() const { return options_.multiple; }
  [[nodiscard]] bool directoryMode() const { return options_.directory; }
  [[nodiscard]] bool saveMany() const { return options_.operation == Operation::SaveMany; }
  [[nodiscard]] bool save() const { return options_.operation == Operation::Save; }
  [[nodiscard]] bool hiddenVisible() const { return sorted_.hiddenVisible(); }
  [[nodiscard]] QString title() const { return options_.title; }
  [[nodiscard]] QString acceptLabel() const { return options_.accept_label; }
  [[nodiscard]] int cursor() const { return cursor_.index(); }
  [[nodiscard]] QVariantList places() const { return places_; }
  [[nodiscard]] QStringList filterNames() const;
  [[nodiscard]] int filterIndex() const { return filter_index_; }
  QAbstractItemModel* choices() { return &choices_; }
  [[nodiscard]] bool hasChoices() const { return choices_.rowCount() > 0; }
  void setFilename(const QString& value);
  void setCursor(int value);
  void setFilterIndex(int value);
  void setHiddenVisible(bool visible);
  Q_INVOKABLE [[nodiscard]] bool cursorIsDirectory() {
    flushReconciliation();
    return filter_.index(cursor(), 0).data(DirectoryRoles::IsDirRole).toBool();
  }
  Q_INVOKABLE void setChoice(int index, const QString& identifier);
  Q_INVOKABLE void navigate(const QString& path);
  void navigateNative(const QByteArray& path);
  Q_INVOKABLE void parentFolder();
  Q_INVOKABLE void move(int delta);
  Q_INVOKABLE void select(int row);
  Q_INVOKABLE void pointerSelect(int row, int modifiers = 0);
  Q_INVOKABLE bool selectionKey(int key, int modifiers, bool repeat);
  HolonightFileBrowser::SelectionSession* selection() { return &selection_; }
  Q_INVOKABLE void activate(int row);
  Q_INVOKABLE void toggle(int row);
  Q_INVOKABLE void search(const QString& query);
  Q_INVOKABLE void accept();
  Q_INVOKABLE void confirmOverwrite(bool confirm);
  Q_INVOKABLE void cancel();
  void stop();
 signals:
  void busyChanged();
  void explanationChanged();
  void overwritePendingChanged();
  void filterIndexChanged();
  void queryChanged();
  void locationChanged();
  void filenameChanged();
  void cursorChanged();
  void hiddenVisibleChanged();
  void completed(uint response, const QVariantMap& results);

 private:
  [[nodiscard]] QByteArray rowPath(int row) const;
  [[nodiscard]] bool selectable(int row) const;
  void navigateTo(const QByteArray& path, bool recordHistory);
  void syncPreview();
  void initializeLocation();
  friend class ::PortalTests;
  void startValidation();
  void finish(const QList<QByteArray>& paths);
  void invalidateValidation();
  void checkImplicitTarget();
  QByteArray implicit_target_;
  PreviewService* preview_;
  HolonightFileBrowser::BreadcrumbAdapter breadcrumbs_;
  Options options_;
  ChoiceModel choices_;
  void notifyState();
  bool reported_busy_ = true;
  bool reported_overwrite_ = false;
  QString reported_explanation_;
  HolonightFileBrowser::DirectoryReader* reader_;
  DirectoryProxyModel sorted_;
  EntryFilter filter_;
  SearchCoordinator search_;
  QList<QByteArray> history_;
  int history_index_ = -1;
  QByteArray folder_;
  QByteArray filename_;
  HolonightFileBrowser::SelectionSession selection_;
  QVariantList places_;
  QString initial_notice_;
  QString directory_error_;
  QString validation_error_;
  QString query_;
  Holonight::NavigationCursor cursor_;
  void scheduleReconciliation();
  void flushReconciliation();
  void reconcileRows();
  QTimer reconciliation_;
  bool directory_dirty_ = false;
  int filter_index_ = -1;
  ValidationCoordinator validation_;
  quint64 navigation_generation_ = 0;
  quint64 filename_generation_ = 0;
  bool initializing_ = true;
  bool stopped_ = false;
  bool reader_retired_ = false;
  bool preview_retired_ = false;
  bool navigating_ = false;
  quint64 preview_revision_ = 0;
};
}  // namespace Portal
