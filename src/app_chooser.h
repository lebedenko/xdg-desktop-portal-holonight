#pragma once
#include "application_list_model.h"

#include <QTimer>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <HolonightFileBrowser/preview/preview_service.h>
#include <atomic>
#include <functional>
#include <optional>

namespace Portal {
class AppChooser : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Created per portal request")
  Q_PROPERTY(QAbstractItemModel* applications READ applications CONSTANT)
  Q_PROPERTY(int visibleCount READ visibleCount NOTIFY rowsChanged)
  Q_PROPERTY(int selectedRow READ selectedRow NOTIFY selectionChanged)
  Q_PROPERTY(QString selected READ selected NOTIFY selectionChanged)
  Q_PROPERTY(bool canOpen READ canOpen NOTIFY selectionChanged)
  Q_PROPERTY(bool canPersist READ canPersist NOTIFY selectionChanged)
  Q_PROPERTY(QString error READ error NOTIFY selectionChanged)
  Q_PROPERTY(QVariantMap details READ details NOTIFY detailsChanged)
  Q_PROPERTY(PreviewService* preview READ preview CONSTANT)
 public:
  AppChooser(const QStringList& choices, const QVariantMap& options, HolonightFileBrowser::ImageRuntimeOptions runtime,
             std::function<void()> beforeDiscovery = {});
  ~AppChooser() override;
  AppChooser(const AppChooser&) = delete;
  AppChooser& operator=(const AppChooser&) = delete;
  AppChooser(AppChooser&&) = delete;
  AppChooser& operator=(AppChooser&&) = delete;
  void update(const QStringList& choices);
  void stop();
  QAbstractItemModel* applications() { return &applications_; }
  [[nodiscard]] int visibleCount() const { return applications_.rowCount(); }
  [[nodiscard]] int selectedRow() const { return applications_.rowFor(selected_); }
  Q_INVOKABLE void selectRow(int row);
  [[nodiscard]] QString selected() const { return selected_; }
  [[nodiscard]] bool canOpen() const;
  [[nodiscard]] bool canPersist() const;
  [[nodiscard]] QString error() const { return error_; }
  [[nodiscard]] QVariantMap details() const { return details_; }
  [[nodiscard]] PreviewService* preview() const { return preview_; }
  Q_INVOKABLE void filter(const QString& query, int group);
  Q_INVOKABLE void select(const QString& appId);
  Q_INVOKABLE void open(bool persist);
  Q_INVOKABLE void cancel();
  void finish(quint64 generation, const QString& token);
 signals:
  void rowsChanged();
  void selectionChanged();
  void detailsChanged();
  void activationRequested(quint64 generation);
  void completed(uint response, const QVariantMap& results);

 private:
  void resolve(const QStringList& choices);
  std::function<void()> before_discovery_;
  std::shared_ptr<std::atomic_bool> discovery_cancel_;
  quint64 discovery_generation_ = 0;
  bool initial_selection_pending_ = true;
  std::optional<QStringList> replacement_;
  std::optional<QString> deferred_token_;
  void loadFile(const QString& uri);
  void refresh();
  PreviewService* preview_;
  QVariantMap details_;
  ApplicationListModel applications_;
  QString selected_;
  QString error_;
  QString last_choice_;
  QString content_type_;
  enum class State : std::uint8_t { Idle, Activating, Stopped };
  State state_ = State::Idle;
  struct Attempt {
    QString id;
    bool persist = false;
    quint64 generation = 0;
  };
  Attempt pending_;
  quint64 generation_ = 0;
  QTimer deadline_;
  void discardAttempt();
};
}  // namespace Portal
