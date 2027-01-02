#pragma once
#include "app_chooser.h"
#include "controller.h"
#include "settings.h"

#include <memory>
#ifdef HOLONIGHT_PORTAL_ACCESS
#include "access.h"
#endif
#ifdef HOLONIGHT_PORTAL_SCREENSHOT
#include "screenshot.h"
#endif

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QDBusVirtualObject>

#include <holonight/appearance_reader.h>

namespace Portal {
inline constexpr auto BusName = "org.freedesktop.impl.portal.desktop.holonight";
inline constexpr auto DesktopPath = "/org/freedesktop/portal/desktop";
class Presenter : public QObject {
  Q_OBJECT
 public:
  using QObject::QObject;
  virtual bool show(Controller* controller, const Options& options) = 0;
  virtual void close(Controller* controller) = 0;
  virtual bool show(AppChooser* /*chooser*/, const Options& /*options*/) { return false; }
  virtual void close(AppChooser* /*chooser*/) {}
};
class Backend;
class Request : public QDBusVirtualObject {
  Q_OBJECT
 public:
  Request(Backend* backend, QDBusMessage call, std::unique_ptr<AppChooser> chooser);
  Request(Backend* backend, QDBusMessage call, Options options, HolonightFileBrowser::ImageRuntimeOptions runtime);
  [[nodiscard]] QString introspect(const QString& path) const override;
  bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override;
  Controller* controller() { return controller_.get(); }
  AppChooser* chooser() { return chooser_.get(); }
  [[nodiscard]] const QDBusMessage& call() const { return call_; }
  void complete(uint response, const QVariantMap& results);

 private:
  Backend* backend_;
  QDBusMessage call_;
  std::unique_ptr<Controller> controller_;
  std::unique_ptr<AppChooser> chooser_;
  QDBusServiceWatcher owner_;
  bool completed_ = false;
};
class Backend : public QDBusVirtualObject {
  Q_OBJECT
 public:
  Backend(QDBusConnection connection, Presenter* presenter, QObject* parent = nullptr);
  Backend(QDBusConnection connection, Presenter* presenter, HolonightFileBrowser::ImageRuntimeOptions runtime,
          QObject* parent = nullptr);
  ~Backend() override;
  Backend(const Backend&) = delete;
  Backend& operator=(const Backend&) = delete;
  Backend(Backend&&) = delete;
  Backend& operator=(Backend&&) = delete;
  bool start();
  void shutdown();
  [[nodiscard]] QString introspect(const QString& path) const override;
  bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override;
  void retire(Request* request, uint response, const QVariantMap& results);
  [[nodiscard]] QDBusConnection connection() const { return connection_; }
  [[nodiscard]] qsizetype activeRequests() const { return requests_.size(); }
 signals:
  void shutdownComplete();
 private slots:
  void connectionLost();

 private:
  void finishShutdown();
  bool handleAppChooser(const QDBusMessage& message, const QDBusConnection& connection);
  bool registerRequest(Request* request);
  HolonightFileBrowser::ImageRuntimeOptions runtime_;
  QDBusConnection connection_;
  Presenter* presenter_;
  QHash<QString, Request*> requests_;
  Holonight::AppearanceReader appearance_;
  SettingsPortalBackend settings_;
#ifdef HOLONIGHT_PORTAL_SCREENSHOT
  ScreenshotPortal screenshot_;
#endif
#ifdef HOLONIGHT_PORTAL_ACCESS
  AccessPortal access_;
#endif
  bool object_registered_ = false;
  bool service_registered_ = false;
  bool stopping_ = false;
};
}  // namespace Portal
