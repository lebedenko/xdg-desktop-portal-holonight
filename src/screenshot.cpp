#include "screenshot.h"

#include "backend.h"
#ifdef HOLONIGHT_PORTAL_ACCESS
#include "access.h"
#endif
#include "filesystem.h"
#include "wire.h"

#include <QBuffer>
#include <QDBusConnectionInterface>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QSaveFile>
#include <QScreen>
#include <QTemporaryDir>
#include <QtConcurrentRun>

#include <algorithm>
#include <atomic>
#include <capture_controller.h>
#include <grim_acquisition.h>
#include <png_encoder.h>
#include <region_overlay.h>
#include <utility>

namespace Portal {
namespace {

constexpr auto Interface = "org.freedesktop.impl.portal.Screenshot";
constexpr auto Broker = "org.freedesktop.portal.Desktop";
constexpr auto RequestInterface = "org.freedesktop.impl.portal.Request";

using Target = ScreenshotPortal::Target;
using ReviewOutcome = ScreenshotPortal::ReviewOutcome;

constexpr uint Version = 3;

struct CaptureOptions {
  Target target;
  bool approved;
};

std::optional<CaptureOptions> captureOptions(bool pickColor, const QVariantMap& options) {
  const bool interactive =
      options.value("interactive").metaType() == QMetaType::fromType<bool>() && options.value("interactive").toBool();
  Target target = interactive ? Target::Choice : Target::Desktop;
  if (pickColor) {
    return CaptureOptions{Target::Color, false};
  }
  if (options.contains("target")) {
    const auto value = options.value("target");
    if (value.metaType() != QMetaType::fromType<uint>() || (value.toUInt() != 1 && value.toUInt() != 4)) {
      return std::nullopt;
    }
    target = value.toUInt() == 1 ? Target::Desktop : Target::Area;
  }
  const auto checked = options.value("permission_store_checked");
  return CaptureOptions{target, target == Target::Desktop && !interactive &&
                                    checked.metaType() == QMetaType::fromType<bool>() && checked.toBool()};
}

bool isBroker(const QDBusConnection& connection, const QString& sender) {
  if (sender.isEmpty() || !connection.interface()) {
    return false;
  }
  const auto owner = connection.interface()->serviceOwner(Broker);
  return owner.isValid() && owner.value() == sender;
}

bool reply(const QDBusConnection& connection, const QDBusMessage& call, uint response,
           const QVariantMap& results = {}) {
  return connection.send(call.createReply({QVariant::fromValue(response), results}));
}

using Checkpoint = ScreenshotPortal::Checkpoint;

struct ExportResult {
  QByteArray bytes;
  QString error;
};

// One coordinator per request. Each submission has its own invalidation token,
// independent of the D-Bus handle (which the broker can reuse).
class ScreenshotExportCoordinator {
 public:
  void start(QImage snapshot, const ScreenshotPortal::Observer& observe, QObject* request,
             std::function<void(ExportResult)> complete) {
    auto generation = std::make_shared<std::atomic_bool>(true);
    current_ = generation;
    QObject::connect(&watcher_, &QFutureWatcher<ExportResult>::finished, request,
                     [this, generation, complete = std::move(complete)] {
                       auto result = watcher_.future().takeResult();
                       if (current_ == generation) {
                         current_.reset();
                         complete(std::move(result));
                       } else {
                         result.bytes.clear();
                         complete({});
                       }
                     });
    watcher_.setFuture(QtConcurrent::run([generation, observe, snapshot = std::move(snapshot)] mutable {
      ExportResult result;
      {
        // Move out of the runnable, whose lifetime can extend past finished().
        const QImage image = std::move(snapshot);
        if (observe) {
          observe(Checkpoint::BeforeEncode);
        }
        if (!generation->load()) {
          return result;
        }
        QBuffer buffer(&result.bytes);
        if (!buffer.open(QIODevice::WriteOnly)) {
          result.error = buffer.errorString();
          return result;
        }
        if (observe) {
          observe(Checkpoint::Encoding);
        }
        result.error = screenshot::encodePng(buffer, image);
      }
      if (observe) {
        observe(Checkpoint::Encoded);
      }
      return result;
    }));
  }

  bool invalidate() {
    if (!current_) {
      return false;
    }
    current_->store(false);
    current_.reset();
    return true;
  }

 private:
  std::shared_ptr<std::atomic_bool> current_;
  QFutureWatcher<ExportResult> watcher_;
};

}  // namespace

class ScreenshotRequest final : public QDBusVirtualObject {
 public:
  ScreenshotRequest(QDBusConnection connection, QDBusMessage call, QString handle, CaptureOptions options,
                    std::function<void()> retired, ScreenshotPortal::Capture capture, ScreenshotPortal::Review review,
                    ScreenshotPortal::Observer observe)
      : connection_(std::move(connection)),
        call_(std::move(call)),
        handle_(std::move(handle)),
        options_(options),
        retired_(std::move(retired)),
        capture_(std::move(capture)),
        review_(std::move(review)),
        observe_(std::move(observe)),
        broker_(Broker, connection_, QDBusServiceWatcher::WatchForOwnerChange) {
    connect(&broker_, &QDBusServiceWatcher::serviceOwnerChanged, this,
            [this](const QString&, const QString& oldOwner, const QString& newOwner) {
              if (oldOwner == call_.service() && newOwner != oldOwner) {
                finish(1);
              }
            });
  }

  QString introspect(const QString&) const override {
    return R"(<interface name="org.freedesktop.impl.portal.Request"><method name="Close"/></interface>)";
  }

  bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
    if (message.interface() != RequestInterface || message.member() != "Close") {
      return false;
    }
    if (message.service() != call_.service() || !isBroker(connection, message.service())) {
      return connection.send(
          message.createErrorReply(QDBusError::AccessDenied, "Only the requesting broker may close."));
    }
    if (!message.signature().isEmpty()) {
      return connection.send(message.createErrorReply(QDBusError::InvalidArgs, "Close takes no arguments."));
    }
    message.setDelayedReply(true);
    closeReplies_.append(message.createReply());
    finish(1);
    return true;
  }

  void start(std::function<void()> acquisitionDone) {
    acquisitionDone_ = std::move(acquisitionDone);
    if (!isBroker(connection_, call_.service())) {
      finish(1);
      return;
    }
    if (auto* gui = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
      const auto layoutChanged = [this] { finish(2); };
      connect(gui, &QGuiApplication::screenAdded, this, layoutChanged);
      connect(gui, &QGuiApplication::screenRemoved, this, layoutChanged);
      connect(gui, &QGuiApplication::primaryScreenChanged, this, layoutChanged);
      for (auto* screen : QGuiApplication::screens()) {
        connect(screen, &QScreen::geometryChanged, this, layoutChanged);
        connect(screen, &QScreen::orientationChanged, this, layoutChanged);
        connect(screen, &QScreen::refreshRateChanged, this, layoutChanged);
        connect(screen, &QScreen::physicalDotsPerInchChanged, this, layoutChanged);
      }
    }
    if (capture_) {
      capture_([request = QPointer(this)](const QImage& image) {
        if (request && request->stage_ == Stage::Acquiring) {
          request->captured(screenshot::CaptureFrame(image));
        }
      });
      return;
    }
    if (!qGuiApp || !qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>()) {
      finish(2);
      return;
    }
    acquisition_ = std::make_unique<screenshot::GrimAcquisition>();
    controller_ = std::make_unique<screenshot::CaptureController>(*acquisition_, std::chrono::milliseconds(0),
                                                                  screenshot::CursorPolicy::Exclude);
    connect(controller_.get(), &screenshot::CaptureController::failed, this, [this] { finish(2); });
    connect(controller_.get(), &screenshot::CaptureController::captured, this, &ScreenshotRequest::captured);
  }

  bool finish(uint response, const QVariantMap& results = {}) {
    if (stage_ == Stage::Finished || stage_ == Stage::Cancelling) {
      return false;
    }
    stage_ = Stage::Cancelling;
    const bool pending = export_.invalidate();
    encoded_.clear();
    publicationFile_.reset();
    publicationDirectory_.reset();
    frozen_.reset();
    if (controller_) {
      controller_->cancel();
    }
    if (overlay_) {
      overlay_->cancel();
    }
    if (acquisition_) {
      acquisition_->cancel();
    }
    finishAcquisition();
    if (pending) {
      cancellationResponse_ = response;
      if (observe_) {
        observe_(Checkpoint::Cancelling);
      }
      return false;
    }
    return finalize(response, results);
  }

 private:
  enum class Stage : std::uint8_t { Acquiring, Reviewing, Encoding, Publishing, Cancelling, Finished };

  bool finalize(uint response, const QVariantMap& results) {
    if (stage_ == Stage::Finished) {
      return false;
    }
    stage_ = Stage::Finished;
    connection_.unregisterObject(handle_);
    if (response == 0 && !isBroker(connection_, call_.service())) {
      response = 1;
    }
    const bool delivered = reply(connection_, call_, response, response == 0 ? results : QVariantMap{});
    for (const auto& closeReply : closeReplies_) {
      connection_.send(closeReply);
    }
    retired_();
    deleteLater();
    return delivered && response == 0;
  }

  void finishAcquisition() {
    if (auto done = std::exchange(acquisitionDone_, {})) {
      done();
    }
  }

  void captured(const screenshot::CaptureFrame& frame) {
    if (stage_ != Stage::Acquiring) {
      return;
    }
    if (!isBroker(connection_, call_.service())) {
      // The acquisition signal still holds the captured pixels on its stack.
      QMetaObject::invokeMethod(this, [this] { finish(1); }, Qt::QueuedConnection);
      return;
    }
    finishAcquisition();
    if (frame.image().isNull()) {
      finish(2);
      return;
    }
    if (options_.approved) {
      queueEncoding(frame.image());
      return;
    }

    stage_ = Stage::Reviewing;
    const auto appName = call_.arguments()[1].toString();
    if (review_) {
      frozen_ = frame;
      review_(
          options_.target, appName, frozen_->image(),
          [request = QPointer(this)](const QImage& image) {
            if (request) {
              request->share(image);
            }
          },
          [request = QPointer(this)](const QColor& color) {
            if (request) {
              request->pick(color);
            }
          },
          [request = QPointer(this)](ReviewOutcome outcome) {
            if (request && request->stage_ == Stage::Reviewing) {
              request->finish(outcome == ReviewOutcome::Canceled ? 1 : 2);
            }
          });
      return;
    }
    using Mode = screenshot::RegionOverlay::Mode;
    const auto mode = options_.target == Target::Color    ? Mode::PickColor
                      : options_.target == Target::Area   ? Mode::Share
                      : options_.target == Target::Choice ? Mode::Choice
                                                          : Mode::Desktop;
    overlay_ = std::make_unique<screenshot::RegionOverlay>(frame, *acquisition_, mode, appName);
    connect(overlay_.get(), &screenshot::RegionOverlay::canceled, this, [this] { finish(1); }, Qt::QueuedConnection);
    connect(overlay_.get(), &screenshot::RegionOverlay::failed, this, [this] { finish(2); }, Qt::QueuedConnection);
    connect(overlay_.get(), &screenshot::RegionOverlay::selected, this,
            [this](auto, const QImage& image) { share(image); });
    connect(overlay_.get(), &screenshot::RegionOverlay::colorPicked, this, &ScreenshotRequest::pick);
    overlay_->open();
  }

  void pick(const QColor& color) {
    if (stage_ != Stage::Reviewing || options_.target != Target::Color) {
      return;
    }
    if (!color.isValid()) {
      finish(2);
      return;
    }
    finish(0, {{"color", QVariant::fromValue(SettingsPortalAccentColor{std::clamp<double>(color.redF(), 0, 1),
                                                                       std::clamp<double>(color.greenF(), 0, 1),
                                                                       std::clamp<double>(color.blueF(), 0, 1)})}});
  }

  void share(const QImage& image) {
    if (stage_ != Stage::Reviewing || options_.target == Target::Color) {
      return;
    }
    if (!isBroker(connection_, call_.service())) {
      finish(1);
      return;
    }
    queueEncoding(image);
  }

  void queueEncoding(const QImage& image) {
    // CaptureFrame owns its storage, and overlay selections are owned QImages.
    // Implicit sharing keeps an immutable snapshot without copying the desktop.
    QImage snapshot = image;
    frozen_.reset();
    stage_ = Stage::Encoding;
    export_.start(std::move(snapshot), observe_, this, [this](ExportResult result) {
      if (stage_ == Stage::Cancelling) {
        finalize(cancellationResponse_, {});
        return;
      }
      if (stage_ != Stage::Encoding) {
        return;
      }
      if (!isBroker(connection_, call_.service())) {
        finish(1);
        return;
      }
      if (!result.error.isEmpty() || result.bytes.isEmpty()) {
        finish(2);
        return;
      }
      encoded_ = std::move(result.bytes);
      stage_ = Stage::Publishing;
      if (observe_) {
        observe_(Checkpoint::Ready);
      }
      QMetaObject::invokeMethod(this, [this] { publish(); }, Qt::QueuedConnection);
    });
  }

  void publish() {
    if (stage_ != Stage::Publishing) {
      return;
    }
    if (!isBroker(connection_, call_.service())) {
      finish(1);
      return;
    }
    const auto runtimePath = qgetenv("XDG_RUNTIME_DIR");
    const auto runtime = QFile::decodeName(runtimePath);
    if (!QDir::isAbsolutePath(runtime) || QFile::encodeName(runtime) != runtimePath || !QDir(runtime).exists()) {
      finish(2);
      return;
    }
    publicationDirectory_ = std::make_unique<QTemporaryDir>(QDir(runtime).filePath("holonight-screenshot-XXXXXX"));
    if (!publicationDirectory_->isValid()) {
      finish(2);
      return;
    }
    publicationFile_ = std::make_unique<QSaveFile>(publicationDirectory_->filePath("Screenshot.png"));
    if (!publicationFile_->open(QIODevice::WriteOnly) || publicationFile_->write(encoded_) != encoded_.size()) {
      finish(2);
      return;
    }
    encoded_.clear();
    if (observe_) {
      observe_(Checkpoint::Staged);
    }
    QMetaObject::invokeMethod(this, [this] { commitPublication(); }, Qt::QueuedConnection);
  }

  void commitPublication() {
    if (stage_ != Stage::Publishing) {
      return;
    }
    if (!isBroker(connection_, call_.service())) {
      finish(1);
      return;
    }
    if (!publicationFile_->commit()) {
      finish(2);
      return;
    }
    QVariantMap results{{"uri", localUri(QFile::encodeName(publicationFile_->fileName()))}};
    auto directory = std::move(publicationDirectory_);
    if (finish(0, results)) {
      directory->setAutoRemove(false);
    }
  }

  QDBusConnection connection_;
  QDBusMessage call_;
  QString handle_;
  CaptureOptions options_;
  std::function<void()> retired_;
  std::function<void()> acquisitionDone_;
  ScreenshotPortal::Capture capture_;
  ScreenshotPortal::Review review_;
  ScreenshotPortal::Observer observe_;
  QDBusServiceWatcher broker_;
  std::unique_ptr<screenshot::GrimAcquisition> acquisition_;
  std::unique_ptr<screenshot::CaptureController> controller_;
  std::unique_ptr<screenshot::RegionOverlay> overlay_;
  std::optional<screenshot::CaptureFrame> frozen_;
  ScreenshotExportCoordinator export_;
  QList<QDBusMessage> closeReplies_;
  uint cancellationResponse_ = 2;
  QByteArray encoded_;
  std::unique_ptr<QTemporaryDir> publicationDirectory_;
  std::unique_ptr<QSaveFile> publicationFile_;
  Stage stage_ = Stage::Acquiring;
};

ScreenshotPortal::ScreenshotPortal(Capture capture, Review review, Observer observer)
    : observer_(std::move(observer)), capture_(std::move(capture)), review_(std::move(review)) {}

ScreenshotPortal::~ScreenshotPortal() { shutdown(); }

QString ScreenshotPortal::introspection() {
  QString xml = R"(<interface name="org.freedesktop.impl.portal.Screenshot">
    <property name="version" type="u" access="read"/>
    <property name="AvailableTargets" type="u" access="read"/>)";
  for (const auto* method : {"Screenshot", "PickColor"}) {
    xml += QString(R"(<method name="%1">
      <arg name="handle" type="o" direction="in"/>
      <arg name="app_id" type="s" direction="in"/>
      <arg name="parent_window" type="s" direction="in"/>
      <arg name="options" type="a{sv}" direction="in"/>
      <arg name="response" type="u" direction="out"/>
      <arg name="results" type="a{sv}" direction="out"/>
      </method>)")
               .arg(method);
  }
  return xml + "</interface>";
}

bool ScreenshotPortal::handleMessage(const QDBusMessage& message, QDBusConnection connection, bool stopping,
                                     [[maybe_unused]] AccessPortal* access) {
  const auto args = message.arguments();
  if (message.interface() == "org.freedesktop.DBus.Properties" && !args.isEmpty() && args[0].toString() == Interface) {
    const QVariantMap properties{{"version", Version}, {"AvailableTargets", 5U}};
    if (message.member() == "GetAll" && message.signature() == "s") {
      return connection.send(message.createReply(QVariant::fromValue(properties)));
    }
    if (message.member() == "Get" && message.signature() == "ss") {
      const auto value = properties.value(args[1].toString());
      if (value.isValid()) {
        return connection.send(message.createReply({QVariant::fromValue(QDBusVariant(value))}));
      }
      return connection.send(message.createErrorReply(QDBusError::UnknownProperty, "Unknown Screenshot property."));
    }
    if (message.member() == "Set" && message.signature() == "ssv") {
      return connection.send(
          message.createErrorReply(QDBusError::PropertyReadOnly, "Screenshot properties are read-only."));
    }
    return connection.send(message.createErrorReply(QDBusError::InvalidArgs, "Invalid Screenshot property arguments."));
  }
  const bool pickColor = message.member() == "PickColor";
  if (message.interface() != Interface || (!pickColor && message.member() != "Screenshot")) {
    return false;
  }
  if (!isBroker(connection, message.service())) {
    return connection.send(
        message.createErrorReply(QDBusError::AccessDenied, "Only the current portal broker may capture."));
  }
  if (message.signature() != "ossa{sv}") {
    return connection.send(message.createErrorReply(QDBusError::InvalidArgs, "Expected ossa{sv}."));
  }
  const auto handle = args[0].value<QDBusObjectPath>().path();
  const auto options = captureOptions(pickColor, decode<QVariantMap>(args[3]));
  if (!options || stopping || active_ || handle == DesktopPath || handle == "/") {
    return reply(connection, message, 2);
  }
#ifdef HOLONIGHT_PORTAL_ACCESS
  if (access && access->blocksCapture()) {
    return connection.send(
        message.createErrorReply("org.holonight.Portal.Error.Busy", "An Access dialog is active. Retry shortly."));
  }
#endif
  auto* request = new ScreenshotRequest(
      connection, message, handle, *options,
      [this] {
        active_.clear();
        emit retired();
      },
      capture_, review_, observer_);
  if (!connection.registerVirtualObject(handle, request)) {
    delete request;
    return reply(connection, message, 2);
  }
  message.setDelayedReply(true);
  request->setParent(this);
  active_ = request;
  std::function<void()> acquisitionDone;
#ifdef HOLONIGHT_PORTAL_ACCESS
  if (access && !pickColor) {
    acquisitionDone = access->matchCapture(message.service(), handle);
  }
#endif
  request->start(std::move(acquisitionDone));
  return true;
}

bool ScreenshotPortal::active() const { return !active_.isNull(); }

void ScreenshotPortal::shutdown() {
  if (active_) {
    active_->finish(2);
  }
}

}  // namespace Portal
