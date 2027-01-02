#include "backend.h"
#include "screenshot.h"
#include "wire.h"

#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QScopeGuard>
#include <QScreen>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <array>
#include <atomic>

using namespace Portal;

namespace {

constexpr auto Interface = "org.freedesktop.impl.portal.Screenshot";
constexpr auto BrokerName = "org.freedesktop.portal.Desktop";
constexpr auto Handle = "/org/freedesktop/portal/desktop/request/test/first";

using Checkpoint = ScreenshotPortal::Checkpoint;

struct ExportProbe {
  std::optional<Checkpoint> block;
  QSemaphore entered;
  QSemaphore resume;
  std::atomic_int encodes = 0;
  std::atomic_bool released = false;
  bool cancelling = false;
  std::function<void(Checkpoint)> publication;

  void observe(Checkpoint point) {
    if (point == Checkpoint::Encoding) {
      ++encodes;
    }
    if (point == Checkpoint::Cancelling) {
      cancelling = true;
    }
    if ((point == Checkpoint::Ready || point == Checkpoint::Staged) && publication) {
      publication(point);
    }
    if (point == block) {
      entered.release();
      resume.acquire();
    }
  }
};

QImage trackedPixels(const std::shared_ptr<ExportProbe>& probe) {
  struct Pixels {
    std::shared_ptr<ExportProbe> probe;
    alignas(QRgb) std::array<uchar, 4> value{};
  };
  auto* storage = new Pixels{.probe = probe};
  return {storage->value.data(),
          1,
          1,
          QImage::Format_RGB32,
          [](void* data) {
            std::unique_ptr<Pixels> pixels(static_cast<Pixels*>(data));
            pixels->probe->released = true;
          },
          storage};
}

class Desktop final : public QDBusVirtualObject {
 public:
  using Target = ScreenshotPortal::Target;

  std::optional<Target> reviewTarget;
  QString reviewedApp;
  QColor previewPixel;
  int captureCount = 0;
  ScreenshotPortal::ImageResult acquired;
  ScreenshotPortal::ImageResult share;
  ScreenshotPortal::ColorResult pick;
  ScreenshotPortal::EndReview endReview;
  SettingsPortalBackend settings{{}};
  std::shared_ptr<ExportProbe> probe = std::make_shared<ExportProbe>();
  ScreenshotPortal portal{[this](auto callback) {
                            ++captureCount;
                            acquired = std::move(callback);
                          },
                          [this](Target target, const QString& app, const QImage& preview, auto shareCallback,
                                 auto pickCallback, auto endCallback) {
                            reviewTarget = target;
                            reviewedApp = app;
                            previewPixel = preview.pixelColor(0, 0);
                            share = std::move(shareCallback);
                            pick = std::move(pickCallback);
                            endReview = std::move(endCallback);
                          },
                          [state = probe](Checkpoint point) { state->observe(point); }};

  QString introspect(const QString&) const override { return ScreenshotPortal::introspection(); }
  bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
    if (message.interface() == "org.freedesktop.impl.portal.Settings") {
      return settings.handleMessage(message, connection);
    }
    return portal.handleMessage(message, connection, false);
  }
};

QDBusPendingCall call(const QDBusConnection& client, const QString& method, const QVariantMap& options,
                      const QString& handle = Handle) {
  auto message = QDBusMessage::createMethodCall(BusName, DesktopPath, Interface, method);
  message << QVariant::fromValue(QDBusObjectPath(handle)) << QString("org.example.Test") << QString() << options;
  return client.asyncCall(message);
}

QImage pixels() {
  QImage image(2, 2, QImage::Format_RGB32);
  image.fill(Qt::red);
  return image;
}

QVariantMap results(const QDBusPendingCall& pending) {
  return decode<QVariantMap>(pending.reply().arguments().value(1));
}

}  // namespace

class ScreenshotTest final : public QObject {
  Q_OBJECT

 private slots:
  void initTestCase() {
    QVERIFY(runtime_.isValid());
    qputenv("XDG_RUNTIME_DIR", runtime_.path().toUtf8());
    qDBusRegisterMetaType<QMap<QString, QVariantMap>>();
    QVERIFY(server_.registerService(BusName));
    QVERIFY(broker_.registerService(BrokerName));
  }

  void init() {
    desktop_ = std::make_unique<Desktop>();
    QVERIFY(server_.registerVirtualObject(DesktopPath, desktop_.get()));
  }

  void cleanup() {
    desktop_.reset();
    server_.unregisterObject(DesktopPath);
  }

  void protocolAndAuthorization() {
    auto introspect = serverCall(DesktopPath, "org.freedesktop.DBus.Introspectable", "Introspect");
    QTRY_VERIFY(introspect.isFinished());
    const auto xml = introspect.reply().arguments().value(0).toString();
    QVERIFY(xml.contains("method name=\"Screenshot\""));
    QVERIFY(xml.contains("method name=\"PickColor\""));

    auto properties = serverCall(DesktopPath, "org.freedesktop.DBus.Properties", "GetAll", {QString(Interface)});
    QTRY_VERIFY(properties.isFinished());
    QCOMPARE(properties.reply().signature(), "a{sv}");
    const auto values = decode<QVariantMap>(properties.reply().arguments().value(0));
    QCOMPARE(values.value("version"), QVariant(3U));
    QCOMPARE(values.value("AvailableTargets"), QVariant(5U));

    for (const auto* method : {"Screenshot", "PickColor"}) {
      auto unauthorized = call(client_, method, {{"permission_store_checked", true}});
      QTRY_VERIFY(unauthorized.isFinished());
      QCOMPARE(unauthorized.reply().errorName(), "org.freedesktop.DBus.Error.AccessDenied");
    }
    auto malformed = serverCall(DesktopPath, Interface, "Screenshot", {QString("invalid")}, &broker_);
    QTRY_VERIFY(malformed.isFinished());
    QCOMPARE(malformed.reply().errorName(), "org.freedesktop.DBus.Error.InvalidArgs");
    QVERIFY(!desktop_->reviewTarget && desktop_->captureCount == 0);
  }

  void targetPolicy_data() {
    QTest::addColumn<QVariantMap>("options");
    QTest::addColumn<int>("expectedReview");
    QTest::addColumn<bool>("valid");
    using Target = Desktop::Target;
    QTest::newRow("desktop review") << QVariantMap{} << int(Target::Desktop) << true;
    QTest::newRow("checked desktop") << QVariantMap{{"permission_store_checked", true}} << -1 << true;
    QTest::newRow("interactive choice") << QVariantMap{{"interactive", true}, {"permission_store_checked", true}}
                                        << int(Target::Choice) << true;
    QTest::newRow("explicit desktop") << QVariantMap{{"interactive", true}, {"target", 1U}} << int(Target::Desktop)
                                      << true;
    QTest::newRow("explicit area") << QVariantMap{{"target", 4U}, {"permission_store_checked", true}}
                                   << int(Target::Area) << true;
    QTest::newRow("unsupported target") << QVariantMap{{"target", 2U}} << -1 << false;
    QTest::newRow("multiple targets") << QVariantMap{{"target", 5U}} << -1 << false;
  }

  void targetPolicy() {
    QFETCH(QVariantMap, options);
    QFETCH(int, expectedReview);
    QFETCH(bool, valid);
    auto pending = call(broker_, "Screenshot", options);
    if (!valid) {
      QTRY_VERIFY(pending.isFinished());
      QCOMPARE(pending.reply().arguments().value(0).toUInt(), 2U);
      QVERIFY(!desktop_->reviewTarget && desktop_->captureCount == 0);
      return;
    }
    QTRY_COMPARE(desktop_->captureCount, 1);
    QVERIFY(!desktop_->reviewTarget);
    QVERIFY(!pending.isFinished());
    QVERIFY(QDir(runtime_.path()).isEmpty());
    QImage source(4, 3, QImage::Format_ARGB32);
    source.fill(Qt::red);
    source.setPixelColor(2, 1, QColor(17, 42, 93, 128));
    const auto expected = expectedReview == static_cast<int>(Desktop::Target::Area) ? source.copy(1, 1, 2, 1) : source;
    desktop_->acquired(source);
    if (expectedReview >= 0) {
      QVERIFY(desktop_->reviewTarget);
      QCOMPARE(int(*desktop_->reviewTarget), expectedReview);
      QCOMPARE(desktop_->reviewedApp, QString("org.example.Test"));
      QCOMPARE(desktop_->previewPixel, QColor(Qt::red));
      desktop_->pick(Qt::green);
      QCoreApplication::processEvents();
      QVERIFY(!pending.isFinished());
      QVERIFY(QDir(runtime_.path()).isEmpty());
      desktop_->share(expected);
      desktop_->share(pixels());
    } else {
      QVERIFY(!desktop_->reviewTarget);
    }
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().signature(), "ua{sv}");
    QCOMPARE(pending.reply().arguments().value(0).toUInt(), 0U);
    const auto uri = results(pending).value("uri");
    QCOMPARE(uri.metaType(), QMetaType::fromType<QString>());
    const QFileInfo png(QUrl(uri.toString()).toLocalFile());
    QVERIFY(png.exists());
    QCOMPARE(QDir(runtime_.path()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size(), 1);
    QCOMPARE(png.dir().path().section('/', 0, -2), runtime_.path());
    const QFileInfo directory(png.absolutePath());
    QVERIFY(!(directory.permissions() & (QFile::ReadGroup | QFile::ReadOther)));
    QCOMPARE(QImage(png.absoluteFilePath()).convertToFormat(QImage::Format_ARGB32), expected);
    QCOMPARE(desktop_->probe->encodes.load(), 1);
    QVERIFY(QFile::remove(png.absoluteFilePath()));
    QVERIFY(QDir().rmdir(png.absolutePath()));
  }

  void pickDisclosesOnlyColor() {
    auto pending = call(broker_, "PickColor", {{"permission_store_checked", true}});
    QTRY_COMPARE(desktop_->captureCount, 1);
    QVERIFY(!desktop_->reviewTarget);
    desktop_->acquired(pixels());
    QCOMPARE(desktop_->reviewTarget, Desktop::Target::Color);
    desktop_->share(pixels());
    QCoreApplication::processEvents();
    QVERIFY(!pending.isFinished());
    QVERIFY(QDir(runtime_.path()).isEmpty());

    desktop_->pick(Qt::green);
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().arguments().value(0).toUInt(), 0U);
    QCOMPARE(results(pending).keys(), QStringList{"color"});
    const auto color = results(pending).value("color").value<QDBusArgument>();
    QCOMPARE(color.currentSignature(), "(ddd)");
    const auto rgb = qdbus_cast<SettingsPortalAccentColor>(color);
    QCOMPARE(rgb.red, 0.0);
    QCOMPARE(rgb.green, 1.0);
    QCOMPARE(rgb.blue, 0.0);
    QCOMPARE(desktop_->probe->encodes.load(), 0);
    QVERIFY(QDir(runtime_.path()).isEmpty());
  }

  void closeCancels_data() {
    QTest::addColumn<bool>("reviewing");
    QTest::addColumn<QVariantMap>("options");
    QTest::newRow("acquisition") << false << QVariantMap{};
    QTest::newRow("review") << true << QVariantMap{};
  }

  void closeCancels() {
    QFETCH(bool, reviewing);
    QFETCH(QVariantMap, options);
    auto pending = call(broker_, "Screenshot", options);
    QTRY_COMPARE(desktop_->captureCount, 1);
    if (reviewing) {
      desktop_->acquired(pixels());
      QVERIFY(desktop_->reviewTarget);
    }
    auto busy = call(broker_, "Screenshot", {}, "/org/freedesktop/portal/desktop/request/test/second");
    QTRY_VERIFY(busy.isFinished());
    QCOMPARE(busy.reply().arguments().value(0).toUInt(), 2U);

    auto unauthorized = serverCall(Handle, "org.freedesktop.impl.portal.Request", "Close");
    QTRY_VERIFY(unauthorized.isFinished());
    QCOMPARE(unauthorized.reply().errorName(), "org.freedesktop.DBus.Error.AccessDenied");
    auto close = serverCall(Handle, "org.freedesktop.impl.portal.Request", "Close", {}, &broker_);
    QTRY_VERIFY(close.isFinished() && pending.isFinished());
    QCOMPARE(close.reply().type(), QDBusMessage::ReplyMessage);
    QCOMPARE(pending.reply().arguments().value(0).toUInt(), 1U);
    QVERIFY(results(pending).isEmpty());
    desktop_->acquired(pixels());
    if (reviewing) {
      desktop_->share(pixels());
      desktop_->endReview(ScreenshotPortal::ReviewOutcome::Failed);
    } else {
      QVERIFY(!desktop_->reviewTarget);
    }
    QCoreApplication::processEvents();
    QVERIFY(QDir(runtime_.path()).isEmpty());
  }

  void reviewEndsWithoutDisclosure_data() {
    QTest::addColumn<uint>("response");
    QTest::addColumn<QVariantMap>("options");
    QTest::newRow("cancel") << 1U << QVariantMap{};
    QTest::newRow("layout failure") << 2U << QVariantMap{};
  }

  void reviewEndsWithoutDisclosure() {
    QFETCH(uint, response);
    QFETCH(QVariantMap, options);
    auto pending = call(broker_, "Screenshot", options);
    QTRY_COMPARE(desktop_->captureCount, 1);
    desktop_->acquired(pixels());
    QVERIFY(desktop_->endReview);
    desktop_->endReview(response == 1 ? ScreenshotPortal::ReviewOutcome::Canceled
                                      : ScreenshotPortal::ReviewOutcome::Failed);
    desktop_->share(pixels());
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().arguments().value(0).toUInt(), response);
    QCOMPARE(desktop_->probe->encodes.load(), 0);
    QVERIFY(results(pending).isEmpty());
    QVERIFY(QDir(runtime_.path()).isEmpty());
  }

  void shutdownDuringAcquisition() {
    auto pending = call(broker_, "Screenshot", {{"permission_store_checked", true}});
    QTRY_COMPARE(desktop_->captureCount, 1);
    desktop_->portal.shutdown();
    desktop_->acquired(pixels());
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().arguments().value(0).toUInt(), 2U);
    QVERIFY(results(pending).isEmpty());
    QTRY_VERIFY(QDir(runtime_.path()).isEmpty());
  }

  static void cancelExport_data() {
    QTest::addColumn<Checkpoint>("gate");
    QTest::addColumn<QString>("reason");
    QTest::newRow("before entry") << Checkpoint::BeforeEncode << QString("close");
    QTest::newRow("encoding") << Checkpoint::Encoding << QString("close");
    QTest::newRow("before delivery") << Checkpoint::Encoded << QString("close");
    QTest::newRow("broker loss") << Checkpoint::Encoding << QString("broker");
    QTest::newRow("layout") << Checkpoint::Encoding << QString("layout");
    QTest::newRow("shutdown") << Checkpoint::Encoding << QString("shutdown");
  }

  void cancelExport() {
    QFETCH(Checkpoint, gate);
    QFETCH(QString, reason);
    const auto probe = desktop_->probe;
    probe->block = gate;
    auto unblock = qScopeGuard([probe] { probe->resume.release(); });
    QSignalSpy retired(&desktop_->portal, &ScreenshotPortal::retired);
    connect(&desktop_->portal, &ScreenshotPortal::retired, this, [probe] { QVERIFY(probe->released.load()); });
    auto pending = call(broker_, "Screenshot", {});
    QTRY_COMPARE(desktop_->captureCount, 1);
    desktop_->acquired(pixels());
    desktop_->share(trackedPixels(probe));
    QTRY_VERIFY(probe->entered.available());
    QCOMPARE(probe->released.load(), gate == Checkpoint::Encoded);
    QList<QDBusPendingCall> closes;
    if (reason == "close") {
      for (int i = 0; i < 2; ++i) {
        closes.append(serverCall(Handle, "org.freedesktop.impl.portal.Request", "Close", {}, &broker_));
      }
    } else if (reason == "broker") {
      QVERIFY(broker_.unregisterService(BrokerName));
    } else if (reason == "layout") {
      auto* screen = QGuiApplication::primaryScreen();
      QVERIFY(screen);
      emit screen->geometryChanged(screen->geometry());
    } else {
      desktop_->portal.shutdown();
      desktop_->portal.shutdown();
    }
    QTRY_VERIFY(probe->cancelling);
    if (reason == "broker") {
      QVERIFY(broker_.registerService(BrokerName));
    }
    auto settings = serverCall(DesktopPath, "org.freedesktop.impl.portal.Settings", "ReadAll", {QStringList{}});
    QTRY_VERIFY(settings.isFinished());
    QCOMPARE(settings.reply().signature(), "a{sa{sv}}");
    auto busy = call(broker_, "Screenshot", {});
    QTRY_VERIFY(busy.isFinished());
    QCOMPARE(busy.reply().arguments().value(0).toUInt(), 2U);
    QVERIFY(desktop_->portal.active());
    QVERIFY(!pending.isFinished());
    QVERIFY(retired.isEmpty());
    for (const auto& close : closes) {
      QVERIFY(!close.isFinished());
    }
    probe->resume.release();
    unblock.dismiss();
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().arguments().value(0).toUInt(), reason == "layout" || reason == "shutdown" ? 2U : 1U);
    QVERIFY(results(pending).isEmpty());
    QVERIFY(probe->released.load());
    QCOMPARE(probe->encodes.load(), gate == Checkpoint::BeforeEncode ? 0 : 1);
    QCOMPARE(retired.size(), 1);
    for (const auto& close : closes) {
      QTRY_VERIFY(close.isFinished());
      QCOMPARE(close.reply().type(), QDBusMessage::ReplyMessage);
    }
    QVERIFY(!desktop_->portal.active());
    QVERIFY(QDir(runtime_.path()).isEmpty());

    if (reason == "close") {
      probe->block.reset();
      auto retry = call(broker_, "Screenshot", {{"permission_store_checked", true}});
      QTRY_COMPARE(desktop_->captureCount, 2);
      desktop_->share(pixels());
      desktop_->acquired(pixels());
      QTRY_VERIFY(retry.isFinished());
      QCOMPARE(retry.reply().arguments().value(0).toUInt(), 0U);
      const QFileInfo file(QUrl(results(retry).value("uri").toString()).toLocalFile());
      QCOMPARE(QImage(file.absoluteFilePath()).pixelColor(0, 0), QColor(Qt::red));
      QVERIFY(QFile::remove(file.absoluteFilePath()));
      QVERIFY(QDir().rmdir(file.absolutePath()));
      QCOMPARE(retired.size(), 2);
    }
  }

  static void shutdownBeforePublicationKeepsNoPng_data() {
    QTest::addColumn<Checkpoint>("boundary");
    QTest::newRow("encoded") << Checkpoint::Ready;
    QTest::newRow("staged") << Checkpoint::Staged;
  }

  void shutdownBeforePublicationKeepsNoPng() {
    QFETCH(Checkpoint, boundary);
    auto pending = call(broker_, "Screenshot", {});
    QTRY_COMPARE(desktop_->captureCount, 1);
    desktop_->probe->publication = [&](Checkpoint point) {
      if (point != boundary) {
        return;
      }
      QVERIFY(!pending.isFinished());
      const auto directories = QDir(runtime_.path()).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
      QCOMPARE(directories.size(), boundary == Checkpoint::Staged ? 1 : 0);
      if (!directories.isEmpty()) {
        QVERIFY(!QFile::exists(QDir(runtime_.path()).filePath(directories.first() + "/Screenshot.png")));
      }
      desktop_->portal.shutdown();
    };
    desktop_->acquired(pixels());
    desktop_->share(pixels());
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().arguments().value(0).toUInt(), 2U);
    QVERIFY(results(pending).isEmpty());
    QVERIFY(QDir(runtime_.path()).isEmpty());
  }

  static void exportFailure_data() {
    QTest::addColumn<bool>("encoding");
    QTest::newRow("null image") << true;
    QTest::newRow("commit failure") << false;
  }

  void exportFailure() {
    QFETCH(bool, encoding);
    auto pending = call(broker_, "Screenshot", {});
    QTRY_COMPARE(desktop_->captureCount, 1);
    desktop_->acquired(pixels());
    if (!encoding) {
      desktop_->probe->publication = [this](Checkpoint point) {
        if (point == Checkpoint::Staged) {
          // Force atomic rename to fail after writing the temporary file.
          const auto dirs = QDir(runtime_.path()).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
          QCOMPARE(dirs.size(), 1);
          QVERIFY(QDir(runtime_.path()).mkdir(dirs.first() + "/Screenshot.png"));
        }
      };
    }
    desktop_->share(encoding ? QImage{} : pixels());
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().arguments().value(0).toUInt(), 2U);
    QVERIFY(results(pending).isEmpty());
    QVERIFY(QDir(runtime_.path()).isEmpty());
  }

  void ownerLossKeepsNoPng_data() {
    QTest::addColumn<QVariantMap>("options");
    QTest::newRow("legacy") << QVariantMap{};
  }

  void ownerLossKeepsNoPng() {
    QFETCH(QVariantMap, options);
    auto pending = call(broker_, "Screenshot", options);
    QTRY_COMPARE(desktop_->captureCount, 1);
    desktop_->acquired(pixels());
    QVERIFY(desktop_->share);
    QVERIFY(broker_.unregisterService(BrokerName));
    desktop_->share(pixels());
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().arguments().value(0).toUInt(), 1U);
    QVERIFY(results(pending).isEmpty());
    desktop_->acquired(pixels());
    QTRY_VERIFY(QDir(runtime_.path()).isEmpty());
    QVERIFY(broker_.registerService(BrokerName));
  }

 private:
  QDBusPendingCall serverCall(const QString& path, const QString& interface, const QString& member,
                              const QVariantList& args = {}, const QDBusConnection* client = nullptr) {
    auto message = QDBusMessage::createMethodCall(BusName, path, interface, member);
    message.setArguments(args);
    return (client ? *client : client_).asyncCall(message);
  }

  QTemporaryDir runtime_;
  QDBusConnection server_ = QDBusConnection::sessionBus();
  QDBusConnection broker_ = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "screenshot-broker");
  QDBusConnection client_ = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "screenshot-client");
  std::unique_ptr<Desktop> desktop_;
};

int main(int argc, char** argv) {
  qputenv("QT_QPA_PLATFORM", "offscreen");
  QGuiApplication app(argc, argv);
  ScreenshotTest test;
  return QTest::qExec(&test, argc, argv);
}
#include "test_screenshot.moc"
