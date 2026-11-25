#include "backend.h"
#include "screenshot.h"
#include "wire.h"

#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

using namespace Portal;

namespace {

constexpr auto Interface = "org.freedesktop.impl.portal.Screenshot";
constexpr auto BrokerName = "org.freedesktop.portal.Desktop";
constexpr auto Handle = "/org/freedesktop/portal/desktop/request/test/first";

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
                          }};

  QString introspect(const QString&) const override { return ScreenshotPortal::introspection(); }
  bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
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
    qDBusRegisterMetaType<SettingsPortalAccentColor>();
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
    desktop_->acquired(pixels());
    if (expectedReview >= 0) {
      QVERIFY(desktop_->reviewTarget);
      QCOMPARE(int(*desktop_->reviewTarget), expectedReview);
      QCOMPARE(desktop_->reviewedApp, QString("org.example.Test"));
      QCOMPARE(desktop_->previewPixel, QColor(Qt::red));
      desktop_->pick(Qt::green);
      QCoreApplication::processEvents();
      QVERIFY(!pending.isFinished());
      QVERIFY(QDir(runtime_.path()).isEmpty());
      desktop_->share(pixels());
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
    QCOMPARE(QImage(png.absoluteFilePath()).pixelColor(0, 0), QColor(Qt::red));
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

  void shutdownBeforePublicationKeepsNoPng_data() {
    QTest::addColumn<bool>("staged");
    QTest::addColumn<QVariantMap>("options");
    QTest::newRow("encoded") << false << QVariantMap{};
    QTest::newRow("staged") << true << QVariantMap{};
  }

  void shutdownBeforePublicationKeepsNoPng() {
    QFETCH(bool, staged);
    QFETCH(QVariantMap, options);
    auto pending = call(broker_, "Screenshot", options);
    QTRY_COMPARE(desktop_->captureCount, 1);
    desktop_->acquired(pixels());
    QVERIFY(desktop_->share);
    desktop_->share(pixels());
    auto* request = desktop_->portal.findChild<QDBusVirtualObject*>();
    QVERIFY(request);
    // Run encoding only. The publication event posted by encoding runs in the next pass.
    QCoreApplication::sendPostedEvents(request, QEvent::MetaCall);
    QVERIFY(!pending.isFinished());
    QVERIFY(QDir(runtime_.path()).isEmpty());
    if (staged) {
      QCoreApplication::sendPostedEvents(request, QEvent::MetaCall);
      const auto directories = QDir(runtime_.path()).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
      QCOMPARE(directories.size(), 1);
      QVERIFY(!QFile::exists(QDir(runtime_.path()).filePath(directories.first() + "/Screenshot.png")));
      QVERIFY(!pending.isFinished());
    }
    desktop_->portal.shutdown();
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

QTEST_GUILESS_MAIN(ScreenshotTest)
#include "test_screenshot.moc"
