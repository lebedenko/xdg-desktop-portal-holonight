#include "backend.h"
#include "demo_controller.h"
#include "presenter.h"
#include "xdg-foreign-client.h"

#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDir>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTimer>
#include <QWindow>
#include <QtGui/qpa/qplatformwindow_p.h>

#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <wayland-client.h>

// A manual native host. It never moves the pointer, activates a window or synthesizes input.
struct Probe {
  Probe(HolonightFileBrowser::ImageRuntimeOptions runtime, const QString& address)
      : broker(QDBusConnection::connectToBus(address, "native-broker")),
        backend(QDBusConnection::connectToBus(address, "native-backend"), &presenter, std::move(runtime)) {}
  Probe(const Probe&) = delete;
  Probe& operator=(const Probe&) = delete;
  Probe(Probe&&) = delete;
  Probe& operator=(Probe&&) = delete;
  QQmlEngine engine;
  QQuickWindow parent;
  Portal::QmlPresenter presenter;
  QDBusConnection broker;
  Portal::Backend backend;
  DemoController demo{broker};
  wl_display* display = nullptr;
  wl_event_queue* queue = nullptr;
  wl_display* wrapper = nullptr;
  wl_registry* registry = nullptr;
  zxdg_exporter_v2* exporter = nullptr;
  zxdg_exported_v2* exported = nullptr;
  wl_callback* registry_sync = nullptr;
  QTimer dispatch;
  QString mode;
  QString folder = QDir::homePath();
  bool modal = true;
  bool started = false;
  ~Probe() {
    dispatch.stop();
    backend.shutdown();
    if (registry_sync != nullptr) {
      wl_callback_destroy(registry_sync);
    }
    if (exported != nullptr) {
      zxdg_exported_v2_destroy(exported);
    }
    if (exporter != nullptr) {
      zxdg_exporter_v2_destroy(exporter);
    }
    if (registry != nullptr) {
      wl_registry_destroy(registry);
    }
    if (wrapper != nullptr) {
      wl_proxy_wrapper_destroy(wrapper);
    }
    if (queue != nullptr) {
      wl_event_queue_destroy(queue);
    }
    if (display != nullptr) {
      wl_display_flush(display);
    }
  }
  void request(const QString& handle) {
    if (mode == "--demo") {
      started = true;
      demo.ready(handle);
      return;
    }
    if (started) {
      return;
    }
    started = true;
    const char* method = "OpenFile";
    if (mode == "save") {
      method = "SaveFile";
    } else if (mode == "many") {
      method = "SaveFiles";
    }
    QVariantMap options{
        {"current_folder", QFile::encodeName(folder) + '\0'},
        {"modal", modal},
        {"multiple", mode == "multi"},
        {"directory", mode == "directory"},
        {"current_name", "portal-test.txt"},
        {"files", QVariant::fromValue(Portal::Names{"portal-test.txt", "portal-test.txt"})},
    };
    auto message = QDBusMessage::createMethodCall(Portal::BusName, Portal::DesktopPath,
                                                  "org.freedesktop.impl.portal.FileChooser", method);
    message.setArguments({
        QVariant::fromValue(QDBusObjectPath("/test/native")),
        "native.probe",
        handle,
        "Manual HoloNight chooser",
        options,
    });
    auto* watcher = new QDBusPendingCallWatcher(broker.asyncCall(message, std::numeric_limits<int>::max()), &parent);
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, &parent, [watcher] {
      QDBusPendingReply<uint, QVariantMap> reply(*watcher);
      if (reply.isError()) {
        qWarning() << reply.error();
      } else {
        qInfo() << "Response:" << reply.argumentAt<0>() << "Results:" << reply.argumentAt<1>();
      }
      qInfo() << "Close the parent window to finish. No files were created.";
      watcher->deleteLater();
    });
  }
  bool showDemo() {
    QQmlComponent component(&engine, QUrl("qrc:/qt/qml/HolonightPortal/Demo.qml"));
    auto* view =
        qobject_cast<QQuickItem*>(component.createWithInitialProperties({{"controller", QVariant::fromValue(&demo)}}));
    if (view == nullptr) {
      qWarning() << component.errors();
      return false;
    }
    view->setParent(parent.contentItem());
    view->setParentItem(parent.contentItem());
    QObject::connect(&parent, &QQuickWindow::widthChanged, view, [this, view] { view->setWidth(parent.width()); });
    QObject::connect(&parent, &QQuickWindow::heightChanged, view, [this, view] { view->setHeight(parent.height()); });
    return true;
  }
  bool start() {
    const bool backendReady =
        backend.start() && (mode != "--demo" || broker.registerService("org.freedesktop.portal.Desktop"));
    if (mode == "--demo") {
      if (!showDemo()) {
        return false;
      }
      if (!backendReady) {
        demo.fail("Cannot start local backend; check D-Bus service ownership and stderr.");
      }
    } else if (!backendReady) {
      return false;
    }
    parent.setTitle("HoloNight parent probe — close to finish");
    parent.setColor(QColor("#2b2e36"));
    parent.resize(mode == "--demo" ? 800 : 450, mode == "--demo" ? 560 : 220);
    parent.show();
    if (!backendReady) {
      return true;
    }
    if (mode == "--demo") {
      parent.setTitle("HoloNight file-picker demo");
      QTimer::singleShot(1000, &parent, [this] {
        if (!started) {
          request({});
        }
      });
    }
    return exportParent();
  }
  bool exportParent() {
    auto* native = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if ((native == nullptr) || (native->display() == nullptr) || mode == "unparented") {
      if (mode != "--demo") {
        request({});
      }
      return true;
    }
    display = native->display();
    queue = wl_display_create_queue(display);
    wrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(display));
    if ((queue == nullptr) || (wrapper == nullptr)) {
      if (mode != "--demo") {
        request({});
      }
      return true;
    }
    // libwayland exposes displays as proxies through its C object representation.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper), queue);
    registry = wl_display_get_registry(wrapper);
    static constexpr wl_registry_listener listener{
        .global =
            [](void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t) {
              auto* self = static_cast<Probe*>(data);
              if (!self->exporter && std::strcmp(interface, zxdg_exporter_v2_interface.name) == 0) {
                self->exporter =
                    static_cast<zxdg_exporter_v2*>(wl_registry_bind(registry, name, &zxdg_exporter_v2_interface, 1));
              }
            },
        .global_remove = [](void*, wl_registry*, uint32_t) {},
    };
    wl_registry_add_listener(registry, &listener, this);
    registry_sync = wl_display_sync(wrapper);
    static constexpr wl_callback_listener syncListener{
        .done =
            [](void* data, wl_callback* callback, uint32_t) {
              auto* self = static_cast<Probe*>(data);
              wl_callback_destroy(callback);
              self->registry_sync = nullptr;
              if (self->exporter == nullptr) {
                qInfo() << "xdg-foreign export is unavailable; opening an ordinary chooser.";
                if (self->mode != "--demo") {
                  self->request({});
                }
              }
            },
    };
    wl_callback_add_listener(registry_sync, &syncListener, this);
    QObject::connect(&dispatch, &QTimer::timeout, &parent, [this] {
      wl_display_dispatch_queue_pending(display, queue);
      if (!exporter || exported) {
        return;
      }
      auto* nativeWindow = parent.nativeInterface<QNativeInterface::Private::QWaylandWindow>();
      if (!nativeWindow || !nativeWindow->surface()) {
        return;
      }
      exported = zxdg_exporter_v2_export_toplevel(exporter, nativeWindow->surface());
      static constexpr zxdg_exported_v2_listener handleListener{
          .handle =
              [](void* data, zxdg_exported_v2*, const char* handle) {
                auto* self = static_cast<Probe*>(data);
                qInfo() << "Exported native parent. Verify compositor parenting and modality manually.";
                self->request("wayland:" + QString::fromUtf8(handle));
              },
      };
      zxdg_exported_v2_add_listener(exported, &handleListener, this);
      wl_display_flush(display);
    });
    dispatch.start(10);
    wl_display_flush(display);
    return true;
  }
};
int main(int argc, char** argv) {
  // GIO caches XDG directories. Isolate demo associations before initializing Qt or GIO.
  std::optional<QTemporaryDir> demoConfig;
  const std::span rawArguments(argv, static_cast<std::size_t>(argc));
  if (rawArguments.size() > 1 && QString::fromLocal8Bit(rawArguments[1]) == "--demo") {
    demoConfig.emplace();
    if (!demoConfig->isValid()) {
      return 1;
    }
    const auto original = qEnvironmentVariable("XDG_CONFIG_HOME", QDir::homePath() + "/.config");
    for (const auto* name : {"holonight", "user-dirs.dirs"}) {
      const auto source = original + "/" + name;
      if (QFile::exists(source) && !QFile::link(source, demoConfig->filePath(name))) {
        return 1;
      }
    }
    qputenv("XDG_CONFIG_DIRS", original.toUtf8() + ":" + qEnvironmentVariable("XDG_CONFIG_DIRS", "/etc/xdg").toUtf8());
    qputenv("XDG_CONFIG_HOME", demoConfig->path().toUtf8());
  }
  QGuiApplication app(argc, argv);
  QQuickStyle::setStyle("Holonight");
  auto arguments = QGuiApplication::arguments();
  const auto takeOption = [&](const QString& option) {
    const auto index = arguments.indexOf(option);
    if (index < 0 || index + 1 >= arguments.size()) {
      return QString{};
    }
    const auto value = arguments.takeAt(index + 1);
    arguments.removeAt(index);
    return value;
  };
  const auto address = takeOption("--portal-bus");
  const auto runtime = takeOption("--image-runtime");
  const auto folder = takeOption("--folder");
  if (address.isEmpty()) {
    qCritical("An explicit private --portal-bus is required; use native-check.sh");
    return 1;
  }
  Probe probe(runtime.isEmpty() ? HolonightFileBrowser::defaultImageRuntimeOptions()
                                : HolonightFileBrowser::ImageRuntimeOptions{.directory = runtime},
              address);
  probe.mode = arguments.value(1, "open");
  if (!folder.isEmpty()) {
    probe.folder = folder;
  }
  probe.modal = !QGuiApplication::arguments().contains("--nonmodal");
  if (!probe.start()) {
    return 1;
  }
  return QGuiApplication::exec();
}
