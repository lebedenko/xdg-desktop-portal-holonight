#pragma once
#include <QSet>
#include <QTimer>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <HolonightFileBrowser/preview/preview_service.h>

namespace Portal {
class AppChooser : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Created per portal request")
  Q_PROPERTY(QVariantList rows READ rows NOTIFY rowsChanged)
  Q_PROPERTY(QString selected READ selected NOTIFY selectionChanged)
  Q_PROPERTY(bool canOpen READ canOpen NOTIFY selectionChanged)
  Q_PROPERTY(bool canPersist READ canPersist NOTIFY selectionChanged)
  Q_PROPERTY(QString error READ error NOTIFY selectionChanged)
  Q_PROPERTY(QVariantMap details READ details NOTIFY detailsChanged)
  Q_PROPERTY(PreviewService* preview READ preview CONSTANT)
 public:
  AppChooser(const QStringList& choices, const QVariantMap& options, HolonightFileBrowser::ImageRuntimeOptions runtime);
  ~AppChooser() override;
  AppChooser(const AppChooser&) = delete;
  AppChooser& operator=(const AppChooser&) = delete;
  AppChooser(AppChooser&&) = delete;
  AppChooser& operator=(AppChooser&&) = delete;
  void update(const QStringList& choices);
  void stop();
  [[nodiscard]] QVariantList rows() const { return rows_; }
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
  QString defaultHandler(QSet<QString>& recommended);
  void resolve(const QStringList& choices, bool initial);
  void loadFile(const QString& uri);
  void refresh();
  PreviewService* preview_;
  QVariantMap details_;
  QVariantList applications_;
  QVariantList rows_;
  QString selected_;
  QString query_;
  QString error_;
  QString last_choice_;
  QString content_type_;
  int group_ = 0;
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
