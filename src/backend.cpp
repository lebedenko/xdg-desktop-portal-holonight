#include "backend.h"

#include <QDBusConnectionInterface>
#include <QDBusMetaType>
#include <QDBusObjectPath>

namespace Portal {
namespace {
constexpr auto Broker = "org.freedesktop.portal.Desktop";
constexpr auto AppInterface = "org.freedesktop.impl.portal.AppChooser";

bool isBroker(const QDBusConnection& connection, const QString& sender) {
  const auto owner = connection.interface()->serviceOwner(Broker);
  return owner.isValid() && !sender.isEmpty() && owner.value() == sender;
}
}  // namespace

Request::Request(Backend* backend, QDBusMessage call, std::unique_ptr<AppChooser> chooser)
    : QDBusVirtualObject(backend),
      backend_(backend),
      call_(std::move(call)),
      chooser_(std::move(chooser)),
      owner_(Broker, backend->connection(), QDBusServiceWatcher::WatchForOwnerChange) {
  connect(chooser_.get(), &AppChooser::completed, this, &Request::complete);
  connect(&owner_, &QDBusServiceWatcher::serviceOwnerChanged, this,
          [this](const QString&, const QString&, const QString& owner) {
            if (owner != call_.service()) {
              complete(1, {});
            }
          });
}
Request::Request(Backend* backend, QDBusMessage call, Options options,
                 HolonightFileBrowser::ImageRuntimeOptions runtime)
    : QDBusVirtualObject(backend),
      backend_(backend),
      call_(std::move(call)),
      controller_(std::make_unique<Controller>(std::move(options), std::move(runtime))),
      owner_(call_.service(), backend->connection(), QDBusServiceWatcher::WatchForUnregistration) {
  connect(controller_.get(), &Controller::completed, this, &Request::complete);
  connect(&owner_, &QDBusServiceWatcher::serviceUnregistered, this, [this] { complete(1, {}); });
}
QString Request::introspect(const QString& /*path*/) const {
  return R"(<interface name="org.freedesktop.impl.portal.Request"><method name="Close"/></interface>)";
}
bool Request::handleMessage(const QDBusMessage& message, const QDBusConnection& connection) {
  if (message.interface() != "org.freedesktop.impl.portal.Request" || message.member() != "Close") {
    return false;
  }
  if (message.service() != call_.service() || (chooser_ && !isBroker(connection, message.service()))) {
    connection.send(
        message.createErrorReply(QDBusError::AccessDenied, "Only the requesting broker may close this request."));
    return true;
  }
  if (!message.arguments().isEmpty()) {
    connection.send(message.createErrorReply(QDBusError::InvalidArgs, "Close takes no arguments."));
    return true;
  }
  connection.send(message.createReply());
  complete(1, {});
  return true;
}
void Request::complete(uint response, const QVariantMap& results) {
  if (completed_) {
    return;
  }
  completed_ = true;
  if (chooser_) {
    chooser_->stop();
  } else {
    controller_->stop();
  }
  backend_->retire(this, response, results);
}
Backend::Backend(QDBusConnection connection, Presenter* presenter, QObject* parent)
    : Backend(std::move(connection), presenter, HolonightFileBrowser::defaultImageRuntimeOptions(), parent) {}
Backend::Backend(QDBusConnection connection, Presenter* presenter, HolonightFileBrowser::ImageRuntimeOptions runtime,
                 QObject* parent)
    : QDBusVirtualObject(parent),
      runtime_(std::move(runtime)),
      connection_(std::move(connection)),
      presenter_(presenter),
      settings_(appearance_.appearance()) {
  registerWireTypes();
  qDBusRegisterMetaType<QMap<QString, QVariantMap>>();
  connect(&appearance_, &Holonight::AppearanceReader::appearanceChanged, this,
          [this] { settings_.applyAppearance(appearance_.appearance()); });
  connect(&settings_, &SettingsPortalBackend::SettingChanged, this,
          [this](const QString& space, const QString& key, const QDBusVariant& value) {
            if (service_registered_) {
              auto signal =
                  QDBusMessage::createSignal(DesktopPath, "org.freedesktop.impl.portal.Settings", "SettingChanged");
              connection_.send(signal << space << key << QVariant::fromValue(value));
            }
          });
  connection_.connect({}, "/org/freedesktop/DBus/Local", "org.freedesktop.DBus.Local", "Disconnected", this,
                      SLOT(connectionLost()));
}
void Backend::connectionLost() { shutdown(); }
Backend::~Backend() { shutdown(); }
bool Backend::start() {
  if (service_registered_) {
    return !stopping_;
  }
  if (!connection_.registerVirtualObject(DesktopPath, this)) {
    return false;
  }
  object_registered_ = true;
  if (!connection_.registerService(BusName)) {
    connection_.unregisterObject(DesktopPath);
    object_registered_ = false;
    return false;
  }
  service_registered_ = true;
  stopping_ = false;
  return true;
}
void Backend::shutdown() {
  if (stopping_) {
    return;
  }
  stopping_ = true;
#ifdef HOLONIGHT_PORTAL_SCREENSHOT
  screenshot_.shutdown();
#endif
#ifdef HOLONIGHT_PORTAL_ACCESS
  access_.shutdown();
#endif
  const auto requests = requests_.values();
  for (auto* request : requests) {
    request->complete(2, {});
  }
#ifdef HOLONIGHT_PORTAL_SCREENSHOT
  if (screenshot_.active()) {
    connect(&screenshot_, &ScreenshotPortal::retired, this, &Backend::finishShutdown, Qt::SingleShotConnection);
    return;
  }
#endif
  finishShutdown();
}

void Backend::finishShutdown() {
  if (service_registered_) {
    connection_.unregisterService(BusName);
  }
  if (object_registered_) {
    connection_.unregisterObject(DesktopPath);
  }
  service_registered_ = false;
  object_registered_ = false;
  emit shutdownComplete();
}
QString Backend::introspect(const QString& /*path*/) const {
  QString xml = "<interface name=\"org.freedesktop.impl.portal.FileChooser\">";
  for (const auto* method : {"OpenFile", "SaveFile", "SaveFiles"}) {
    xml +=
        QString(
            "<method name=\"%1\"><arg name=\"handle\" type=\"o\" direction=\"in\"/>"
            "<arg name=\"app_id\" type=\"s\" direction=\"in\"/><arg name=\"parent_window\" type=\"s\" "
            "direction=\"in\"/>"
            "<arg name=\"title\" type=\"s\" direction=\"in\"/><arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>"
            "<arg name=\"response\" type=\"u\" direction=\"out\"/><arg name=\"results\" type=\"a{sv}\" "
            "direction=\"out\"/>"
            "</method>")
            .arg(method);
  }
  xml += R"(</interface><interface name="org.freedesktop.impl.portal.Settings">
    <property name="version" type="u" access="read"/>
    <method name="Read"><arg type="s" direction="in"/><arg type="s" direction="in"/>
    <arg type="v" direction="out"/></method>
    <method name="ReadAll"><arg type="as" direction="in"/><arg type="a{sa{sv}}" direction="out"/></method>
    <signal name="SettingChanged"><arg type="s"/><arg type="s"/><arg type="v"/></signal>
    </interface>)";
#ifdef HOLONIGHT_PORTAL_SCREENSHOT
  xml += ScreenshotPortal::introspection();
#endif
#ifdef HOLONIGHT_PORTAL_ACCESS
  xml += AccessPortal::introspection();
#endif
  xml += R"(<interface name="org.freedesktop.impl.portal.AppChooser">
    <property name="version" type="u" access="read"/>
    <method name="ChooseApplication">
      <arg name="handle" type="o" direction="in"/><arg name="app_id" type="s" direction="in"/>
      <arg name="parent_window" type="s" direction="in"/><arg name="choices" type="as" direction="in"/>
      <arg name="options" type="a{sv}" direction="in"/><arg name="response" type="u" direction="out"/>
      <arg name="results" type="a{sv}" direction="out"/>
    </method>
    <method name="UpdateChoices">
      <arg name="handle" type="o" direction="in"/><arg name="choices" type="as" direction="in"/>
    </method></interface>)";
  return xml;
}
namespace {
bool versionProperties(uint version, const QDBusMessage& message, const QDBusConnection& connection) {
  const auto args = message.arguments();
  if (message.member() == "GetAll" && message.signature() == "s") {
    return connection.send(message.createReply(QVariant::fromValue(QVariantMap{{"version", version}})));
  }
  if (message.member() == "Get" && message.signature() == "ss") {
    if (args[1].toString() != "version") {
      return connection.send(message.createErrorReply(QDBusError::UnknownProperty, "Unknown portal property."));
    }
    return connection.send(message.createReply(QVariant::fromValue(QDBusVariant(version))));
  }
  if (message.member() == "Set" && message.signature() == "ssv") {
    return connection.send(message.createErrorReply(QDBusError::PropertyReadOnly, "portal properties are read-only."));
  }
  return connection.send(message.createErrorReply(QDBusError::InvalidArgs, "Invalid portal property arguments."));
}
}  // namespace

bool Backend::handleMessage(const QDBusMessage& message, const QDBusConnection& connection) {
#ifdef HOLONIGHT_PORTAL_SCREENSHOT
#ifdef HOLONIGHT_PORTAL_ACCESS
  auto* access = &access_;
#else
  AccessPortal* access = nullptr;
#endif
  if (screenshot_.handleMessage(message, connection, stopping_, access)) {
    return true;
  }
#endif
#ifdef HOLONIGHT_PORTAL_ACCESS
#ifdef HOLONIGHT_PORTAL_SCREENSHOT
  const bool captureActive = screenshot_.active();
#else
  const bool captureActive = false;
#endif
  if (access_.handleMessage(message, connection, stopping_, captureActive)) {
    return true;
  }
#endif
  if (message.interface() == "org.freedesktop.impl.portal.Settings") {
    return settings_.handleMessage(message, connection);
  }
  if (message.interface() == "org.freedesktop.DBus.Properties") {
    const auto interface = message.arguments().value(0).toString();
    if (interface == AppInterface) {
      return versionProperties(2U, message, connection);
    }
    if (interface == "org.freedesktop.impl.portal.Settings") {
      return versionProperties(1U, message, connection);
    }
  }
  if (message.interface() == AppInterface) {
    return handleAppChooser(message, connection);
  }
  if (message.interface() != "org.freedesktop.impl.portal.FileChooser") {
    return false;
  }
  Operation operation = Operation::Open;
  if (message.member() == "OpenFile") {
    operation = Operation::Open;
  } else if (message.member() == "SaveFile") {
    operation = Operation::Save;
  } else if (message.member() == "SaveFiles") {
    operation = Operation::SaveMany;
  } else {
    return false;
  }
  if (message.signature() != "osssa{sv}") {
    connection.send(message.createErrorReply(QDBusError::InvalidArgs, "Expected osssa{sv}."));
    return true;
  }
  const auto args = message.arguments();
  const auto handle = args[0].value<QDBusObjectPath>().path();
  if (stopping_ || requests_.contains(handle) || handle == DesktopPath || handle == "/") {
    connection.send(message.createReply({QVariant::fromValue(2U), QVariantMap{}}));
    return true;
  }
  const auto options = decodeOptions(operation, args[3].toString(), args[2].toString(), decode<QVariantMap>(args[4]));
  message.setDelayedReply(true);
  auto* request = new Request(this, message, options, runtime_);
  if (registerRequest(request) && !presenter_->show(request->controller(), options)) {
    request->complete(2, {});
  }
  return true;
}
bool Backend::registerRequest(Request* request) {
  const auto handle = request->call().arguments()[0].value<QDBusObjectPath>().path();
  if (!connection_.registerVirtualObject(handle, request)) {
    connection_.send(request->call().createReply({QVariant::fromValue(2U), QVariantMap{}}));
    request->deleteLater();
    return false;
  }
  requests_.insert(handle, request);
  return true;
}

bool Backend::handleAppChooser(const QDBusMessage& message, const QDBusConnection& connection) {
  const auto args = message.arguments();
  const auto invalid = [&] {
    return connection.send(message.createErrorReply(QDBusError::InvalidArgs, "Invalid AppChooser arguments."));
  };
  const bool update = message.member() == "UpdateChoices";
  if (!update && message.member() != "ChooseApplication") {
    return false;
  }
  if (!isBroker(connection, message.service())) {
    return connection.send(
        message.createErrorReply(QDBusError::AccessDenied, "Only the current portal broker may choose applications."));
  }
  if (message.signature() != (update ? "oas" : "ossasa{sv}")) {
    return invalid();
  }
  const auto handle = args[0].value<QDBusObjectPath>().path();
  if (update) {
    auto* request = requests_.value(handle);
    if (request == nullptr || request->chooser() == nullptr || request->call().service() != message.service()) {
      return connection.send(message.createErrorReply(QDBusError::UnknownObject, "No matching application request."));
    }
    request->chooser()->update(args[1].toStringList());
    return connection.send(message.createReply());
  }
  const auto values = decode<QVariantMap>(args[4]);
  for (const auto* key : {"last_choice", "content_type", "uri", "filename", "activation_token"}) {
    if (values.contains(key) && values.value(key).metaType() != QMetaType::fromType<QString>()) {
      return invalid();
    }
  }
  if (values.contains("modal") && values.value("modal").metaType() != QMetaType::fromType<bool>()) {
    return invalid();
  }
  if (stopping_ || requests_.contains(handle) || handle == DesktopPath || handle == "/") {
    return connection.send(message.createReply({QVariant::fromValue(2U), QVariantMap{}}));
  }
  Options options;
  options.parent = args[2].toString();
  options.modal = values.value("modal", true).toBool();
  message.setDelayedReply(true);
  auto* request = new Request(this, message, std::make_unique<AppChooser>(args[3].toStringList(), values, runtime_));
  if (registerRequest(request) && !presenter_->show(request->chooser(), options)) {
    request->complete(2, {});
  }
  return true;
}

void Backend::retire(Request* request, uint response, const QVariantMap& results) {
  if (request->chooser() != nullptr) {
    presenter_->close(request->chooser());
  } else {
    presenter_->close(request->controller());
  }
  const auto handle = request->call().arguments()[0].value<QDBusObjectPath>().path();
  connection_.unregisterObject(handle);
  requests_.remove(handle);
  connection_.send(request->call().createReply({QVariant::fromValue(response), results}));
  request->deleteLater();
}
}  // namespace Portal
