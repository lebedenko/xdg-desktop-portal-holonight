#include "access.h"
#include "backend.h"

#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QImage>
#include <QJSValue>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Portal;

namespace {
constexpr auto Access = "org.freedesktop.impl.portal.Access";
constexpr auto Screenshot = "org.freedesktop.impl.portal.Screenshot";
constexpr auto Broker = "org.freedesktop.portal.Desktop";
constexpr auto RequestInterface = "org.freedesktop.impl.portal.Request";
constexpr auto Handle = "/org/freedesktop/portal/desktop/request/test/access";
constexpr auto OtherHandle = "/org/freedesktop/portal/desktop/request/test/other";
constexpr auto Busy = "org.holonight.Portal.Error.Busy";
constexpr auto Failed = "org.freedesktop.DBus.Error.Failed";
constexpr auto Denied = "org.freedesktop.DBus.Error.AccessDenied";

class Dialog final : public AccessDialog {
 public:
  bool show(const QVariantMap& properties, bool modal) override {
    this->properties = properties;
    this->modal = modal;
    return true;
  }
  void clear() override { clearing = true; }
  void close() override { closed = true; }

  QVariantMap properties;
  bool modal = true;
  bool clearing = false;
  bool closed = false;
};

class Desktop final : public QDBusVirtualObject {
 public:
  QPointer<Dialog> dialog;
  int count = 0;
  AccessPortal access{[this] {
    auto next = std::make_unique<Dialog>();
    dialog = next.get();
    ++count;
    return next;
  }};
#ifdef HOLONIGHT_PORTAL_SCREENSHOT
  ScreenshotPortal::ImageResult acquired;
  ScreenshotPortal screenshot{[this](auto callback) { acquired = std::move(callback); }};
#endif

  QString introspect(const QString&) const override { return AccessPortal::introspection(); }

  bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
#ifdef HOLONIGHT_PORTAL_SCREENSHOT
    if (screenshot.handleMessage(message, connection, false, &access)) {
      return true;
    }
    return access.handleMessage(message, connection, false, screenshot.active());
#else
    return access.handleMessage(message, connection, false, false);
#endif
  }
};

QDBusPendingCall call(const QDBusConnection& client, const QString& path, const QString& interface,
                      const QString& member, const QVariantList& args = {}) {
  auto message = QDBusMessage::createMethodCall(BusName, path, interface, member);
  message.setArguments(args);
  return client.asyncCall(message);
}

QDBusPendingCall ask(const QDBusConnection& client, const QVariantMap& options = {}, const QString& handle = Handle) {
  return call(client, DesktopPath, Access, "AccessDialog",
              {QVariant::fromValue(QDBusObjectPath(handle)), QString("org.example.Test"), QString("wayland:test"),
               QString("Title"), QString("Subtitle"), QString("Body"), options});
}
}  // namespace

class AccessTest final : public QObject {
  Q_OBJECT

 private slots:
  void initTestCase() {
    QVERIFY(runtime_.isValid());
    qputenv("XDG_RUNTIME_DIR", runtime_.path().toUtf8());
    QQuickStyle::setStyle("Holonight");
    registerWireTypes();
    QVERIFY(server_.registerService(BusName));
  }

  void init() {
    desktop_ = std::make_unique<Desktop>();
    QVERIFY(server_.registerVirtualObject(DesktopPath, desktop_.get()));
    QVERIFY(broker_.registerService(Broker));
  }

  void cleanup() {
    desktop_.reset();
    server_.unregisterObject(DesktopPath);
    broker_.unregisterService(Broker);
  }

  void brokerOwnsPromptAndClose() {
    auto unauthorized = ask(client_);
    QTRY_VERIFY(unauthorized.isFinished());
    QCOMPARE(unauthorized.reply().errorName(), Denied);

    auto pending = ask(broker_);
    QTRY_VERIFY(desktop_->dialog);
    auto invalid = call(client_, Handle, RequestInterface, "Close");
    QTRY_VERIFY(invalid.isFinished());
    QCOMPARE(invalid.reply().errorName(), Denied);
    auto close = call(broker_, Handle, RequestInterface, "Close");
    QTRY_VERIFY(close.isFinished() && pending.isFinished());
    QCOMPARE(close.reply().type(), QDBusMessage::ReplyMessage);
    QCOMPARE(pending.reply().arguments().value(0), QVariant(1U));
  }

  void cardSubmitsChoiceDefaultsInOrder() {
    const QVariantList choices{
        QVariantMap{{"label", "Remember"}, {"values", QVariantList{}}, {"selected", 0}, {"checked", true}},
        QVariantMap{{"label", "Mode"},
                    {"values",
                     QVariantList{QVariantMap{{"id", "a"}, {"label", "A"}}, QVariantMap{{"id", "b"}, {"label", "B"}}}},
                    {"selected", 1},
                    {"checked", false}}};
    QQmlEngine engine;
    QQmlComponent component(&engine, QUrl("qrc:/qt/qml/HolonightPortal/AccessCard.qml"));
    std::unique_ptr<QObject> card(component.createWithInitialProperties({{"heading", "Title"},
                                                                         {"subtitle", ""},
                                                                         {"body", ""},
                                                                         {"denyLabel", "Deny"},
                                                                         {"grantLabel", "Approve"},
                                                                         {"iconName", ""},
                                                                         {"choices", choices}}));
    QVERIFY2(card, qPrintable(component.errorString()));
    QSignalSpy approved(card.get(), SIGNAL(approved(QVariant)));
    QVERIFY(approved.isValid());
    QObject* allow = nullptr;
    for (auto* item : card->findChildren<QQuickItem*>()) {
      if (item->property("text").toString() == "Approve") {
        allow = item;
        break;
      }
    }
    QVERIFY(allow);
    QVERIFY(QMetaObject::invokeMethod(allow, "clicked"));
    QCOMPARE(approved.size(), 1);
    const auto argument = approved.at(0).at(0);
    const auto selection = argument.metaType() == QMetaType::fromType<QJSValue>()
                               ? argument.value<QJSValue>().toVariant().toList()
                               : argument.toList();
    QCOMPARE(selection, QVariantList({"true", "b"}));
  }

  void choiceResultsWaitForPresentation() {
    const Choices choices{{"remember", "Remember", {}, "true"}, {"mode", "Mode", {{"a", "A"}, {"b", "B"}}, "b"}};
    auto pending = ask(broker_, {{"choices", QVariant::fromValue(choices)},
                                 {"modal", false},
                                 {"deny_label", "Refuse"},
                                 {"grant_label", "Grant"},
                                 {"icon", "test-symbolic"}});
    QTRY_VERIFY(desktop_->dialog);
    auto& dialog = *desktop_->dialog;
    QVERIFY(!dialog.modal);
    QCOMPARE(dialog.properties.value("heading").toString(), "Title");
    QCOMPARE(dialog.properties.value("subtitle").toString(), "Subtitle");
    QCOMPARE(dialog.properties.value("body").toString(), "Body");
    QCOMPARE(dialog.properties.value("denyLabel").toString(), "Refuse");
    QCOMPARE(dialog.properties.value("grantLabel").toString(), "Grant");
    QCOMPARE(dialog.properties.value("iconName").toString(), "test-symbolic");
    const auto properties = dialog.properties.value("choices").toList();
    QCOMPARE(properties.size(), 2);
    QVERIFY(properties[0].toMap().value("checked").toBool());
    QCOMPARE(properties[1].toMap().value("selected").toInt(), 1);

    const Pairs selection{{"remember", "false"}, {"mode", "a"}};
    dialog.allow(selection);
    QVERIFY(dialog.clearing);
    auto overlap = ask(broker_, {}, OtherHandle);
    QTRY_VERIFY(overlap.isFinished());
    QCOMPARE(overlap.reply().errorName(), Busy);
    QVERIFY(!pending.isFinished());

    dialog.presented();
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().signature(), "ua{sv}");
    QCOMPARE(pending.reply().arguments().value(0), QVariant(0U));
    const auto results = decode<QVariantMap>(pending.reply().arguments().value(1));
    QCOMPARE(decode<Pairs>(results.value("choices")), selection);
    QVERIFY(!desktop_->access.matchCapture(client_.baseService(), Handle));
    QVERIFY(!desktop_->access.matchCapture(broker_.baseService(), OtherHandle));
    QTRY_VERIFY_WITH_TIMEOUT(!desktop_->dialog, 6500);
    auto again = ask(broker_);
    QTRY_COMPARE(desktop_->count, 2);
    QVERIFY(!again.isFinished());
  }

  void presentationFailureDoesNotAllow_data() {
    QTest::addColumn<bool>("timeout");
    QTest::newRow("discarded") << false;
    QTest::newRow("timeout") << true;
  }

  void presentationFailureDoesNotAllow() {
    QFETCH(bool, timeout);
    auto pending = ask(broker_);
    QTRY_VERIFY(desktop_->dialog);
    desktop_->dialog->allow({});
    if (!timeout) {
      desktop_->dialog->failed("The compositor discarded the update.");
    }
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().errorName(), Failed);
    QTRY_VERIFY(!desktop_->dialog);
  }

  void ownerLossClosesPendingPrompt() {
    auto pending = ask(broker_);
    QTRY_VERIFY(desktop_->dialog);
    desktop_->dialog->allow({});
    QVERIFY(broker_.unregisterService(Broker));
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().errorName(), Failed);
    QTRY_VERIFY(!desktop_->dialog);
  }

  void rejectReturnsStandardResponses_data() {
    QTest::addColumn<uint>("response");
    QTest::newRow("escape") << 1U;
    QTest::newRow("deny") << 2U;
  }

  void rejectReturnsStandardResponses() {
    QFETCH(uint, response);
    auto pending = ask(broker_);
    QTRY_VERIFY(desktop_->dialog);
    desktop_->dialog->reject(response);
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().arguments().value(0), QVariant(response));
    QTRY_VERIFY(!desktop_->dialog);
  }

#ifdef HOLONIGHT_PORTAL_SCREENSHOT
  void screenshotReusesHandleAndRetiresSurface_data() {
    QTest::addColumn<uint>("response");
    QTest::newRow("captured") << 0U;
    QTest::newRow("close") << 1U;
    QTest::newRow("acquisition failure") << 2U;
  }

  void screenshotReusesHandleAndRetiresSurface() {
    QFETCH(uint, response);
    auto screenshot = [&] {
      return call(broker_, DesktopPath, Screenshot, "Screenshot",
                  {QVariant::fromValue(QDBusObjectPath(Handle)), QString("org.example.Test"), QString(), QVariantMap {
                     { "permission_store_checked",
                       true }
                   }});
    };
    auto pending = ask(broker_);
    QTRY_VERIFY(desktop_->dialog);
    auto visible = screenshot();
    QTRY_VERIFY(visible.isFinished());
    QCOMPARE(visible.reply().errorName(), Busy);
    desktop_->dialog->allow({});
    auto clearing = screenshot();
    QTRY_VERIFY(clearing.isFinished());
    QCOMPARE(clearing.reply().errorName(), Busy);

    desktop_->dialog->presented();
    QTRY_VERIFY(pending.isFinished());
    QCOMPARE(pending.reply().arguments().value(0), QVariant(0U));
    auto capture = screenshot();
    QTRY_VERIFY(desktop_->acquired);
    QVERIFY(desktop_->dialog && !desktop_->dialog->closed);
    if (response == 1) {
      auto close = call(broker_, Handle, RequestInterface, "Close");
      QTRY_VERIFY(close.isFinished());
      QCOMPARE(close.reply().type(), QDBusMessage::ReplyMessage);
    } else if (response == 2) {
      desktop_->acquired(QImage{});
    } else {
      QImage image(1, 1, QImage::Format_RGB32);
      image.fill(Qt::red);
      desktop_->acquired(image);
    }
    QTRY_VERIFY(capture.isFinished());
    QCOMPARE(capture.reply().arguments().value(0), QVariant(response));
    QTRY_VERIFY(!desktop_->dialog);
  }
#endif

 private:
  QTemporaryDir runtime_;
  QDBusConnection server_ = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "access-server");
  QDBusConnection broker_ = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "access-broker");
  QDBusConnection client_ = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "access-client");
  std::unique_ptr<Desktop> desktop_;
};

QTEST_MAIN(AccessTest)
#include "test_access.moc"
