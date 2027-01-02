#include "presenter.h"
#include "wayland_parent.h"

#include <QAbstractItemModelTester>
#include <QBuffer>
#include <QDBusObjectPath>
#include <QDBusPendingReply>
#include <QDir>
#include <QFile>
#include <QIcon>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <fcntl.h>
#include <unistd.h>

using namespace Portal;

// Exercise the transition even when the isolated decoder is unavailable in CI.
struct PreviewServiceTestAccess {
  static void publishImage(PreviewService& preview) {
    preview.display_image_ = QImage(12, 8, QImage::Format_RGB32);
    preview.display_image_.fill(Qt::blue);
    emit preview.changed();
  }
};

namespace {
constexpr auto Broker = "org.freedesktop.portal.Desktop";
constexpr auto Interface = "org.freedesktop.impl.portal.AppChooser";
const QVariantMap mime{{"content_type", "text/plain"}};
const QStringList offered{"missing", "editor", "viewer.desktop", "editor"};
QString config;

QList<QQuickItem*> visualChildren(QQuickItem* root, const QString& name) {
  QList<QQuickItem*> matches;
  for (auto* child : root->childItems()) {
    if (child->objectName() == name) {
      matches.append(child);
    }
    matches.append(visualChildren(child, name));
  }
  return matches;
}

class RecordingPresenter : public Presenter {
 public:
  QList<AppChooser*> dialogs;
  Options options;
  bool show(Controller* /*controller*/, const Options& /*options*/) override { return false; }
  void close(Controller* /*controller*/) override {}
  bool show(AppChooser* chooser, const Options& settings) override {
    dialogs.append(chooser);
    options = settings;
    return true;
  }
  void close(AppChooser* chooser) override { dialogs.removeAll(chooser); }
};

QDBusPendingCall call(const QDBusConnection& bus, const QString& method, const QVariantList& args,
                      const QString& interface = Interface) {
  auto message = QDBusMessage::createMethodCall(BusName, DesktopPath, interface, method);
  message.setArguments(args);
  return bus.asyncCall(message);
}

QDBusPendingCall choose(const QDBusConnection& bus, const QString& handle, const QVariantMap& options = {}) {
  return call(bus, "ChooseApplication",
              {QVariant::fromValue(QDBusObjectPath(handle)), "test.app", "wayland:test", offered, options});
}

void writeFixture(const QString& path, const QByteArray& content) {
  QFile file(path);
  QVERIFY(file.open(QIODevice::WriteOnly));
  QCOMPARE(file.write(content), content.size());
}
}  // namespace

// QtTest discovers these non-static slots by name.
// NOLINTBEGIN(readability-convert-member-functions-to-static)
class AppChooserTests : public QObject {
  Q_OBJECT
  QByteArray appearance_;
 private slots:
  void initTestCase() {
    const auto apps = qEnvironmentVariable("XDG_DATA_HOME") + "/applications/";
    QVERIFY(QDir().mkpath(apps));
    const auto system = qEnvironmentVariable("XDG_DATA_DIRS");
    QVERIFY(QDir().mkpath(system));
    QVERIFY(QFile::link("/usr/share/mime", system + "/mime"));
    QVERIFY(QDir().mkpath(config + "/holonight"));
    QFile fixture(QFINDTESTDATA("appearance.toml"));
    QVERIFY(fixture.open(QIODevice::ReadOnly));
    appearance_ = fixture.readAll();
    writeFixture(config + "/holonight/appearance.toml", appearance_);
    QImage icon(24, 24, QImage::Format_RGB32);
    icon.fill(Qt::blue);
    const auto iconPath = apps + "editor.png";
    QVERIFY(icon.save(iconPath));
    const auto theme = system + "/icons/HoloNight";
    QVERIFY(QDir().mkpath(theme + "/apps"));
    writeFixture(theme + "/index.theme",
                 "[Icon Theme]\nName=HoloNight\nDirectories=apps\n[apps]\nSize=24\nType=Fixed\n");
    QVERIFY(icon.save(theme + "/apps/holonight-shell.png"));
    QVERIFY(icon.save(theme + "/apps/window-close.png"));
    QVERIFY(icon.save(theme + "/apps/application-x-generic.png"));
    writeFixture(theme + "/apps/text-plain.svg",
                 "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24'>"
                 "<style id='current-color-scheme'>.ColorScheme-Text{color:#111111}</style>"
                 "<rect class='ColorScheme-Text' fill='currentColor' width='24' height='24'/>"
                 "</svg>");
    QImage rectangle(24, 12, QImage::Format_RGB32);
    rectangle.fill(Qt::red);
    QVERIFY(rectangle.save(theme + "/apps/text-markdown.png"));
    QVERIFY(rectangle.save(theme + "/apps/image-png.png"));
    QIcon::setThemeSearchPaths({system + "/icons"});
    QIcon::setThemeName("HoloNight");
    writeFixture(apps + "editor.desktop",
                 "[Desktop Entry]\nType=Application\nName=Editor\nComment=Write "
                 "notes\nExec=/bin/true\nIcon=" +
                     iconPath.toUtf8() + "\nMimeType=text/plain;\n");
    writeFixture(apps + "viewer.desktop",
                 "[Desktop Entry]\nType=Application\nName=Viewer\nExec=/bin/true\nMimeType=text/plain;\n");
    writeFixture(config + "/mimeapps.list",
                 "[Default Applications]\ntext/plain=editor.desktop;\n[Added "
                 "Associations]\ntext/plain=editor.desktop;viewer.desktop;\n");
  }

  void introspectionAndInvalidCalls() {
    RecordingPresenter presenter;
    Backend backend(QDBusConnection::sessionBus(), &presenter);
    QVERIFY(backend.start());
    auto broker = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "invalid-broker");
    QVERIFY(broker.registerService(Broker));
    const auto other = QDBusConnection::sessionBus();
    QDBusPendingReply<QString> xml(call(broker, "Introspect", {}, "org.freedesktop.DBus.Introspectable"));
    QTRY_VERIFY(xml.isFinished());
    QVERIFY(xml.value().contains("ChooseApplication"));
    QVERIFY(xml.value().contains("UpdateChoices"));
    QDBusPendingReply<QDBusVariant> version(
        call(broker, "Get", {Interface, "version"}, "org.freedesktop.DBus.Properties"));
    QTRY_VERIFY(version.isFinished());
    QCOMPARE(version.value().variant().toUInt(), 2U);
    auto denied = choose(other, "/test/denied");
    QTRY_VERIFY(denied.isFinished());
    QCOMPARE(denied.error().type(), QDBusError::AccessDenied);
    auto invalid = call(broker, "ChooseApplication", {"bad"});
    QTRY_VERIFY(invalid.isFinished());
    QCOMPARE(invalid.error().type(), QDBusError::InvalidArgs);
    auto badOption = choose(broker, "/test/bad", {{"modal", "yes"}});
    QTRY_VERIFY(badOption.isFinished());
    QCOMPARE(badOption.error().type(), QDBusError::InvalidArgs);
    QVERIFY(presenter.dialogs.isEmpty());
    QVERIFY(broker.unregisterService(Broker));
    QDBusConnection::disconnectFromBus("invalid-broker");
  }

  void busLifecycle() {
    RecordingPresenter presenter;
    Backend backend(QDBusConnection::sessionBus(), &presenter);
    QVERIFY(backend.start());
    auto broker = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "app-broker");
    QVERIFY(broker.registerService(Broker));
    const auto other = QDBusConnection::sessionBus();
    QDBusPendingReply<uint, QVariantMap> first(choose(broker, "/test/one"));
    QTRY_VERIFY(presenter.dialogs.size() == 1 && presenter.dialogs.first()->canOpen());
    QVERIFY(presenter.options.modal);
    QCOMPARE(presenter.options.parent, "wayland:test");
    QDBusPendingReply<uint, QVariantMap> second(choose(broker, "/test/two", {{"modal", false}}));
    QTRY_COMPARE(presenter.dialogs.size(), 2);
    QVERIFY(!presenter.options.modal);
    QDBusPendingReply<uint, QVariantMap> duplicate(choose(broker, "/test/one"));
    QTRY_VERIFY(duplicate.isFinished());
    QCOMPARE(duplicate.value(), 2U);
    const QVariantList update{QVariant::fromValue(QDBusObjectPath("/test/one")), QStringList{"viewer.desktop"}};
    auto deniedUpdate = call(other, "UpdateChoices", update);
    QTRY_VERIFY(deniedUpdate.isFinished());
    QCOMPARE(deniedUpdate.error().type(), QDBusError::AccessDenied);
    auto* dialog = presenter.dialogs.first();
    QVERIFY(dialog->selected() != "viewer.desktop");
    auto changed = call(broker, "UpdateChoices", update);
    QTRY_VERIFY(changed.isFinished());
    QVERIFY(!changed.isError());
    QVERIFY(dialog->selected().isEmpty());
    QTRY_COMPARE(dialog->visibleCount(), 1);
    dialog->select("viewer.desktop");
    dialog->open(false);
    dialog->finish(1, "new-token");
    QTRY_VERIFY(first.isFinished());
    QCOMPARE(first.value(), 0U);
    QCOMPARE(first.argumentAt<1>().value("choice").toString(), "viewer.desktop");
    QCOMPARE(first.argumentAt<1>().value("activation_token").toString(), "new-token");
    QVERIFY(!second.isFinished());
    auto close = broker.asyncCall(
        QDBusMessage::createMethodCall(BusName, "/test/two", "org.freedesktop.impl.portal.Request", "Close"));
    QTRY_VERIFY(close.isFinished());
    QTRY_VERIFY(second.isFinished());
    QCOMPARE(second.value(), 1U);
    QVERIFY(second.argumentAt<1>().isEmpty());
    QDBusPendingReply<uint, QVariantMap> lost(choose(broker, "/test/lost"));
    QTRY_COMPARE(backend.activeRequests(), 1);
    QVERIFY(broker.unregisterService(Broker));
    QTRY_VERIFY(lost.isFinished());
    QCOMPARE(lost.value(), 1U);
    QVERIFY(broker.registerService(Broker));
    QDBusPendingReply<uint, QVariantMap> stopped(choose(broker, "/test/stop"));
    QTRY_COMPARE(backend.activeRequests(), 1);
    backend.shutdown();
    QTRY_VERIFY(stopped.isFinished());
    QCOMPARE(stopped.value(), 2U);
    QVERIFY(stopped.argumentAt<1>().isEmpty());
    QVERIFY(presenter.dialogs.isEmpty());
    QDBusConnection::disconnectFromBus("app-broker");
  }

  void earlyUpdates_data() {
    QTest::addColumn<QStringList>("latest");
    QTest::addColumn<QString>("last");
    QTest::addColumn<QString>("expected");
    QTest::newRow("default") << offered << QString{} << QString("editor");
    QTest::newRow("last") << offered << QString("viewer.desktop") << QString("viewer.desktop");
    QTest::newRow("grouped") << QStringList{"missing", "viewer.desktop"} << QString("editor")
                             << QString("viewer.desktop");
    QTest::newRow("empty") << QStringList{} << QString("editor") << QString{};
  }

  void earlyUpdates() {
    QFETCH(QStringList, latest);
    QFETCH(QString, last);
    QFETCH(QString, expected);
    auto options = mime;
    options.insert("last_choice", last);
    auto release = std::make_shared<QSemaphore>();
    auto unblock = qScopeGuard([release] { release->release(2); });
    AppChooser early(offered, options, {}, [release] { release->acquire(); });
    QSignalSpy rows(&early, &AppChooser::rowsChanged);
    if (!last.isEmpty()) {
      early.update({"obsolete"});
    }
    early.update(latest);
    QVERIFY(!early.canOpen());
    release->release(2);
    QTRY_COMPARE(rows.size(), 1);
    QCOMPARE(early.selected(), expected);
    QCOMPARE(early.canOpen(), !expected.isEmpty());

    AppChooser late(latest, options, {});
    QSignalSpy committed(&late, &AppChooser::rowsChanged);
    QTRY_COMPARE(committed.size(), 1);
    late.update(latest);
    QTRY_COMPARE(committed.size(), 2);
    QCOMPARE(late.selected(), early.selected());
    QCOMPARE(late.canOpen(), early.canOpen());

    early.filter("missing", 0);
    QCOMPARE(early.selected(), expected);
    QVERIFY(!early.canOpen());
    early.filter({}, 0);
    QCOMPARE(early.canOpen(), !expected.isEmpty());
    rows.clear();
    early.update({"replacement"});
    release->release();
    QTRY_COMPARE(rows.size(), 1);
    QVERIFY(early.selected().isEmpty());
    QVERIFY(!early.canOpen());
  }

  void delayedDiscovery() {
    RecordingPresenter presenter;
    Backend backend(QDBusConnection::sessionBus(), &presenter);
    QVERIFY(backend.start());
    auto started = std::make_shared<std::atomic_int>(0);
    auto release = std::make_shared<QSemaphore>();
    auto unblock = qScopeGuard([release] { release->release(3); });
    const auto gate = [started, release] {
      ++*started;
      release->acquire();
    };
    AppChooser chooser(offered, mime, {}, gate);
    QSignalSpy updates(&chooser, &AppChooser::rowsChanged);
    QTRY_COMPARE(started->load(), 1);
    chooser.update({"obsolete"});
    chooser.update({"latest"});
    QVERIFY(!chooser.canOpen());
    auto settings =
        call(QDBusConnection::sessionBus(), "ReadAll", {QStringList{"*"}}, "org.freedesktop.impl.portal.Settings");
    QTRY_VERIFY(settings.isFinished());
    QVERIFY(!settings.isError());
    QCOMPARE(started->load(), 1);
    release->release();
    QTRY_COMPARE(started->load(), 2);
    QCOMPARE(updates.size(), 0);
    QVERIFY(chooser.selected().isEmpty());
    release->release();
    QTRY_COMPARE(updates.size(), 1);
    QCOMPARE(chooser.visibleCount(), 1);
    QCOMPARE(chooser.selected(), "latest");
    QCOMPARE(chooser.applications()->index(0, 0).data(ApplicationListModel::AppId).toString(), "latest");
    {
      AppChooser cancelled(offered, mime, {}, gate);
      QSignalSpy replies(&cancelled, &AppChooser::completed);
      QTRY_COMPARE(started->load(), 3);
      cancelled.cancel();
      QVERIFY(cancelled.selected().isEmpty());
      QCOMPARE(replies.size(), 1);
      QCOMPARE(replies.first().first().toUInt(), 1U);
    }
    release->release();
  }

  void applicationModel() {
    ApplicationListModel model;
    QAbstractItemModelTester tester(&model);
    const ApplicationRecord other{.appId = "x", .name = "Example", .description = {}, .icon = {}};
    const ApplicationRecord recommended{
        .appId = "y",
        .name = "Viewer",
        .description = "Notes",
        .icon = {},
        .recommended = true,
        .isDefault = true,
        .resolved = true,
    };
    model.replace({other, recommended, other});
    QCOMPARE(model.rowCount(), 2);
    QCOMPARE(model.rowFor("x"), 1);
    QCOMPARE(model.at(0)->appId, "y");
    QVERIFY(model.index(0, 0).data(ApplicationListModel::LastInGroup).toBool());
    QVERIFY(model.index(1, 0).data(ApplicationListModel::FirstInGroup).toBool());
    QVERIFY(model.filter("NOTES", ApplicationGroup::All));
    QCOMPARE(model.rowFor("x"), -1);
    QCOMPARE(model.rowFor("y"), 0);
    QVERIFY(model.filter({}, ApplicationGroup::Other));
    QCOMPARE(model.rowCount(), 1);
    QVERIFY(!model.at(0)->resolved);
    model.replace({recommended});
    QCOMPARE(model.rowCount(), 0);
  }

  void groupingAndSearch() {
    AppChooser chooser(offered, mime, {});
    QTRY_COMPARE(chooser.visibleCount(), 3);
    QCOMPARE(chooser.selected(), "editor");
    QVERIFY(chooser.applications()->index(0, 0).data(ApplicationListModel::IsDefault).toBool());
    QVERIFY(chooser.canPersist());
    chooser.filter("NOTES", 1);
    QCOMPARE(chooser.visibleCount(), 1);
    chooser.filter("missing", 2);
    QVERIFY(!chooser.canOpen());
    chooser.select("missing");
    QVERIFY(chooser.canOpen());
    QVERIFY(!chooser.canPersist());
    chooser.filter("desktop", 0);
    QCOMPARE(chooser.visibleCount(), 1);
    chooser.update({"missing", "viewer.desktop"});
    QCOMPARE(chooser.selected(), "missing");
    chooser.update({"viewer.desktop"});
    QVERIFY(chooser.selected().isEmpty());
    chooser.select("editor");
    QVERIFY(!chooser.canOpen());
    AppChooser last(offered, {{"last_choice", "viewer.desktop"}, {"content_type", "x-scheme-handler/https"}}, {});
    QTRY_COMPARE(last.selected(), "viewer.desktop");
    QVERIFY(!last.canPersist());
  }

  void fileIcons_data() {
    QTest::addColumn<QVariantMap>("options");
    QTest::addColumn<QString>("first");
    QTest::addColumn<QColor>("color");
    QTest::newRow("markdown") << QVariantMap{{"filename", "readme.md"}} << QString("text-markdown") << QColor(Qt::red);
    QTest::newRow("mime-only") << QVariantMap{{"content_type", "text/markdown"}} << QString("text-markdown")
                               << QColor(Qt::red);
    QTest::newRow("remote") << QVariantMap{{"uri", "https://example.org/readme.md"}} << QString("text-markdown")
                            << QColor(Qt::red);
    QTest::newRow("unknown") << QVariantMap{{"filename", "file.unknown"}} << QString("application-x-generic")
                             << QColor(Qt::blue);
    QTest::newRow("mime-first") << QVariantMap{{"filename", "readme.md"}, {"content_type", "image/png"}}
                                << QString("image-png") << QColor(Qt::red);
    const auto broken = config + "/broken.png";
    writeFixture(broken, QByteArray::fromHex("89504e470d0a1a0a"));
    QTest::newRow("broken") << QVariantMap{{"uri", QUrl::fromLocalFile(broken).toString()}} << QString("image-png")
                            << QColor(Qt::red);
  }

  void fileIcons() {
    QFETCH(QVariantMap, options);
    QFETCH(QString, first);
    QFETCH(QColor, color);
    AppChooser chooser(offered, options, HolonightFileBrowser::defaultImageRuntimeOptions());
    const auto chain = chooser.details().value("iconName").toString().split('/');
    QCOMPARE(chain.first(), first);
    QCOMPARE(chain.last(), "application-x-generic");
    QCOMPARE(chain.count("application-x-generic"), 1);
    if (options.contains("filename") && options.contains("content_type")) {
      QVERIFY(chain.contains("text-markdown"));
    }
    QWindow* window = nullptr;
    QmlPresenter presenter([&](QWindow* created, const QString& parent) {
      window = created;
      return new WaylandParent(created, parent, created);
    });
    QVERIFY(presenter.show(&chooser, {}));
    auto* icon = window->findChild<QQuickItem*>("appFileIcon");
    auto* fallback = window->findChild<QQuickItem*>("appFallbackIcon");
    auto* preview = window->findChild<QQuickItem*>("appPreviewImage");
    QVERIFY(icon && fallback && preview);
    if (options.value("uri").toString().startsWith("file:")) {
      QTRY_VERIFY(chooser.preview()->hasEntry());
      QTRY_VERIFY(!chooser.preview()->busy());
      QVERIFY(chooser.preview()->previewErrorKind() != PreviewService::PreviewErrorKind::None);
      QCOMPARE(chooser.preview()->iconName(), chain.join('/'));
    }
    for (const auto width : {1040, 360}) {
      window->resize(width, 740);
      QTRY_VERIFY(icon->isVisible());
      const auto* area = icon->parentItem();
      QTRY_VERIFY(width > 740 ? area->height() > 120 : area->height() == 120);
      QVERIFY(!fallback->isVisible());
      QVERIFY(!preview->isVisible());
      const int extent = qFloor(qMin(area->width(), area->height()));
      QTRY_COMPARE(icon->size(), QSizeF(extent, extent));
      const auto centerInArea = icon->position() + QPointF(extent / 2.0, extent / 2.0);
      QVERIFY(QLineF(centerInArea, QPointF(area->width() / 2, area->height() / 2)).length() <= 1);
      QCOMPARE(icon->property("sourceSize").toSize(), QSize(extent, extent));
      const auto grab = icon->grabToImage();
      QVERIFY(grab);
      QTRY_VERIFY(!grab->image().isNull());
      const auto image = grab->image();
      const auto center = image.rect().center();
      QCOMPARE(image.pixelColor(center), color);
      const int halfWidth = image.width() / 2;
      const int halfHeight = color == Qt::red ? halfWidth / 2 : halfWidth;
      for (const auto sign : {-1, 1}) {
        QCOMPARE(image.pixelColor(center + QPoint(sign * (halfWidth - 2), sign * (halfHeight - 2))), color);
        if (halfHeight + 2 < image.height() / 2) {
          QVERIFY(image.pixelColor(center + QPoint(0, sign * (halfHeight + 2))) != color);
        }
      }
    }
    PreviewServiceTestAccess::publishImage(*chooser.preview());
    QTRY_VERIFY(preview->isVisible());
    QVERIFY(!icon->isVisible());
    QVERIFY(!fallback->isVisible());
    presenter.close(&chooser);
  }

  void missingFileIcon() {
    const auto paths = QIcon::themeSearchPaths();
    const auto restore = qScopeGuard([&] { QIcon::setThemeSearchPaths(paths); });
    QIcon::setThemeSearchPaths({config});
    AppChooser chooser(offered, {}, {});
    QWindow* window = nullptr;
    QmlPresenter presenter([&](QWindow* created, const QString& parent) {
      window = created;
      return new WaylandParent(created, parent, created);
    });
    QVERIFY(presenter.show(&chooser, {}));
    auto* icon = window->findChild<QQuickItem*>("appFileIcon");
    auto* fallback = window->findChild<QQuickItem*>("appFallbackIcon");
    QVERIFY(icon && fallback);
    QTRY_VERIFY(fallback->isVisible());
    QVERIFY(!icon->isVisible());
    const auto dark = fallback->property("normalColor").value<QColor>();
    for (const auto width : {1040, 360}) {
      window->resize(width, 740);
      QTRY_VERIFY(width > 740 ? icon->height() > 120 : icon->height() == 120);
      const int extent = qFloor(qMin(icon->width(), icon->height()));
      QTRY_COMPARE(fallback->size(), QSizeF(extent, extent));
      QCOMPARE(fallback->position(), icon->position());
      const auto grab = fallback->grabToImage();
      QVERIFY(grab);
      QTRY_VERIFY(!grab->image().isNull());
      const auto image = grab->image();
      QCOMPARE(image.pixelColor(image.width() / 2, image.height() / 8),
               fallback->property("normalColor").value<QColor>());
      if (width == 1040) {
        writeFixture(config + "/holonight/appearance.toml",
                     QByteArray(appearance_).replace("holonight-dark", "holonight-light"));
        QTRY_VERIFY(fallback->property("normalColor").value<QColor>() != dark);
      }
    }
    writeFixture(config + "/holonight/appearance.toml", appearance_);
    QTRY_COMPARE(fallback->property("normalColor").value<QColor>(), dark);
    presenter.close(&chooser);
  }

  void preview() {
    for (const auto& uri :
         {"", "https://example.org/image.png", "file://server/image.png", "file:///no/such/file", "file:///tmp"}) {
      AppChooser chooser(offered, {{"filename", "image.png"}, {"uri", uri}}, {});
      QCOMPARE(chooser.details().value("name").toString(), "image.png");
      QVERIFY(!chooser.preview()->hasEntry());
    }
    const auto path = config.toUtf8() + "/image-\xff.png";
    QByteArray bytes;
    QBuffer buffer(&bytes);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QImage image(12, 8, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(&buffer, "PNG"));
    // The fixture needs a native filename that cannot round-trip through QString.
    const auto descriptor =
        ::open(path.constData(), O_WRONLY | O_CREAT, 0600);  // NOLINT(cppcoreguidelines-pro-type-vararg)
    QVERIFY(descriptor >= 0);
    QCOMPARE(::write(descriptor, bytes.constData(), bytes.size()), bytes.size());
    ::close(descriptor);
    AppChooser chooser(offered, {{"uri", QString::fromLatin1("file://" + path.toPercentEncoding("/"))}},
                       HolonightFileBrowser::defaultImageRuntimeOptions());
    chooser.preview()->setRequestedSize(PreviewService::PreviewConsumer::Pane, QSize(160, 160));
    QTRY_VERIFY(chooser.preview()->hasEntry());
    QVERIFY(chooser.preview()->iconName().startsWith("image-png/"));
    QTRY_VERIFY(!chooser.preview()->busy());
    if (chooser.preview()->hasImage()) {
      QCOMPARE(chooser.preview()->sourcePixelSize(), QSize(12, 8));
    } else {
      // The portable container has no systemd user manager for the isolated decoder.
      const auto error = chooser.preview()->previewErrorKind();
      QVERIFY2(error == PreviewService::PreviewErrorKind::RuntimeUnavailable ||
                   error == PreviewService::PreviewErrorKind::CleanupFailure,
               qPrintable(chooser.preview()->previewErrorMessage()));
      QCOMPARE(chooser.preview()->name(), QString::fromUtf8("image-\xff.png"));
    }
    QVERIFY(chooser.details().contains("size"));
    QVERIFY(chooser.details().contains("modified"));
  }

  void boundedDelegates() {
    for (int count : {10, 100, 1000}) {
      QStringList ids;
      for (int i = 0; i < count; ++i) {
        ids.append("unknown" + QString::number(i));
      }
      AppChooser chooser(ids, {}, {});
      QWindow* window = nullptr;
      QmlPresenter presenter([&](QWindow* created, const QString& parent) {
        window = created;
        return new WaylandParent(created, parent, created);
      });
      QVERIFY(presenter.show(&chooser, {}));
      QTRY_VERIFY(window && window->isVisible());
      auto* list = window->findChild<QQuickItem*>("appList");
      QVERIFY(list);
      QTRY_COMPARE(list->property("count").toInt(), count);
      for (int repeat = 0; repeat < 3; ++repeat) {
        chooser.filter("9", 0);
        QTRY_COMPARE(list->property("count").toInt(), chooser.visibleCount());
        chooser.filter({}, 0);
        QTRY_COMPARE(list->property("count").toInt(), count);
        QTest::qWait(1);
        const auto live = visualChildren(list, "appRow").size();
        QVERIFY(live > 0 && live < 50);
      }
      chooser.cancel();
      presenter.close(&chooser);
    }
  }

 private:
  static void verifyLayout(QWindow* window) {
    auto* search = window->findChild<QQuickItem*>("appSearch");
    auto* list = window->findChild<QQuickItem*>("appList");
    auto* always = window->findChild<QQuickItem*>("alwaysUse");
    auto* open = window->findChild<QQuickItem*>("openApp");
    auto* body = window->findChild<QQuickItem*>("appContent");
    auto* preview = window->findChild<QQuickItem*>("appPreview");
    auto* header = window->findChild<QQuickItem*>("appHeaderIcon");
    QVERIFY(search && list && always && open && body && preview && header);
    auto* close = window->findChild<QQuickItem*>("appClose");
    QVERIFY(close);
    const auto right = [](QQuickItem* item) { return item->mapToScene({item->width(), 0}).x(); };
    QTRY_COMPARE(visualChildren(list, "appRow").size(), 3);
    for (auto* section : visualChildren(list, "appSection")) {
      QVERIFY(section->property("effectiveRadius").toReal() > 0);
    }
    for (auto* row : visualChildren(list, "appRow")) {
      const bool hasDivider = !row->parentItem()->parentItem()->property("lastInGroup").toBool() &&
                              !row->property("keyboardCursor").toBool();
      QCOMPARE(row->property("dividerVisible").toBool(), hasDivider);
    }
    QVERIFY(header->property("source").toString().contains("holonight-shell"));
    QTRY_VERIFY(!header->property("hasError").toBool());
    window->resize(1040, 740);
    QTRY_VERIFY(body->width() > 900);
    QCOMPARE(right(close), right(body));
    const auto bottom = [](QQuickItem* item) { return item->mapToScene({0, item->height()}).y(); };
    const auto center = [](QQuickItem* item) { return item->mapToScene({0, item->height() / 2}).y(); };
    QTRY_VERIFY(qAbs(bottom(preview) - bottom(body)) <= 1);
    QTRY_VERIFY(qAbs(bottom(list) - bottom(body)) <= 1);
    QTRY_VERIFY(qAbs(center(always) - center(open)) <= 1);
    QVERIFY(!always->property("checked").toBool());
    QVERIFY(always->isEnabled());
  }
  void verifyAppearance(QWindow* window) {
    const auto color = window->property("color");
    auto* fileIcon = window->findChild<QQuickItem*>("appFileIcon");
    QVERIFY(fileIcon);
    QTRY_VERIFY(fileIcon->isVisible());
    const auto darkIcon = fileIcon->grabToImage();
    QVERIFY(darkIcon);
    QTRY_VERIFY(!darkIcon->image().isNull());
    const auto darkText = darkIcon->image().pixelColor(10, 10);
    QVERIFY(darkText != QColor("#111111"));
    writeFixture(config + "/holonight/appearance.toml", appearance_.replace("holonight-dark", "holonight-light"));
    QTRY_VERIFY_WITH_TIMEOUT(window->property("color") != color, 2000);
    QTRY_VERIFY(fileIcon->isVisible());
    const auto lightIcon = fileIcon->grabToImage();
    QVERIFY(lightIcon);
    QTRY_VERIFY(!lightIcon->image().isNull());
    QVERIFY(lightIcon->image().pixelColor(10, 10) != darkText);
  }

 private slots:
  void keyboardAndLayout() {
    QWindow* window = nullptr;
    AppChooser chooser(offered, mime, {});
    AppChooser escape(offered, {}, {});
    QmlPresenter presenter([&](QWindow* created, const QString& parent) {
      window = created;
      return new WaylandParent(created, parent, created);
    });
    QVERIFY(presenter.show(&chooser, {}));
    QTRY_VERIFY(window->isVisible());
    verifyLayout(window);
    verifyAppearance(window);
    if (QTest::currentTestFailed()) {
      return;
    }
    auto* search = window->findChild<QQuickItem*>("appSearch");
    auto* list = window->findChild<QQuickItem*>("appList");
    auto* always = window->findChild<QQuickItem*>("alwaysUse");
    auto* open = window->findChild<QQuickItem*>("openApp");
    auto* body = window->findChild<QQuickItem*>("appContent");
    QVERIFY(search && list && always && open && body);
    QCOMPARE(chooser.selected(), "editor");
    window->resize(360, 320);
    QTRY_VERIFY(body->property("contentHeight").toReal() > body->height());
    QTRY_VERIFY(open->mapToScene({0, open->height()}).y() <= window->height());
    always->setProperty("checked", true);
    QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
    QTRY_VERIFY(search->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Z);
    QTRY_VERIFY(!open->isEnabled());
    QTest::keyClick(window, Qt::Key_Backspace);
    QTRY_VERIFY(open->isEnabled());
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_VERIFY(list->hasActiveFocus());
    auto* current = list->property("currentItem").value<QQuickItem*>();
    QVERIFY(current);
    const auto rows = visualChildren(current, "appRow");
    QCOMPARE(rows.size(), 1);
    QTRY_VERIFY(rows.first()->property("keyboardCursor").toBool());
    QVERIFY(!rows.first()->property("dividerVisible").toBool());
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_VERIFY(rows.first()->property("dividerVisible").toBool());
    QCOMPARE(chooser.selected(), "editor");
    QTest::keyClick(window, Qt::Key_Space);
    QCOMPARE(chooser.selected(), "viewer.desktop");
    QVERIFY(!always->property("checked").toBool());
    QSignalSpy completed(&chooser, &AppChooser::completed);
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE(completed.size(), 1);
    QCOMPARE(completed.first()[1].toMap().value("choice").toString(), "viewer.desktop");
    presenter.close(&chooser);
    QVERIFY(presenter.show(&escape, {}));
    QSignalSpy cancelled(&escape, &AppChooser::completed);
    QTRY_VERIFY(window->isVisible());
    QTRY_VERIFY(window->isActive());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_COMPARE(cancelled.size(), 1);
    QCOMPARE(cancelled.first()[0].toUInt(), 1U);
    presenter.close(&escape);
  }

  void persistence() {
    const auto path = config + "/mimeapps.list";
    QFile defaults(path);
    QVERIFY(defaults.open(QIODevice::ReadOnly));
    const auto before = defaults.readAll();
    defaults.close();
    AppChooser cancel(offered, mime, {});
    QTRY_VERIFY(cancel.canOpen());
    cancel.select("viewer.desktop");
    cancel.open(true);
    cancel.cancel();
    cancel.finish(1, {});
    AppChooser removed(offered, mime, {});
    QTRY_VERIFY(removed.canOpen());
    removed.select("viewer.desktop");
    removed.open(true);
    removed.update({"editor"});
    QTRY_COMPARE(removed.visibleCount(), 1);
    removed.select("editor");
    QSignalSpy replies(&removed, &AppChooser::completed);
    removed.open(false);
    removed.finish(1, "old");
    QVERIFY(replies.isEmpty());
    removed.finish(2, "new");
    QCOMPARE(replies.size(), 1);
    QVERIFY(defaults.open(QIODevice::ReadOnly));
    QCOMPARE(defaults.readAll(), before);
    defaults.close();
    AppChooser chooser(offered, mime, {});
    QTRY_VERIFY(chooser.canOpen());
    chooser.select("viewer.desktop");
    QVERIFY(defaults.rename(path + ".backup"));
    QVERIFY(QDir().mkdir(path));
    QSignalSpy completed(&chooser, &AppChooser::completed);
    chooser.open(true);
    chooser.finish(1, {});
    QVERIFY(!chooser.error().isEmpty());
    AppChooser once(offered, mime, {});
    QSignalSpy oneTime(&once, &AppChooser::completed);
    QTRY_VERIFY(once.canOpen());
    once.open(true);
    once.finish(1, {});
    QVERIFY(!once.error().isEmpty());
    once.open(false);
    once.finish(2, {});
    QCOMPARE(oneTime.size(), 1);
    QVERIFY(completed.isEmpty());
    QVERIFY(QDir().rmdir(path));
    QVERIFY(defaults.rename(path));
    chooser.open(true);
    chooser.finish(2, {});
    QCOMPARE(completed.size(), 1);
    QVERIFY(defaults.open(QIODevice::ReadOnly));
    const auto saved = defaults.readAll();
    QVERIFY2(saved.contains("text/plain=viewer.desktop"), saved.constData());
    AppChooser reopened(offered, mime, {});
    QTRY_COMPARE(reopened.selected(), "viewer.desktop");
  }
};

// NOLINTEND(readability-convert-member-functions-to-static)
int main(int argc, char** argv) {
  QTemporaryDir isolated;
  if (!isolated.isValid()) {
    return 1;
  }
  config = isolated.filePath("config");
  qputenv("XDG_CONFIG_HOME", config.toUtf8());
  qputenv("XDG_DATA_HOME", isolated.filePath("data").toUtf8());
  qputenv("XDG_DATA_DIRS", isolated.filePath("system").toUtf8());
  qputenv("XDG_CACHE_HOME", isolated.filePath("cache").toUtf8());
  QGuiApplication app(argc, argv);
  QQuickStyle::setStyle("Holonight");
  AppChooserTests tests;
  return QTest::qExec(&tests, argc, argv);
}
#include "test_app_chooser.moc"
