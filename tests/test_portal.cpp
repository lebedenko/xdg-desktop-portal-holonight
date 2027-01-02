#include "backend.h"
#include "presenter.h"
#include "wayland_parent.h"

#include <QDBusConnectionInterface>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDir>
#include <QFile>
#include <QIcon>
#include <QImage>
#include <QPointer>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScreen>
#include <QSemaphore>
#include <QSignalSpy>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>
#include <QXmlStreamReader>

#include <array>
#include <csignal>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

struct PreviewServiceTestAccess {
  static void stage(PreviewService& service, ThumbnailService::StageCallback callback) {
    service.thumbnail_stage_for_test_ = std::move(callback);
  }
  static void beforeFull(PreviewService& service, std::function<void()> callback) {
    service.before_full_decode_for_test_ = std::move(callback);
  }
};
using namespace Portal;
namespace {
QString acceptanceRuntime;
QString acceptanceFixtures;
QString acceptanceBus;
Options folderOptions(const QByteArray& folder) {
  Options options;
  options.folder = folder;
  options.title = "Test chooser";
  options.accept_label = "Open";
  return options;
}
void writeFile(const QByteArray& path) {
  // Native-path fixtures require POSIX open, whose ABI is variadic.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  const int descriptor = ::open(path.constData(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
  if (descriptor < 0) {
    qFatal("Cannot create the native-path test fixture.");
  }
  const auto ignored = ::write(descriptor, "unchanged", 9);
  (void)ignored;
  ::close(descriptor);
}
int findRow(Controller& controller, const QString& name) {
  for (int row = 0; row < controller.entries()->rowCount(); ++row) {
    if (controller.entries()->index(row, 0).data(DirectoryRoles::NameRole).toString() == name) {
      return row;
    }
  }
  return -1;
}
QQuickItem* findNamedItem(QQuickItem* parent, const QString& name) {
  if (parent->objectName() == name) {
    return parent;
  }
  for (auto* child : parent->childItems()) {
    if (auto* item = findNamedItem(child, name)) {
      return item;
    }
  }
  return nullptr;
}
QQuickItem* findEntry(QQuickItem* parent, const QString& title) {
  if (parent->property("title").toString() == title) {
    return parent;
  }
  for (auto* child : parent->childItems()) {
    if (auto* entry = findEntry(child, title)) {
      return entry;
    }
  }
  return nullptr;
}
// Inspect instantiated delegates, including their displayed title and selection state.
bool renderedRowsMatch(QQuickItem* content, const QStringList& expected, QAbstractItemModel* model) {
  int delegates = 0;
  for (auto* entry : content->childItems()) {
    if (!entry->property("rowIndex").isValid()) {
      continue;
    }
    ++delegates;
    const auto row = entry->property("rowIndex").toInt();
    if (row < 0 || row >= expected.size() || entry->property("index").toInt() != row ||
        entry->property("title").toString() != expected.at(row) ||
        entry->property("committedSelection") != model->index(row, 0).data(EntryFilter::SelectedRole)) {
      return false;
    }
  }
  return expected.isEmpty() ? delegates == 0 : delegates > 0;
}
void verifyReopenedDirectoryKeyboard(QQuickWindow* window, QQuickItem* listing, Controller& controller) {
  auto* content = window->contentItem();
  QTRY_COMPARE(listing->property("count").toInt(), 2);
  QTRY_VERIFY(findEntry(content, "b"));
  QQuickItem* entry = nullptr;
  QTRY_VERIFY((entry = findEntry(content, "a")));
  entry->forceActiveFocus();
  QVERIFY(QMetaObject::invokeMethod(entry, "clicked"));
  QTRY_VERIFY(listing->hasActiveFocus());
  QTRY_COMPARE(listing->property("currentIndex").toInt(), findRow(controller, "a"));
  QTest::keyClick(window, Qt::Key_Down);
  QCOMPARE(controller.cursor(), findRow(controller, "b"));
}
class TestSurfaceRole : public QObject {
  Q_OBJECT
 public:
  void createRole() { emit surfaceRoleCreated(); }

 signals:
  void surfaceRoleCreated();
};
class DelayedParent : public WaylandParent {
 public:
  explicit DelayedParent(QObject* owner) : WaylandParent(owner) {}
  void finish(bool valid = true) { complete(valid); }
  void observeRole(TestSurfaceRole* role) { watchRole(role); }
  QStringList events;

 protected:
  void prepareNative() override {}
  void applyParent() override { events.append("parent"); }
};
class TestPresenter : public Presenter {
 public:
  QList<Controller*> shown;
  bool fail = false;
  bool exported_before_show = false;
  QDBusConnection connection = QDBusConnection::sessionBus();
  QString expected_handle;
  bool show(Controller* controller, const Options& /*options*/) override {
    exported_before_show = connection.objectRegisteredAt(expected_handle) != nullptr;
    shown.append(controller);
    return !fail;
  }
  void close(Controller* controller) override { shown.removeAll(controller); }
};
QDBusConnection clientBus() { return QDBusConnection::connectToBus(QDBusConnection::SessionBus, "test-client"); }
QDBusPendingCall callChooser(const QDBusConnection& bus, const QString& method, const QString& handle,
                             const QVariantMap& options = {}) {
  auto message =
      QDBusMessage::createMethodCall(BusName, DesktopPath, "org.freedesktop.impl.portal.FileChooser", method);
  message.setArguments({QVariant::fromValue(QDBusObjectPath(handle)), "test.app", "", "Test", options});
  return bus.asyncCall(message);
}
QDBusPendingCall closeRequest(const QDBusConnection& bus, const QString& handle) {
  return bus.asyncCall(QDBusMessage::createMethodCall(BusName, handle, "org.freedesktop.impl.portal.Request", "Close"));
}
}  // namespace
// QtTest discovers these non-static QObject slots by name.
// NOLINTBEGIN(readability-convert-member-functions-to-static)
class PortalTests : public QObject {
  Q_OBJECT
 private slots:
  void initTestCase() { registerWireTypes(); }
  void delayedParentPreparation() {
    QTemporaryDir directory;
    Controller controller(folderOptions(directory.path().toUtf8()));
    QPointer<DelayedParent> adapter;
    QPointer<QWindow> window;
    QmlPresenter presenter([&](QWindow* created, const QString&) {
      window = created;
      adapter = new DelayedParent(created);
      return adapter.data();
    });
    QVERIFY(presenter.show(&controller, folderOptions(directory.path().toUtf8())));
    QVERIFY(window);
    QVERIFY(!window->isVisible());
    adapter->finish();
    QVERIFY(window->isVisible());
    QSignalSpy visible(window, &QWindow::visibleChanged);
    adapter->finish();
    QCOMPARE(visible.size(), 0);
    presenter.close(&controller);
    QVERIFY(!adapter);
  }
  void parentAppliedDuringRoleCreation() {
    TestSurfaceRole role;
    DelayedParent adapter(nullptr);
    adapter.observeRole(&role);
    adapter.prepare();
    role.createRole();
    QVERIFY(adapter.events.isEmpty());
    connect(&adapter, &WaylandParent::prepared, &role, [&] {
      adapter.events.append("show");
      role.createRole();
      adapter.events.append("initial-commit");
    });
    adapter.finish();
    QCOMPARE(adapter.events, QStringList({"show", "parent", "initial-commit"}));
  }
  void invalidImportedParent() {
    TestSurfaceRole role;
    DelayedParent adapter(nullptr);
    adapter.observeRole(&role);
    QSignalSpy prepared(&adapter, &WaylandParent::prepared);
    adapter.prepare();
    adapter.finish(false);
    QCOMPARE(prepared.size(), 1);
    role.createRole();
    QVERIFY(adapter.events.isEmpty());
  }
  void parentPreparationTimeout() {
    QTemporaryDir directory;
    Controller controller(folderOptions(directory.path().toUtf8()));
    QPointer<QWindow> window;
    QPointer<DelayedParent> adapter;
    TestSurfaceRole role;
    QmlPresenter presenter([&](QWindow* created, const QString&) {
      window = created;
      adapter = new DelayedParent(created);
      adapter->observeRole(&role);
      return adapter.data();
    });
    QVERIFY(presenter.show(&controller, folderOptions(directory.path().toUtf8())));
    QVERIFY(!window->isVisible());
    QTRY_VERIFY_WITH_TIMEOUT(window->isVisible(), 1500);
    adapter->finish();
    role.createRole();
    QVERIFY(adapter->events.isEmpty());
    presenter.close(&controller);
  }
  void cancelParentPreparation() {
    QTemporaryDir directory;
    Controller controller(folderOptions(directory.path().toUtf8()));
    QPointer<DelayedParent> adapter;
    QPointer<QWindow> window;
    QmlPresenter presenter([&](QWindow* created, const QString&) {
      window = created;
      adapter = new DelayedParent(created);
      return adapter.data();
    });
    QVERIFY(presenter.show(&controller, folderOptions(directory.path().toUtf8())));
    QVERIFY(!window->isVisible());
    presenter.close(&controller);
    QVERIFY(!adapter);
    QVERIFY(!window->isVisible());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(!window);
  }
  // QtTest requires the _data suffix.
  // NOLINTNEXTLINE(readability-identifier-naming)
  void unavailableParent_data() {
    QTest::addColumn<QString>("handle");
    QTest::newRow("missing") << QString{};
    QTest::newRow("unsupported") << QString("x11:123");
    QTest::newRow("empty-wayland") << QString("wayland:");
    QTest::newRow("embedded-null") << QString::fromLatin1("wayland:a\0b", 11);
    QTest::newRow("no-wayland-platform") << QString("wayland:unknown");
  }
  void unavailableParent() {
    QFETCH(QString, handle);
    QWindow window;
    window.create();
    WaylandParent adapter(&window, handle, &window);
    QSignalSpy prepared(&adapter, &WaylandParent::prepared);
    adapter.prepare();
    QCOMPARE(prepared.size(), 1);
  }
  void activationRuntime() {
    if (!qEnvironmentVariableIsSet("PORTAL_ACTIVATION_TEST")) {
      QSKIP("Only run with the staged activation fixture.");
    }
    const auto bus = QDBusConnection::sessionBus();
    QVERIFY(!bus.interface()->isServiceRegistered(BusName).value());
    const auto readSettings = [&] {
      auto message =
          QDBusMessage::createMethodCall(BusName, DesktopPath, "org.freedesktop.impl.portal.Settings", "Read");
      message.setArguments({"org.freedesktop.appearance", "color-scheme"});
      return bus.asyncCall(message);
    };
    uint settingsPid = 0;
    if (qEnvironmentVariableIsSet("PORTAL_SETTINGS_FIRST")) {
      auto settings = readSettings();
      QTRY_VERIFY(settings.isFinished());
      QCOMPARE(settings.reply().signature(), "v");
      settingsPid = bus.interface()->servicePid(BusName).value();
    }
    auto call = callChooser(bus, "OpenFile", "/test/activation");
    QTRY_VERIFY(bus.interface()->isServiceRegistered(BusName).value());
    // Wait for export through ordinary asynchronous introspection; no nested D-Bus calls.
    QDBusMessage reply;
    QTRY_VERIFY(([&] {
      auto pending = bus.asyncCall(QDBusMessage::createMethodCall(BusName, "/test/activation",
                                                                  "org.freedesktop.DBus.Introspectable", "Introspect"));
      QDBusPendingCallWatcher watcher(pending);
      QSignalSpy spy(&watcher, &QDBusPendingCallWatcher::finished);
      if (!pending.isFinished()) spy.wait(1000);
      reply = pending.reply();
      return reply.type() == QDBusMessage::ReplyMessage;
    })());
    QVERIFY(reply.arguments().front().toString().contains("org.freedesktop.impl.portal.Request"));
    auto close = closeRequest(bus, "/test/activation");
    QTRY_VERIFY(close.isFinished());
    QTRY_VERIFY(call.isFinished());
    QDBusPendingReply<uint, QVariantMap> result(call);
    QCOMPARE(result.argumentAt<0>(), 1U);
    const auto pid = bus.interface()->servicePid(BusName);
    QVERIFY(pid.isValid());
    if (settingsPid != 0) {
      QCOMPARE(pid.value(), settingsPid);
    }
    auto settings = readSettings();
    QTRY_VERIFY(settings.isFinished());
    QCOMPARE(settings.reply().signature(), "v");
    QCOMPARE(bus.interface()->servicePid(BusName).value(), pid.value());
    auto shutdownCall = callChooser(bus, "SaveFile", "/test/shutdown");
    QTRY_VERIFY(([&] {
      auto pending = bus.asyncCall(QDBusMessage::createMethodCall(BusName, "/test/shutdown",
                                                                  "org.freedesktop.DBus.Introspectable", "Introspect"));
      QDBusPendingCallWatcher watcher(pending);
      QSignalSpy spy(&watcher, &QDBusPendingCallWatcher::finished);
      if (!pending.isFinished()) {
        spy.wait(1000);
      }
      return pending.reply().type() == QDBusMessage::ReplyMessage;
    })());
    QVERIFY(::kill(static_cast<pid_t>(pid.value()), SIGTERM) == 0);
    QTRY_VERIFY(shutdownCall.isFinished());
    QDBusPendingReply<uint, QVariantMap> stopped(shutdownCall);
    QCOMPARE(stopped.argumentAt<0>(), 2U);
    QTRY_VERIFY(!bus.interface()->isServiceRegistered(BusName).value());
  }
  void wireTypes() {
    const Filters filters{
        {.name = "Text", .patterns = {{.kind = 0, .value = "*.txt"}, {.kind = 1, .value = "text/*"}}},
    };
    const Choices choices{{.id = "mode", .label = "Mode", .values = {{.id = "a", .label = "First"}}, .selected = "a"}};
    const auto decoded = decodeOptions(Operation::Open, {}, {},
                                       {
                                           {"modal", "false"},
                                           {"multiple", 1},
                                           {"unknown", 17},
                                           {"accept_label", 42},
                                           {"filters", QVariant::fromValue(filters)},
                                           {"choices", QVariant::fromValue(choices)},
                                       });
    QVERIFY(!decoded.modal);
    QVERIFY(decoded.multiple);
    QCOMPARE(decoded.accept_label, "42");
    QCOMPARE(decoded.filters, filters);
    QCOMPARE(decoded.choices.first().values, choices.first().values);
    QCOMPARE(QByteArray(QDBusMetaType::typeToSignature(QMetaType::fromType<Filters>())), "a(sa(us))");
    QCOMPARE(QByteArray(QDBusMetaType::typeToSignature(QMetaType::fromType<Choices>())), "a(ssa(ss)s)");
    QCOMPARE(QByteArray(QDBusMetaType::typeToSignature(QMetaType::fromType<Pairs>())), "a(ss)");
    QCOMPARE(QByteArray(QDBusMetaType::typeToSignature(QMetaType::fromType<Names>())), "aay");
  }
  void uriPreservesBytes() {
    QCOMPARE(localUri(QByteArray("/tmp/a #?%") + char(0xff)), "file:///tmp/a%20%23%3F%25%FF");
    QCOMPARE(localUri(QString("/tmp/文").toUtf8()), "file:///tmp/%E6%96%87");
    QVERIFY(localUri("relative").isEmpty());
    QVERIFY(localUri(QByteArray("/a\0b", 4)).isEmpty());
  }
  void typedValidationFailures() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    const auto token = std::make_shared<std::atomic_bool>(false);
    const auto check = [&](Operation operation, bool directory, const Names& paths, const Names& names,
                           ValidationError expected) {
      const auto result = validate(operation, directory, paths, names, token);
      QVERIFY(!result);
      QCOMPARE(result.error(), expected);
    };
    check(Operation::Open, false, {}, {}, ValidationError::SelectFile);
    check(Operation::Open, true, {}, {}, ValidationError::SelectFolder);
    check(Operation::Open, false, {"relative"}, {}, ValidationError::NotAbsolute);
    check(Operation::Open, false, {folder}, {}, ValidationError::Unavailable);
    check(Operation::Save, false, {folder + "/."}, {}, ValidationError::InvalidName);
    check(Operation::Save, false, {folder + "/missing/file"}, {}, ValidationError::InvalidFolder);
    check(Operation::Save, false, {folder}, {}, ValidationError::NotWritable);
    check(Operation::SaveMany, true, {folder}, {}, ValidationError::MissingNames);
    check(Operation::SaveMany, true, {folder}, {".."}, ValidationError::InvalidComponent);
    check(Operation::SaveMany, true, {folder}, {QByteArray(256, 'x')}, ValidationError::InspectionFailed);
    token->store(true);
    check(Operation::Open, true, {folder}, {}, ValidationError::Cancelled);
  }

  void saveCandidateProbes() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    auto token = std::make_shared<std::atomic_bool>(false);
    qsizetype probes = 0;
    const auto duplicates = validate(Operation::SaveMany, true, {folder}, Names(2000, "same.txt"), token, &probes);
    QVERIFY(duplicates);
    QCOMPARE(duplicates->paths.size(), 2000);
    QCOMPARE(probes, 2000);
    QCOMPARE(duplicates->paths.back(), folder + "/same (1999).txt");
    writeFile(folder + "/a.txt");
    probes = 0;
    const auto overlap = validate(Operation::SaveMany, true, {folder}, {"a.txt", "a (1).txt", "a.txt"}, token, &probes);
    QVERIFY(overlap);
    QCOMPARE(overlap->paths, (Names{folder + "/a (1).txt", folder + "/a (1) (1).txt", folder + "/a (2).txt"}));
    QCOMPARE(probes, 4);
    QVERIFY(!validate(Operation::SaveMany, true, {folder}, {QByteArray(256, 'a')}, token).has_value());
    token->store(true);
    QCOMPARE(validate(Operation::SaveMany, true, {folder}, {"a.txt"}, token),
             std::unexpected(ValidationError::Cancelled));
  }
  void saveCollisionsLeaveFilesystemUnchanged() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    writeFile(joinPath(folder, "report.txt"));
    writeFile(joinPath(folder, "report (1).txt"));
    const auto odd = QByteArray("bad") + static_cast<char>(0xff) + ".txt";
    const auto before = QDir(temp.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
    auto token = std::make_shared<std::atomic_bool>(false);
    auto result = validate(Operation::SaveMany, true, {folder}, {"report.txt", "report.txt", odd, odd}, token);
    QVERIFY(result);
    QCOMPARE(result->paths,
             (QList<QByteArray>{joinPath(folder, "report (2).txt"), joinPath(folder, "report (3).txt"),
                                joinPath(folder, odd), joinPath(folder, QByteArray("bad") + char(0xff) + " (1).txt")}));
    QCOMPARE(QDir(temp.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot), before);
    QFile existing(temp.filePath("report.txt"));
    QVERIFY(existing.open(QIODevice::ReadOnly));
    QCOMPARE(existing.readAll(), "unchanged");
    result = validate(Operation::Save, false, {joinPath(folder, "report.txt")}, {}, token);
    QVERIFY(result && result->overwrite);
    for (const auto& name : Names{"", ".", "..", "a/b", QByteArray("a\0b", 3)}) {
      QVERIFY(!validate(Operation::SaveMany, true, {folder}, {name}, token).has_value());
    }
    QVERIFY(!validate(Operation::Save, false, {folder + "/missing/file"}, {}, token).has_value());
  }
  void childOnlyListingsAndParentNavigation() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    QVERIFY(QDir(temp.path()).mkdir("empty"));
    for (int mode = 0; mode < 3; ++mode) {
      auto options = folderOptions(joinPath(folder, "empty"));
      options.operation = mode == 1 ? Operation::Save : Operation::Open;
      options.directory = mode == 2;
      QmlPresenter presenter;
      Controller controller(options);
      QVERIFY(presenter.show(&controller, options));
      QTRY_VERIFY(!controller.busy());
      QCOMPARE(controller.entries()->rowCount(), 0);
      QCOMPARE(findRow(controller, ".."), -1);
      QQuickWindow* window = nullptr;
      for (auto* candidate : QGuiApplication::topLevelWindows()) {
        if (candidate->isVisible()) {
          window = qobject_cast<QQuickWindow*>(candidate);
        }
      }
      QVERIFY(window);
      auto* listing = window->findChild<QQuickItem*>("listing");
      auto* parentButton = window->findChild<QQuickItem*>("parentFolder");
      QVERIFY(listing && parentButton);
      QVERIFY(QMetaObject::invokeMethod(parentButton, "clicked"));
      QTRY_VERIFY(!controller.busy());
      QVERIFY(findRow(controller, "empty") >= 0);
      QCOMPARE(findRow(controller, ".."), -1);
      controller.activate(findRow(controller, "empty"));
      QTRY_VERIFY(!controller.busy());
      QCOMPARE(controller.entries()->rowCount(), 0);
      listing->forceActiveFocus();
      QTest::keyClick(window, Qt::Key_Left);
      QTRY_VERIFY(!controller.busy());
      QVERIFY(findRow(controller, "empty") >= 0);
      QCOMPARE(findRow(controller, ".."), -1);
      presenter.close(&controller);
      QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
  }
  void selectionAndFiltering() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    writeFile(joinPath(folder, "file2.txt"));
    writeFile(joinPath(folder, "file10.png"));
    writeFile(joinPath(folder, ".hidden"));
    QVERIFY(QDir(temp.path()).mkdir("sub"));
    auto options = folderOptions(folder);
    options.multiple = true;
    options.filters = {
        {.name = "Text", .patterns = {{.kind = 0, .value = "*.txt"}}},
        {.name = "Images", .patterns = {{.kind = 1, .value = "image/png"}}},
    };
    Controller controller(options);
    QSignalSpy done(&controller, &Controller::completed);
    QTRY_VERIFY(!controller.busy());
    QVERIFY(findRow(controller, "sub") >= 0);
    QVERIFY(findRow(controller, "file2.txt") >= 0);
    QCOMPARE(findRow(controller, "file10.png"), -1);
    controller.toggle(findRow(controller, "file2.txt"));
    const auto selection = controller.selection()->selected();
    controller.move(1);
    QCOMPARE(controller.selection()->selected(), selection);
    controller.setFilterIndex(1);
    QCOMPARE(controller.selection()->selected(), selection);
    QVERIFY(findRow(controller, "file10.png") >= 0);
    controller.search("file10");
    QTRY_VERIFY(findRow(controller, "sub") < 0);
    QCOMPARE(controller.selection()->selected(), selection);
    controller.search("nonsense");
    controller.search("");
    QTRY_VERIFY(findRow(controller, "sub") >= 0);
    controller.accept();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(done.front()[0].toUInt(), 0U);
    QCOMPARE(done.front()[1].toMap().value("uris").toStringList(),
             QStringList{localUri(joinPath(folder, "file2.txt"))});
  }
  void fragmentedFiltering() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    for (int i = 0; i < 40; ++i) {
      writeFile(folder + "/" + QByteArray::number(100 + i) + (i % 2 != 0 ? ".txt" : ".png"));
    }
    auto options = folderOptions(folder);
    options.multiple = true;
    options.filters = {{.name = "All", .patterns = {}}, {.name = "Text", .patterns = {{.kind = 0, .value = "*.txt"}}}};
    Controller controller(options);
    QTRY_VERIFY(!controller.busy());
    controller.pointerSelect(0);
    QSignalSpy changes(&controller, &Controller::cursorChanged);
    QSignalSpy removals(controller.entries(), &QAbstractItemModel::rowsRemoved);
    controller.setFilterIndex(1);
    QCOMPARE(removals.size(), 20);
    QCOMPARE(changes.size(), 0);
    QTRY_COMPARE(changes.size(), 1);
    QCOMPARE(controller.selection()->hiddenSelectedCount(), 1);
    controller.setFilterIndex(0);
    controller.pointerSelect(2, Qt::ControlModifier);
    QCOMPARE(controller.selection()->selected(), (Names{folder + "/100.png", folder + "/102.png"}));
    QCOMPARE(controller.selection()->hiddenSelectedCount(), 0);
    controller.setFilterIndex(1);
    controller.toggle(0);
    QVERIFY(controller.selection()->selected().contains(folder + "/101.txt"));
    QCOMPARE(controller.selection()->hiddenSelectedCount(), 2);
  }
  void pointerAndKeyboardSelectionShareMarksAndReconcileRemoval() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    for (const auto& name : {"a", "b", "c", "d"}) {
      writeFile(joinPath(folder, name));
    }
    auto options = folderOptions(folder);
    options.multiple = true;
    Controller controller(options);
    QTRY_VERIFY(!controller.busy());
    controller.pointerSelect(findRow(controller, "a"));
    controller.pointerSelect(findRow(controller, "c"), Qt::ControlModifier);
    QCOMPARE(controller.selection()->selected().size(), 2);
    QCOMPARE(controller.selection()->mode(), HolonightFileBrowser::SelectionSession::Mode::Mark);
    controller.pointerSelect(findRow(controller, "d"), Qt::ShiftModifier);
    QCOMPARE(controller.selection()->selected().size(), 2);
    controller.selectionKey(Qt::Key_V, Qt::ControlModifier, false);
    controller.select(findRow(controller, "a"));
    QCOMPARE(controller.selection()->selected().size(), 2);
    controller.selectionKey(Qt::Key_Space, Qt::NoModifier, true);
    QCOMPARE(controller.selection()->selected().size(), 2);
    controller.selectionKey(Qt::Key_Space, Qt::NoModifier, false);
    QCOMPARE(controller.selection()->selected().size(), 3);
    controller.search("a");
    QTRY_COMPARE(controller.entries()->rowCount(), 1);
    QCOMPARE(controller.selection()->hiddenSelectedCount(), 2);
    QVERIFY(QFile::remove(temp.filePath("c")));
    auto* filtered = qobject_cast<QAbstractProxyModel*>(controller.entries());
    QVERIFY(filtered);
    auto* sorted = qobject_cast<QAbstractProxyModel*>(filtered->sourceModel());
    QVERIFY(sorted);
    auto* reader = qobject_cast<HolonightFileBrowser::DirectoryReader*>(sorted->sourceModel());
    QVERIFY(reader);
    reader->refresh();
    QTRY_VERIFY(!reader->scanning());
    QCOMPARE(controller.selection()->selected().size(), 2);
    QCOMPARE(controller.selection()->hiddenSelectedCount(), 1);
    QVERIFY(controller.selectionKey(Qt::Key_Escape, Qt::NoModifier, false));
    QVERIFY(controller.selection()->selected().isEmpty());
    QCOMPARE(controller.selection()->mode(), HolonightFileBrowser::SelectionSession::Mode::Normal);
  }
  void folderSelectionAndNavigation() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    QVERIFY(QDir(temp.path()).mkdir("child"));
    auto options = folderOptions(folder);
    options.directory = true;
    options.multiple = true;
    Controller controller(options);
    QSignalSpy done(&controller, &Controller::completed);
    QTRY_VERIFY(!controller.busy());
    controller.toggle(findRow(controller, "child"));
    QVERIFY(!controller.selection()->selected().isEmpty());
    controller.activate(findRow(controller, "child"));
    QTRY_VERIFY(!controller.busy());
    QVERIFY(controller.selection()->selected().isEmpty());
    controller.accept();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(done.front()[1].toMap().value("uris").toStringList(), QStringList{localUri(joinPath(folder, "child"))});
  }
  void singleFileActivationReplacesSelection() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    writeFile(joinPath(folder, "first"));
    writeFile(joinPath(folder, "second"));
    Controller controller(folderOptions(folder));
    QSignalSpy done(&controller, &Controller::completed);
    QTRY_VERIFY(!controller.busy());
    controller.toggle(findRow(controller, "first"));
    controller.activate(findRow(controller, "second"));
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(done.front()[0].toUInt(), 0U);
    QCOMPARE(done.front()[1].toMap().value("uris").toStringList(), QStringList{localUri(joinPath(folder, "second"))});
  }
  void singleFileKeyboardMovementUpdatesSelection() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    writeFile(joinPath(folder, "first"));
    writeFile(joinPath(folder, "second"));
    Controller controller(folderOptions(folder));
    QSignalSpy done(&controller, &Controller::completed);
    QTRY_VERIFY(!controller.busy());
    controller.select(findRow(controller, "first"));
    QSignalSpy changes(controller.entries(), &QAbstractItemModel::dataChanged);
    controller.move(1);
    QCOMPARE(changes.size(), 1);
    controller.select(controller.cursor());
    QCOMPARE(changes.size(), 1);
    controller.accept();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(done.front()[1].toMap().value("uris").toStringList(), QStringList{localUri(joinPath(folder, "second"))});
  }
  // QtTest requires the _data suffix.
  // NOLINTNEXTLINE(readability-identifier-naming)
  void singleFolderClickSelectsDestination_data() {
    QTest::addColumn<bool>("saveMany");
    QTest::addColumn<bool>("previousSelection");
    QTest::newRow("open-folder") << false << false;
    QTest::newRow("save-files") << true << false;
    QTest::newRow("open-folder-reselect") << false << true;
    QTest::newRow("save-files-reselect") << true << true;
  }
  void singleFolderClickSelectsDestination() {
    QFETCH(bool, saveMany);
    QFETCH(bool, previousSelection);
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    QVERIFY(QDir(temp.path()).mkdir("child"));
    QVERIFY(QDir(temp.path()).mkdir("previous"));
    auto options = folderOptions(folder);
    options.directory = true;
    if (saveMany) {
      options.operation = Operation::SaveMany;
      options.files = {"out.txt"};
    }
    Controller controller(options);
    QSignalSpy done(&controller, &Controller::completed);
    QmlPresenter presenter;
    QVERIFY(presenter.show(&controller, options));
    QTRY_VERIFY(!controller.busy());
    if (previousSelection) {
      controller.toggle(findRow(controller, "previous"));
    }
    QQuickItem* entry = nullptr;
    const auto locateEntry = [&] {
      for (auto* window : QGuiApplication::topLevelWindows()) {
        auto* quickWindow = qobject_cast<QQuickWindow*>(window);
        if (!quickWindow || !window->isVisible()) {
          continue;
        }
        entry = findEntry(quickWindow->contentItem(), "child");
        if (entry) {
          return true;
        }
      }
      return false;
    };
    QTRY_VERIFY(locateEntry());
    // Invoke the delegate's action directly without desktop pointer/focus automation.
    QVERIFY(QMetaObject::invokeMethod(entry, "clicked"));
    QVERIFY(QMetaObject::invokeMethod(entry, "clicked"));
    controller.accept();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(done.front()[0].toUInt(), 0U);
    QCOMPARE(done.front()[1].toMap().value("uris").toStringList(),
             QStringList{localUri(joinPath(folder, saveMany ? "child/out.txt" : "child"))});
    presenter.close(&controller);
  }
  void hiddenFilesCanBeRevealedAndOpened() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    writeFile(joinPath(folder, ".hidden"));
    Controller controller(folderOptions(folder));
    QSignalSpy done(&controller, &Controller::completed);
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(findRow(controller, ".hidden"), -1);
    QVERIFY(controller.setProperty("hiddenVisible", true));
    QTRY_VERIFY(findRow(controller, ".hidden") >= 0);
    QVERIFY(controller.setProperty("hiddenVisible", false));
    QCOMPARE(findRow(controller, ".hidden"), -1);
    QVERIFY(controller.setProperty("hiddenVisible", true));
    controller.activate(findRow(controller, ".hidden"));
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(done.front()[1].toMap().value("uris").toStringList(), QStringList{localUri(joinPath(folder, ".hidden"))});
  }
  void initialNativeSaveAndOverwrite() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    const auto name = QByteArray("odd") + static_cast<char>(0xff);
    writeFile(joinPath(folder, name));
    auto options = folderOptions("/missing");
    options.operation = Operation::Save;
    options.file = joinPath(folder, name) + '\0';
    options.name = "ignored";
    Controller controller(options);
    QSignalSpy done(&controller, &Controller::completed);
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(controller.location(), temp.path());
    controller.setFilename(controller.filename());
    controller.accept();
    QTRY_VERIFY(controller.overwritePending());
    QCOMPARE(done.size(), 0);
    controller.confirmOverwrite(false);
    QCOMPARE(done.size(), 0);
    controller.accept();
    QTRY_VERIFY(controller.overwritePending());
    controller.confirmOverwrite(true);
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(done.front()[1].toMap().value("uris").toStringList(), QStringList{localUri(joinPath(folder, name))});
    controller.cancel();
    QCOMPARE(done.size(), 1);
    QVERIFY(::unlink(joinPath(folder, name).constData()) == 0);
  }
  void invalidInitialAndRemovedEntry() {
    auto options = folderOptions("/definitely/missing");
    Controller fallback(options);
    QTRY_VERIFY(!fallback.busy());
    QCOMPARE(fallback.location(), QDir::homePath());
    QVERIFY(!fallback.explanation().isEmpty());
    QTemporaryDir temp;
    fallback.navigate("relative");
    QCOMPARE(fallback.explanation(), "Enter an absolute local path.");
    fallback.navigate(temp.path());
    QTRY_VERIFY(!fallback.busy());
    QVERIFY(fallback.explanation().isEmpty());
    options.operation = Operation::Save;
    Controller save(options);
    QTRY_VERIFY(!save.busy());
    const auto notice = save.explanation();
    save.setFilename("bad/name");
    save.accept();
    QVERIFY(save.explanation() != notice);
    save.setFilename("valid");
    QCOMPARE(save.explanation(), notice);
    const auto folder = QFile::encodeName(temp.path());
    writeFile(joinPath(folder, "gone"));
    writeFile(joinPath(folder, "other"));
    Controller controller(folderOptions(folder));
    QSignalSpy done(&controller, &Controller::completed);
    QTRY_VERIFY(!controller.busy());
    controller.setCursor(findRow(controller, "gone"));
    QVERIFY(QFile::remove(temp.filePath("gone")));
    controller.accept();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(done.size(), 0);
    QVERIFY(!controller.explanation().isEmpty());
    controller.setCursor(findRow(controller, "other"));
    QVERIFY(controller.explanation().isEmpty());
    controller.navigate(temp.path());
    QTRY_VERIFY(!controller.busy());
    QVERIFY(controller.explanation().isEmpty());
  }
  void initialWorkCannotReplaceUserNavigation() {
    QTemporaryDir initial;
    QTemporaryDir chosen;
    auto options = folderOptions(QFile::encodeName(initial.path()));
    options.operation = Operation::Save;
    options.name = "initial";
    Controller controller(options);
    controller.navigate(chosen.path());
    controller.setFilename("chosen");
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(controller.location(), chosen.path());
    QCOMPARE(controller.filename(), "chosen");
  }
  void navigationHistoryPreservesNativePathsAndBranches() {
    QTemporaryDir temp;
    const auto base = QFile::encodeName(temp.path());
    const auto native = joinPath(base, QByteArray("native-\xff"));
    QVERIFY(::mkdir(native.constData(), 0700) == 0);
    QVERIFY(QDir(temp.path()).mkdir("other"));
    writeFile(joinPath(native, "a"));
    auto options = folderOptions(base);
    options.directory = true;
    Controller controller(options);
    QTRY_VERIFY(!controller.busy());
    QVERIFY(!controller.canGoBack() && !controller.canGoForward());
    controller.navigateNative(native);
    QTRY_VERIFY(!controller.busy());
    QVERIFY(controller.canGoBack());
    controller.goBack();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(controller.location(), temp.path());
    QVERIFY(!controller.canGoBack() && controller.canGoForward());
    controller.goForward();
    QTRY_VERIFY(!controller.busy());
    QVERIFY(findRow(controller, "a") >= 0);
    QSignalSpy completed(&controller, &Controller::completed);
    controller.accept();
    QTRY_COMPARE(completed.size(), 1);
    QCOMPARE(completed.first().at(1).toMap().value("uris").toStringList(), QStringList{localUri(native)});

    Controller branch(folderOptions(base));
    QTRY_VERIFY(!branch.busy());
    branch.navigateNative(native);
    QTRY_VERIFY(!branch.busy());
    branch.goBack();
    QTRY_VERIFY(!branch.busy());
    branch.navigateNative(base);
    QVERIFY(branch.canGoForward());
    branch.navigateNative(joinPath(base, "other"));
    QTRY_VERIFY(!branch.busy());
    QVERIFY(!branch.canGoForward());
    branch.goForward();
    QCOMPARE(branch.location(), temp.filePath("other"));
    branch.navigate("relative");
    branch.goBack();
    QTRY_VERIFY(!branch.busy());
    QCOMPARE(branch.location(), temp.path());
    QVERIFY(!branch.canGoBack());
  }

  void nonUtf8FolderLocationRoundTrip() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path()) + "/folder" + static_cast<char>(0xff);
    QVERIFY(::mkdir(folder.constData(), 0700) == 0);
    auto options = folderOptions(folder + '\0');
    options.operation = Operation::Save;
    options.name = "new #%.txt";
    Controller controller(options);
    QSignalSpy done(&controller, &Controller::completed);
    QTRY_VERIFY(!controller.busy());
    controller.navigate(controller.location());
    QTRY_VERIFY(!controller.busy());
    controller.accept();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(done.front()[1].toMap().value("uris").toStringList(),
             QStringList{localUri(joinPath(folder, "new #%.txt"))});
    QVERIFY(::rmdir(folder.constData()) == 0);
  }
  void latestSearchWins() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    writeFile(folder + "/alpha");
    writeFile(folder + "/beta");
    Controller controller(folderOptions(folder));
    QTRY_VERIFY(!controller.busy());
    auto started = std::make_shared<std::atomic_int>(0);
    auto release = std::make_shared<QSemaphore>();
    auto unblock = qScopeGuard([release] { release->release(); });
    controller.search_.before_work_for_test_ = [started, release] {
      if (started->fetch_add(1) == 0) {
        release->acquire();
      }
    };
    controller.search("a");
    controller.search("al");
    controller.search("alpha");
    QCOMPARE(started->load(), 0);
    QTRY_COMPARE(started->load(), 1);
    controller.search("missing");
    QTRY_VERIFY(controller.search_.pending_);
    controller.search("beta");
    QTRY_VERIFY(controller.search_.pending_);
    QCOMPARE(started->load(), 1);
    QCOMPARE(controller.entries()->rowCount(), 2);
    release->release();
    QTRY_COMPARE(controller.entries()->rowCount(), 1);
    QCOMPARE(findRow(controller, "beta"), 0);
    QCOMPARE(started->load(), 2);
    controller.search("alpha");
    controller.search("");
    QCOMPARE(controller.entries()->rowCount(), 2);
    QVERIFY(!controller.search_.active_);
  }
  void restrictiveMimeSearch() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    writeFile(folder + "/alpha");
    writeFile(folder + "/beta");
    writeFile(folder + "/gamma.txt");
    auto options = folderOptions(folder);
    options.filters = {
        {.name = "All", .patterns = {}},
        {.name = "Mixed", .patterns = {{.kind = 0, .value = "*.txt"}, {.kind = 1, .value = "image/*"}}},
    };
    Controller controller(options);
    QTRY_VERIFY(!controller.busy());
    const auto reads = std::make_shared<std::atomic_int>(0);
    controller.search_.on_read_for_test_ = [reads] { ++*reads; };
    controller.search("alpha");
    controller.setFilterIndex(1);
    QTRY_VERIFY(controller.filter_.mime_names_.contains(folder + "/alpha"));
    QCOMPARE(reads->load(), 1);
    controller.search("beta");
    QTRY_VERIFY(controller.filter_.mime_names_.contains(folder + "/beta"));
    QCOMPARE(reads->load(), 2);
    controller.search("alpha");
    QTRY_VERIFY(controller.filter_.matches_.contains(folder + "/alpha"));
    QCOMPARE(reads->load(), 2);
    controller.search("");
    QTRY_COMPARE(controller.filter_.mime_names_.size(), 3);
    QCOMPARE(reads->load(), 3);
    QCOMPARE(findRow(controller, "gamma.txt"), 0);
  }

  void mimeCacheUsesNativePaths() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    const auto first = folder + "/image" + static_cast<char>(0xff);
    const auto second = folder + "/image" + static_cast<char>(0xfe);
    const auto png = QByteArray::fromHex("89504e470d0a1a0a0000000d49484452");
    QFile file(QFile::decodeName(folder + "/source"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(png), png.size());
    file.close();
    QVERIFY(::rename((folder + "/source").constData(), first.constData()) == 0);
    writeFile(second);
    auto options = folderOptions(folder);
    options.filters = {{.name = "PNG", .patterns = {{.kind = 1, .value = "image/png"}}}};
    Controller controller(options);
    auto reads = std::make_shared<std::atomic_int>(0);
    controller.search_.on_read_for_test_ = [reads] { ++*reads; };
    QTRY_COMPARE(controller.entries()->rowCount(), 1);
    QCOMPARE(controller.filter_.mime_names_.size(), 2);
    QCOMPARE(controller.filter_.mime_names_.value(first), "image/png");
    QCOMPARE(reads->load(), 2);
    controller.search("missing");
    QTRY_COMPARE(controller.entries()->rowCount(), 0);
    controller.search("image");
    QTRY_COMPARE(controller.entries()->rowCount(), 1);
    QCOMPARE(reads->load(), 2);
    controller.search("");
    writeFile(first);
    QVERIFY(::unlink(second.constData()) == 0);
    controller.reader_->refresh();
    QTRY_VERIFY(!controller.busy());
    QTRY_COMPARE(controller.entries()->rowCount(), 0);
    QCOMPARE(controller.filter_.mime_names_.size(), 1);
    QVERIFY(!controller.filter_.mime_names_.contains(second));
    QCOMPARE(reads->load(), 3);
    QVERIFY(::unlink(first.constData()) == 0);
  }
  void failedMimeProbeRetries() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    const auto path = folder + "/picture";
    writeFile(path);
    auto options = folderOptions(folder);
    options.filters = {
        {.name = "All", .patterns = {}},
        {.name = "PNG", .patterns = {{.kind = 1, .value = "image/png"}}},
    };
    Controller controller(options);
    QTRY_VERIFY(!controller.busy());
    QVERIFY(::unlink(path.constData()) == 0);
    controller.setFilterIndex(1);
    QTRY_VERIFY(!controller.search_.timer_.isActive() && !controller.search_.active_);
    QVERIFY(controller.filter_.mime_names_.isEmpty());
    writeFile(path);
    controller.search("picture");
    QTRY_VERIFY(controller.filter_.mime_names_.contains(path));
    QCOMPARE(controller.filter_.mime_names_.size(), 1);
  }
  void mimeContentAndStaleFolderWork() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    QFile png(temp.filePath("picture"));
    QVERIFY(png.open(QIODevice::WriteOnly));
    png.write(QByteArray::fromHex("89504e470d0a1a0a0000000d49484452"));
    png.close();
    QVERIFY(QDir(temp.path()).mkdir("child"));
    auto options = folderOptions(folder);
    options.filters = {{.name = "PNG", .patterns = {{.kind = 1, .value = "image/png"}}}};
    Controller controller(options);
    QTRY_VERIFY(!controller.busy());
    QTRY_VERIFY(findRow(controller, "picture") >= 0);
    QVERIFY(findRow(controller, "child") >= 0);
    controller.search("picture");
    controller.navigate(temp.filePath("child"));
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(findRow(controller, "picture"), -1);
    QCOMPARE(controller.query(), "");
  }
  // NOLINTNEXTLINE(readability-identifier-naming)
  void implicitValidation_data() {
    QTest::addColumn<QString>("change");
    for (const auto* change : {"move", "filter", "sort", "explicit", "native"}) {
      QTest::newRow(change) << QString::fromLatin1(change);
    }
  }
  void implicitValidation() {
    QFETCH(QString, change);
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    const auto native = change == "native";
    writeFile(joinPath(folder, native ? QByteArray::fromHex("fe") : QByteArray(".a")));
    writeFile(joinPath(folder, native ? QByteArray::fromHex("ff") : QByteArray("b")));
    Controller controller(folderOptions(folder));
    controller.setHiddenVisible(true);
    QTRY_VERIFY(!controller.busy());
    QTRY_COMPARE(controller.entries()->rowCount(), 2);
    const int row = native ? 0 : findRow(controller, ".a");
    QVERIFY(row >= 0);
    const auto first = controller.rowPath(row);
    const auto second = controller.rowPath(1 - row);
    QVERIFY(first != second);
    if (native) {
      QCOMPARE(QString::fromUtf8(first), QString::fromUtf8(second));
    }
    if (change == "explicit") {
      controller.select(row);
    } else {
      controller.setCursor(row);
    }
    QSignalSpy done(&controller, &Controller::completed);
    QSignalSpy busy(&controller, &Controller::busyChanged);
    auto reached = std::make_shared<QSemaphore>();
    auto release = std::make_shared<QSemaphore>();
    auto unblock = qScopeGuard([release] { release->release(); });
    controller.validation_.after_work_for_test_ = [reached, release] {
      reached->release();
      release->acquire();
    };
    controller.accept();
    QSignalSpy finished(controller.validation_.findChild<QFutureWatcherBase*>(), &QFutureWatcherBase::finished);
    QTRY_COMPARE(reached->available(), 1);
    QCOMPARE(busy.size(), 1);
    if (change == "filter") {
      controller.setHiddenVisible(false);
      QCOMPARE(controller.entries()->rowCount(), 1);
    } else if (change == "sort") {
      controller.filter_.setSortRole(DirectoryRoles::NativePathRole);
      controller.filter_.sort(0, row == 0 ? Qt::DescendingOrder : Qt::AscendingOrder);
      controller.flushReconciliation();
      QCOMPARE(controller.cursor(), 1 - row);
      QCOMPARE(controller.rowPath(controller.cursor()), first);
    } else {
      controller.setCursor(1 - row);
    }
    const bool retained = change == "explicit" || change == "sort";
    if (retained) {
      QVERIFY(controller.busy());
    }
    release->release();
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(busy.size(), 2);
    if (!retained) {
      QCOMPARE(done.size(), 0);
      QVERIFY(!controller.busy());
      controller.validation_.after_work_for_test_ = {};
      controller.setCursor(change == "filter" ? 0 : 1 - row);
      controller.accept();
    }
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(done.first()[1].toMap().value("uris").toStringList(), QStringList{localUri(retained ? first : second)});
    if (native) {
      QVERIFY(::unlink(first.constData()) == 0);
      QVERIFY(::unlink(second.constData()) == 0);
    }
  }
  void staleNavigationAndValidation() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    auto options = folderOptions(folder);
    options.operation = Operation::Save;
    options.name = "new";
    Controller controller(options);
    QSignalSpy done(&controller, &Controller::completed);
    QTRY_VERIFY(!controller.busy());
    controller.accept();
    controller.setFilename("other");
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(done.size(), 0);
    controller.accept();
    controller.cancel();
    QTRY_COMPARE(done.size(), 1);
    QCOMPARE(done.front()[0].toUInt(), 1U);
    QVERIFY(!QFile::exists(temp.filePath("new")));
    QVERIFY(!QFile::exists(temp.filePath("other")));
  }
  // QtTest requires the _data suffix.
  // NOLINTNEXTLINE(readability-identifier-naming)
  void allOpenSelectionModes_data() {
    QTest::addColumn<bool>("directory");
    QTest::addColumn<bool>("multiple");
    QTest::newRow("single-file") << false << false;
    QTest::newRow("multiple-files") << false << true;
    QTest::newRow("single-folder") << true << false;
    QTest::newRow("multiple-folders") << true << true;
  }
  void allOpenSelectionModes() {
    QFETCH(bool, directory);
    QFETCH(bool, multiple);
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    for (const auto& name : {"first", "second"}) {
      if (directory) {
        QVERIFY(QDir(temp.path()).mkdir(name));
      } else {
        writeFile(joinPath(folder, name));
      }
    }
    auto options = folderOptions(folder);
    options.directory = directory;
    options.multiple = multiple;
    Controller controller(options);
    QSignalSpy done(&controller, &Controller::completed);
    QTRY_VERIFY(!controller.busy());
    controller.toggle(findRow(controller, "first"));
    controller.toggle(findRow(controller, "second"));
    controller.accept();
    QTRY_COMPARE(done.size(), 1);
    const auto uris = done.front()[1].toMap().value("uris").toStringList();
    QCOMPARE(uris.size(), multiple ? 2 : 1);
    if (multiple) {
      QCOMPARE(uris.front(), localUri(joinPath(folder, "first")));
    }
    QCOMPARE(uris.back(), localUri(joinPath(folder, "second")));
  }
  void largeSelectionMembership() {
    QStandardItemModel source(10000, 1);
    Names paths;
    for (int row = 0; row < source.rowCount(); ++row) {
      paths.append("/test/" + QByteArray::number(row));
      source.setData(source.index(row, 0), paths.last(), DirectoryRoles::NativePathRole);
    }
    EntryFilter model;
    model.setSourceModel(&source);
    QSignalSpy changes(&model, &QAbstractItemModel::dataChanged);
    QVERIFY(model.updateSelection(paths));
    QVERIFY(!model.updateSelection(paths));
    QCOMPARE(changes.size(), 1);
    QCOMPARE(changes.first().last().value<QList<int>>(), QList<int>{EntryFilter::SelectedRole});
    for (int row = 0; row < source.rowCount(); ++row) {
      QVERIFY(model.index(row, 0).data(EntryFilter::SelectedRole).toBool());
    }
  }
  void nativeSelectionDistinguishesEqualDisplayNames() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    const auto first = joinPath(folder, QByteArray("entry") + static_cast<char>(0xfe));
    const auto second = joinPath(folder, QByteArray("entry") + static_cast<char>(0xff));
    writeFile(first);
    writeFile(second);
    auto options = folderOptions(folder);
    options.multiple = true;
    Controller controller(options);
    QSignalSpy done(&controller, &Controller::completed);
    QTRY_VERIFY(!controller.busy());
    for (int row = 0; row < controller.entries()->rowCount(); ++row) {
      const auto path = controller.entries()->index(row, 0).data(DirectoryRoles::NativePathRole).toByteArray();
      if (path == first || path == second) {
        controller.flushReconciliation();
        const auto revision = controller.preview_revision_;
        controller.toggle(row);
        QVERIFY(controller.entries()->index(row, 0).data(EntryFilter::SelectedRole).toBool());
        QCOMPARE(controller.preview_revision_, revision);
        QVERIFY(!controller.reconciliation_.isActive());
      }
    }
    QCOMPARE(controller.selection()->selected().size(), 2);
    controller.accept();
    QTRY_COMPARE(done.size(), 1);
    const auto uris = done.front()[1].toMap().value("uris").toStringList();
    QVERIFY(uris.contains(localUri(first)));
    QVERIFY(uris.contains(localUri(second)));
    QVERIFY(::unlink(first.constData()) == 0);
    QVERIFY(::unlink(second.constData()) == 0);
  }
  void saveFilesWireAndDestinationSelection() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    QVERIFY(QDir(temp.path()).mkdir("child"));
    TestPresenter presenter;
    Backend backend(QDBusConnection::sessionBus(), &presenter);
    QVERIFY(backend.start());
    const auto names = Names{QByteArray("same.txt\0", 9), QByteArray("same.txt\0", 9)};
    auto call = callChooser(clientBus(), "SaveFiles", "/test/many",
                            {{"current_folder", folder + '\0'}, {"files", QVariant::fromValue(names)}});
    QTRY_COMPARE(presenter.shown.size(), 1);
    auto* controller = presenter.shown.front();
    QTRY_VERIFY(!controller->busy());
    controller->toggle(findRow(*controller, "child"));
    controller->accept();
    QTRY_VERIFY(call.isFinished());
    QDBusPendingReply<uint, QVariantMap> reply(call);
    QCOMPARE(reply.argumentAt<0>(), 0U);
    QCOMPARE(reply.argumentAt<1>().value("uris").toStringList(),
             (QStringList{localUri(folder + "/child/same.txt"), localUri(folder + "/child/same (1).txt")}));
    QVERIFY(QDir(temp.filePath("child")).entryList(QDir::Files).isEmpty());
  }
  void cancelDuringValidationAndReuseHandle() {
    QTemporaryDir temp;
    TestPresenter presenter;
    Backend backend(QDBusConnection::sessionBus(), &presenter);
    QVERIFY(backend.start());
    auto call = callChooser(clientBus(), "SaveFile", "/test/race",
                            {{"current_folder", QFile::encodeName(temp.path())}, {"current_name", "new"}});
    QTRY_COMPARE(presenter.shown.size(), 1);
    auto* controller = presenter.shown.front();
    QTRY_VERIFY(!controller->busy());
    controller->accept();
    controller->cancel();
    QTRY_VERIFY(call.isFinished());
    QDBusPendingReply<uint, QVariantMap> reply(call);
    QCOMPARE(reply.argumentAt<0>(), 1U);
    QCOMPARE(backend.activeRequests(), 0);
    QVERIFY(!QFile::exists(temp.filePath("new")));
    auto reused = callChooser(clientBus(), "OpenFile", "/test/race");
    QTRY_COMPARE(presenter.shown.size(), 1);
    presenter.shown.front()->cancel();
    QTRY_VERIFY(reused.isFinished());
    QCOMPARE(backend.activeRequests(), 0);
  }
  void simultaneousDuplicateAndClose() {
    TestPresenter presenter;
    Backend backend(QDBusConnection::sessionBus(), &presenter);
    QVERIFY(backend.start());
    auto bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "broker");
    presenter.expected_handle = "/test/one";
    auto first = callChooser(bus, "OpenFile", "/test/one");
    QTRY_COMPARE(presenter.shown.size(), 1);
    QVERIFY(presenter.exported_before_show);
    auto second = callChooser(bus, "SaveFile", "/test/two");
    QTRY_COMPARE(backend.activeRequests(), 2);
    auto duplicate = callChooser(bus, "SaveFiles", "/test/one");
    QTRY_VERIFY(duplicate.isFinished());
    QDBusPendingReply<uint, QVariantMap> dup(duplicate);
    QCOMPARE(dup.argumentAt<0>(), 2U);
    auto close = closeRequest(bus, "/test/one");
    QTRY_VERIFY(close.isFinished());
    QTRY_VERIFY(first.isFinished());
    QDBusPendingReply<uint, QVariantMap> result(first);
    QCOMPARE(result.argumentAt<0>(), 1U);
    QCOMPARE(backend.activeRequests(), 1);
    QCOMPARE(presenter.shown.size(), 1);
    backend.shutdown();
    QTRY_VERIFY(second.isFinished());
    QDBusPendingReply<uint, QVariantMap> stopped(second);
    QCOMPARE(stopped.argumentAt<0>(), 2U);
    QCOMPARE(backend.activeRequests(), 0);
    QDBusConnection::disconnectFromBus("broker");
  }
  void brokerLossAndUnauthorizedClose() {
    TestPresenter presenter;
    Backend backend(QDBusConnection::sessionBus(), &presenter);
    QVERIFY(backend.start());
    auto broker = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "lost-broker");
    auto pending = callChooser(broker, "OpenFile", "/test/lost");
    QTRY_COMPARE(backend.activeRequests(), 1);
    auto denied = closeRequest(QDBusConnection::sessionBus(), "/test/lost");
    QTRY_VERIFY(denied.isFinished());
    QVERIFY(denied.reply().type() == QDBusMessage::ErrorMessage);
    QCOMPARE(backend.activeRequests(), 1);
    broker = QDBusConnection("invalid");
    QDBusConnection::disconnectFromBus("lost-broker");
    QTRY_COMPARE(backend.activeRequests(), 0);
    QVERIFY(presenter.shown.isEmpty());
  }
  void wireRoundTripAndIntrospection() {
    QTemporaryDir temp;
    TestPresenter presenter;
    Backend backend(QDBusConnection::sessionBus(), &presenter);
    QVERIFY(backend.start());
    auto broker = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "wire-broker");
    const Filters filters{
        {.name = "Named text filter", .patterns = {{.kind = 0, .value = "*.txt"}, {.kind = 1, .value = "text/plain"}}},
    };
    const Choices choices{
        {
            .id = "encoding",
            .label = "Encoding",
            .values = {{.id = "utf8", .label = "UTF-8"}, {.id = "latin", .label = "Latin"}},
            .selected = "latin",
        },
        {.id = "boolean", .label = "Flag", .values = {}, .selected = "true"},
    };
    auto call = callChooser(broker, "SaveFile", "/test/wire",
                            {
                                {"filters", QVariant::fromValue(filters)},
                                {"choices", QVariant::fromValue(choices)},
                                {"current_folder", QFile::encodeName(temp.path()) + '\0'},
                                {"current_name", "out.txt"},
                            });
    QTRY_COMPARE(presenter.shown.size(), 1);
    auto* controller = presenter.shown.front();
    QTRY_VERIFY(!controller->busy());
    controller->accept();
    QTRY_VERIFY(call.isFinished());
    QDBusPendingReply<uint, QVariantMap> reply(call);
    QVERIFY2(!reply.isError(), qPrintable(reply.error().message()));
    QCOMPARE(reply.argumentAt<0>(), 0U);
    const auto results = reply.argumentAt<1>();
    QCOMPARE(decode<Filter>(results.value("current_filter")), filters.front());
    QCOMPARE(decode<Pairs>(results.value("choices")), (Pairs{{"encoding", "latin"}, {"boolean", "true"}}));
    auto introspect = broker.asyncCall(
        QDBusMessage::createMethodCall(BusName, DesktopPath, "org.freedesktop.DBus.Introspectable", "Introspect"));
    QTRY_VERIFY(introspect.isFinished());
    const auto xml = introspect.reply().arguments().front().toString();
    QVERIFY(xml.contains("name=\"SaveFiles\""));
    QVERIFY(xml.contains("type=\"a{sv}\""));
    QMap<QString, QPair<QString, QString>> signatures;
    QXmlStreamReader reader(xml);
    QString method;
    while (!reader.atEnd()) {
      reader.readNext();
      if (reader.isStartElement() && reader.name() == "method") {
        const auto name = reader.attributes().value("name").toString();
        method = QStringList{"OpenFile", "SaveFile", "SaveFiles"}.contains(name) ? name : QString{};
        if (!method.isEmpty()) {
          signatures.insert(method, {});
        }
      } else if (reader.isStartElement() && reader.name() == "arg" && !method.isEmpty()) {
        auto& signature = signatures[method];
        const auto type = reader.attributes().value("type").toString();
        if (reader.attributes().value("direction") == "in") {
          signature.first += type;
        } else {
          signature.second += type;
        }
      } else if (reader.isEndElement() && reader.name() == "method") {
        method.clear();
      }
    }
    QVERIFY(!reader.hasError());
    QCOMPARE(signatures.size(), 3);
    for (const auto& signature : signatures) {
      QCOMPARE(signature.first, "osssa{sv}");
      QCOMPARE(signature.second, "ua{sv}");
    }
    QCOMPARE(call.reply().signature(), "ua{sv}");
    QDBusConnection::disconnectFromBus("wire-broker");
  }
  void presentationFailure() {
    TestPresenter presenter;
    presenter.fail = true;
    Backend backend(QDBusConnection::sessionBus(), &presenter);
    QVERIFY(backend.start());
    auto call = callChooser(clientBus(), "OpenFile", "/test/failure");
    QTRY_VERIFY(call.isFinished());
    QDBusPendingReply<uint, QVariantMap> reply(call);
    QCOMPARE(reply.argumentAt<0>(), 2U);
    QCOMPARE(backend.activeRequests(), 0);
  }
  void isolatedPreviewPresentation() {
    if (acceptanceRuntime.isEmpty()) {
      QFAIL("Explicit --image-runtime, --fixtures and --portal-bus required");
    }
    QVERIFY2(QGuiApplication::platformName() == "offscreen", "Native interaction remains manual");
    QVERIFY(QDir(acceptanceRuntime).exists());
    QVERIFY(!acceptanceBus.isEmpty());
    auto server = QDBusConnection::connectToBus(acceptanceBus, "preview-server");
    auto client = QDBusConnection::connectToBus(acceptanceBus, "preview-client");
    QVERIFY(server.isConnected() && client.isConnected());
    struct RecordingPresenter : QmlPresenter {
      Controller* current = nullptr;
      std::shared_ptr<std::atomic_int> sources = std::make_shared<std::atomic_int>(0);
      std::shared_ptr<std::atomic_int> caches = std::make_shared<std::atomic_int>(0);
      bool show(Controller* controller, const Options& options) override {
        current = controller;
        PreviewServiceTestAccess::stage(*controller->preview(),
                                        [source = sources, cache = caches](ThumbnailService::Stage stage) {
                                          if (stage == ThumbnailService::Stage::OriginalDecode) {
                                            ++*source;
                                          } else if (stage == ThumbnailService::Stage::CacheDecode) {
                                            ++*cache;
                                          }
                                        });
        return QmlPresenter::show(controller, options);
      }
    } presenter;
    Backend backend(server, &presenter, HolonightFileBrowser::ImageRuntimeOptions{.directory = acceptanceRuntime});
    QVERIFY(backend.start());
    for (int pass = 0; pass < 2; ++pass) {
      const auto sourceBefore = presenter.sources->load();
      const auto cacheBefore = presenter.caches->load();
      const auto handle = "/test/preview" + QString::number(pass);
      auto reply =
          callChooser(client, "OpenFile", handle, {{"current_folder", QFile::encodeName(acceptanceFixtures) + '\0'}});
      QTRY_VERIFY(backend.activeRequests() == 1 && presenter.current != nullptr);
      auto* controller = presenter.current;
      QTRY_VERIFY(!controller->busy());
      QQuickWindow* window = nullptr;
      for (auto* candidate : QGuiApplication::topLevelWindows()) {
        if (candidate->isVisible()) {
          window = qobject_cast<QQuickWindow*>(candidate);
        }
      }
      QVERIFY(window);
      window->resize(1100, 800);
      auto* frame = window->findChild<QQuickItem*>("previewImageArea");
      QVERIFY(frame);
      const auto rendered = [&](const QColor& color) {
        const auto image = window->grabWindow();
        const auto point = frame->mapToScene({frame->width() / 2, frame->height() / 2}).toPoint();
        return frame->isVisible() && image.rect().contains(point) && image.pixelColor(point) == color;
      };
      for (const auto& [name, color] : {
               std::pair{"01-red.png", QColor(Qt::red)},
               std::pair{"02-blue.png", QColor(Qt::blue)},
               std::pair{"01-red.png", QColor(Qt::red)},
               std::pair{"03-vector.svg", QColor(Qt::green)},
           }) {
        const auto cachedBefore = presenter.caches->load();
        const auto row = findRow(*controller, name);
        QVERIFY(row >= 0);
        controller->select(row);
        QTRY_VERIFY2_WITH_TIMEOUT(!controller->preview()->busy() && controller->preview()->hasImage(),
                                  qPrintable(controller->preview()->previewErrorMessage()), 5000);
        QTRY_VERIFY(rendered(color));
        if (QString::fromUtf8(name).endsWith(".png")) {
          QCOMPARE(controller->preview()->sourcePixelSize(), QSize(160, 80));
          QCOMPARE(controller->preview()->mimeType(), QString("image/png"));
          QVERIFY(controller->preview()->exifMake().isEmpty());
        }
        if (pass == 1 && QString::fromUtf8(name) == "03-vector.svg") {
          QVERIFY(presenter.caches->load() > cachedBefore);
        }
      }
      if (pass == 0) {
        QVERIFY(presenter.sources->load() > sourceBefore);
      } else {
        QCOMPARE(presenter.sources->load(), sourceBefore);
        QVERIFY(presenter.caches->load() > cacheBefore);
      }
      const auto selected = controller->selection()->selected();
      const auto cursor = controller->cursor();
      window->resize(800, 400);
      auto* toggle = window->findChild<QQuickItem*>("previewToggle");
      QVERIFY(toggle);
      QTRY_VERIFY(toggle->isVisible());
      QVERIFY(QMetaObject::invokeMethod(toggle, "clicked"));
      QTRY_VERIFY(rendered(Qt::green));
      QCOMPARE(controller->selection()->selected(), selected);
      QCOMPARE(controller->cursor(), cursor);
      auto closing = closeRequest(client, handle);
      QTRY_VERIFY(closing.isFinished() && reply.isFinished());
      QTRY_COMPARE(backend.activeRequests(), 0);
      QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
      presenter.current = nullptr;
    }
    backend.shutdown();
  }

  void isolatedSvgValidationAndGeometry() {
    QVERIFY2(!acceptanceRuntime.isEmpty(), "Explicit --image-runtime required");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto write = [&](const QString& name, const QByteArray& body) {
      QFile file(directory.filePath(name));
      const QByteArray svg = "<svg xmlns='http://www.w3.org/2000/svg' width='7.5' height='3.5'>" + body + "</svg>";
      return file.open(QIODevice::WriteOnly) && file.write(svg) == svg.size() && file.flush();
    };
    QVERIFY(write("vector.svg", "<rect width='8' height='4' fill='green'/>"));
    QVERIFY(write("linked.svg", "<image href='local.png'/>"));
    QVERIFY(write("remote.svg", "<image href='https://example.invalid/remote.png'/>"));

    std::atomic_int cacheChecks = 0;
    Controller controller(folderOptions(QFile::encodeName(directory.path())),
                          HolonightFileBrowser::ImageRuntimeOptions{.directory = acceptanceRuntime});
    QTRY_VERIFY(!controller.busy());
    auto* preview = controller.preview();
    PreviewServiceTestAccess::stage(*preview, [&](ThumbnailService::Stage stage) {
      if (stage == ThumbnailService::Stage::CacheInspect) {
        ++cacheChecks;
      }
    });
    preview->setRequestedSize(PreviewService::PreviewConsumer::Pane, {1375, 1375});
    const auto vector = findRow(controller, "vector.svg");
    QVERIFY(vector >= 0);
    controller.select(vector);
    QTRY_VERIFY_WITH_TIMEOUT(preview->hasImage(), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(preview->image().size(), QSize(1375, 642), 5000);
    QCOMPARE(preview->documentSize(), QSizeF(7.5, 3.5));

    for (const auto* name : {"linked.svg", "remote.svg"}) {
      const auto before = cacheChecks.load();
      const auto row = findRow(controller, name);
      QVERIFY(row >= 0);
      controller.select(row);
      QTRY_COMPARE_WITH_TIMEOUT(preview->previewErrorKind(), PreviewService::PreviewErrorKind::Unsupported, 5000);
      QVERIFY(!preview->hasImage());
      QCOMPARE(cacheChecks.load(), before);
    }
  }

  void isolatedPreviewErrors() {
    if (acceptanceRuntime.isEmpty()) {
      QFAIL("Explicit --image-runtime required");
    }
    QVERIFY(QGuiApplication::platformName() == "offscreen");
    QTemporaryDir directory;
    QVERIFY(QFile::copy(QDir(acceptanceFixtures).filePath("01-red.png"), directory.filePath("error.png")));
    for (bool timeout : {false, true}) {
      QmlPresenter presenter;
      Controller controller(
          folderOptions(QFile::encodeName(directory.path())),
          HolonightFileBrowser::ImageRuntimeOptions{.directory = timeout ? acceptanceRuntime : "/missing/runtime"});
      auto resume = std::make_shared<QSemaphore>();
      auto reached = std::make_shared<QSemaphore>();
      const auto release = qScopeGuard([&] { resume->release(); });
      if (timeout) {
        PreviewServiceTestAccess::beforeFull(*controller.preview(), [resume, reached] {
          reached->release();
          resume->tryAcquire(1, 8000);
        });
      }
      QVERIFY(presenter.show(&controller, folderOptions(QFile::encodeName(directory.path()))));
      QTRY_VERIFY(!controller.busy());
      if (timeout) {
        QTRY_VERIFY(reached->available() > 0);
      }
      QTRY_COMPARE_WITH_TIMEOUT(controller.preview()->previewErrorKind(),
                                timeout ? PreviewService::PreviewErrorKind::DecodeTimeout
                                        : PreviewService::PreviewErrorKind::RuntimeUnavailable,
                                5000);
      QVERIFY(!controller.preview()->hasImage());
      QQuickWindow* window = nullptr;
      for (auto* candidate : QGuiApplication::topLevelWindows()) {
        if (candidate->isVisible()) {
          window = qobject_cast<QQuickWindow*>(candidate);
        }
      }
      QVERIFY(window);
      window->resize(1100, 800);
      auto* caption = window->findChild<QQuickItem*>("previewErrorNotice");
      QVERIFY(caption);
      QTRY_VERIFY(caption->isVisible());
      window->resize(800, 400);
      auto* toggle = window->findChild<QQuickItem*>("previewToggle");
      QVERIFY(toggle);
      QTRY_VERIFY(toggle->isVisible());
      QVERIFY(QMetaObject::invokeMethod(toggle, "clicked"));
      QTRY_VERIFY(caption->isVisible());
      QSignalSpy retired(controller.preview(), &PreviewService::shutdownFinished);
      controller.stop();
      resume->release();
      QTRY_VERIFY(!retired.isEmpty());
      presenter.close(&controller);
      QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
      QVERIFY(!controller.preview()->hasImage());
    }
  }

  void previewFollowsCursorAndCancellation() {
    QVERIFY2(!acceptanceRuntime.isEmpty(), "Explicit --image-runtime required");
    QTemporaryDir dir;
    QImage image(16, 8, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(dir.filePath("a.png")));
    writeFile(QFile::encodeName(dir.filePath("b.txt")));
    auto options = folderOptions(QFile::encodeName(dir.path()));
    options.multiple = true;
    Controller controller(options, HolonightFileBrowser::ImageRuntimeOptions{.directory = acceptanceRuntime});
    QTRY_VERIFY(!controller.busy());
    const auto imageRow = findRow(controller, "a.png");
    const auto textRow = findRow(controller, "b.txt");
    QVERIFY(imageRow >= 0 && textRow >= 0);
    controller.toggle(textRow);
    const auto selected = controller.selection()->selected();
    controller.select(imageRow);
    QTRY_VERIFY(controller.preview()->hasImage());
    QCOMPARE(controller.preview()->name(), QString("a.png"));
    QCOMPARE(controller.selection()->selected(), selected);
    controller.select(textRow);
    QCOMPARE(controller.preview()->name(), QString("b.txt"));
    QTRY_VERIFY(!controller.preview()->busy());
    QVERIFY(!controller.preview()->hasImage());
    controller.cancel();
    QVERIFY(!controller.preview()->hasEntry());
  }

  void previewRetiresAfterRequestDestruction() {
    QVERIFY2(!acceptanceRuntime.isEmpty(), "Explicit --image-runtime required");
    QTemporaryDir dir;
    QVERIFY(QDir(dir.path()).mkdir("initial"));
    QImage image(32, 16, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(dir.filePath("pending.png")));
    QPointer<PreviewService> service;
    {
      Controller controller(folderOptions(QFile::encodeName(dir.path())),
                            HolonightFileBrowser::ImageRuntimeOptions{.directory = acceptanceRuntime});
      service = controller.preview();
      QTRY_VERIFY(!controller.busy());
      controller.setCursor(findRow(controller, "pending.png"));
      QVERIFY(service->busy());
    }
    // Cancellation retires the service after its worker, outside controller destruction.
    QVERIFY(!service.isNull());
    QVERIFY(!service->hasEntry());
    QTRY_VERIFY(service.isNull());
  }

  void compactPreviewCanBeRevealedWithoutChangingSelection() {
    QTemporaryDir dir;
    writeFile(QFile::encodeName(dir.filePath("image.png")));
    auto options = folderOptions(QFile::encodeName(dir.path()));
    QmlPresenter presenter;
    Controller controller(options);
    QVERIFY(presenter.show(&controller, options));
    QTRY_VERIFY(!controller.busy());
    QQuickWindow* window = nullptr;
    for (auto* candidate : QGuiApplication::topLevelWindows()) {
      if (candidate->isVisible()) {
        window = qobject_cast<QQuickWindow*>(candidate);
      }
    }
    if (window == nullptr) {
      QFAIL("Missing chooser window");
    }
    window->resize(1000, 600);
    auto* preview = window->findChild<QQuickItem*>("entryPreview");
    auto* toggle = window->findChild<QQuickItem*>("previewToggle");
    QVERIFY(preview && toggle);
    QTRY_VERIFY(preview->isVisible());
    window->resize(800, 400);
    QTRY_VERIFY(!preview->isVisible() && toggle->isVisible());
    controller.select(findRow(controller, "image.png"));
    auto* listing = window->findChild<QQuickItem*>("listing");
    QVERIFY(listing);
    QTRY_VERIFY(listing->property("currentItem").value<QObject*>());
    auto* entry = listing->property("currentItem").value<QObject*>();
    QVERIFY(entry->property("selected").toBool());
    QVERIFY(!entry->property("currentItemSelects").toBool());
    QVERIFY(entry->property("committedSelection").toBool());
    QCOMPARE(entry->property("secondaryForeground"), entry->property("contentForeground"));
    const auto cursor = controller.cursor();
    const auto selection = controller.selection()->selected();
    QVERIFY(QMetaObject::invokeMethod(toggle, "clicked"));
    QTRY_VERIFY(preview->isVisible());
    QCOMPARE(controller.selection()->selected(), selection);
    auto* drawer = window->findChild<QObject*>("previewDrawer");
    QVERIFY(drawer);
    QTRY_VERIFY(drawer->property("opened").toBool());
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!preview->isVisible());
    QVERIFY(window->isVisible());
    QVERIFY(QMetaObject::invokeMethod(toggle, "clicked"));
    QTRY_VERIFY(preview->isVisible());
    window->resize(1000, 400);
    QTRY_VERIFY(window->property("wide").toBool());
    QTRY_VERIFY(preview->isVisible());
    window->resize(800, 400);
    QTRY_VERIFY(!window->property("wide").toBool());
    QTRY_VERIFY(!preview->isVisible());
    QCOMPARE(controller.cursor(), cursor);
    QCOMPARE(controller.selection()->selected(), selection);
    presenter.close(&controller);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }

  void isolatedNotifications() {
    QTemporaryDir temp;
    auto options = folderOptions(QFile::encodeName(temp.path()));
    options.operation = Operation::Save;
    options.filters = {{.name = "All", .patterns = {}}, {.name = "Text", .patterns = {{.kind = 0, .value = "*.txt"}}}};
    options.choices = {
        {.id = "flag", .label = "Flag", .values = {}, .selected = "false"},
        {
            .id = "mode",
            .label = "Mode",
            .values = {{.id = "a", .label = "A"}, {.id = "b", .label = "B"}},
            .selected = "a",
        },
    };
    Controller controller(options);
    QTRY_VERIFY(!controller.busy());
    QSignalSpy busy(&controller, &Controller::busyChanged);
    QSignalSpy messages(&controller, &Controller::explanationChanged);
    QSignalSpy overwrite(&controller, &Controller::overwritePendingChanged);
    QSignalSpy filters(&controller, &Controller::filterIndexChanged);
    QSignalSpy names(&controller, &Controller::filenameChanged);
    QSignalSpy queries(&controller, &Controller::queryChanged);
    QSignalSpy choices(controller.choices(), &QAbstractItemModel::dataChanged);
    controller.setChoice(1, "b");
    controller.setChoice(1, "b");
    controller.setChoice(1, "missing");
    QCOMPARE(choices.size(), 1);
    QCOMPARE(choices.first().first().toModelIndex().row(), 1);
    QCOMPARE(choices.first().last().value<QList<int>>(), QList<int>{ChoiceModel::Selected});
    controller.setFilterIndex(1);
    controller.setFilterIndex(1);
    controller.search("same");
    controller.search("same");
    QCOMPARE(filters.size(), 1);
    QCOMPARE(queries.size(), 1);
    QCOMPARE(messages.size(), 0);
    controller.setFilename("bad/name");
    controller.setFilename("bad/name");
    QCOMPARE(names.size(), 1);
    controller.accept();
    controller.accept();
    QCOMPARE(messages.size(), 1);
    controller.setFilename("file.txt");
    QCOMPARE(messages.size(), 2);
    QCOMPARE(busy.size(), 0);
    QCOMPARE(overwrite.size(), 0);
    writeFile(joinPath(options.folder, "file.txt"));
    controller.accept();
    QTRY_VERIFY(controller.overwritePending());
    QCOMPARE(busy.size(), 2);
    QCOMPARE(overwrite.size(), 1);
    controller.setFilename("new.txt");
    QCOMPARE(overwrite.size(), 2);
    QVERIFY(!controller.overwritePending());
  }

  void additionalOptionsRemainScrollableAndPersist() {
    QTemporaryDir dir;
    auto options = folderOptions(QFile::encodeName(dir.path()));
    options.multiple = true;
    for (int index = 0; index < 30; ++index) {
      options.choices.append({
          .id = QString::number(index),
          .label = QString("A long caller option label ").repeated(8),
          .values = {},
          .selected = "false",
      });
    }
    QmlPresenter presenter;
    Controller controller(options);
    QVERIFY(presenter.show(&controller, options));
    QTRY_VERIFY(!controller.busy());
    QQuickWindow* window = nullptr;
    for (auto* candidate : QGuiApplication::topLevelWindows()) {
      if (candidate->isVisible()) {
        window = qobject_cast<QQuickWindow*>(candidate);
      }
    }
    QVERIFY(window);
    window->resize(600, 400);
    auto* toggle = window->findChild<QQuickItem*>("optionsToggle");
    auto* popup = window->findChild<QObject*>("optionsPopup");
    auto* scroll = window->findChild<QQuickItem*>("optionsScroll");
    QVERIFY(toggle && popup && scroll);
    QVERIFY(QMetaObject::invokeMethod(toggle, "clicked"));
    QTRY_VERIFY(popup->property("visible").toBool());
    QTRY_VERIFY(scroll->property("contentHeight").toReal() > scroll->height());
    auto* popupContent = qvariant_cast<QQuickItem*>(popup->property("contentItem"));
    QVERIFY(popupContent);
    auto* choice = findNamedItem(popupContent, "choice-0");
    QVERIFY(choice);
    choice->setProperty("checked", true);
    QVERIFY(QMetaObject::invokeMethod(choice, "clicked"));
    QCOMPARE(controller.choices()->index(0, 0).data(ChoiceModel::Selected).toString(), QString("true"));
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_VERIFY(!popup->property("visible").toBool());
    QVERIFY(window->isVisible());
    QVERIFY(QMetaObject::invokeMethod(toggle, "clicked"));
    QTRY_VERIFY(popup->property("visible").toBool());
    choice = findNamedItem(popupContent, "choice-0");
    QVERIFY(choice);
    QVERIFY(choice->property("checked").toBool());
    auto* flickable = qvariant_cast<QQuickItem*>(scroll->property("contentItem"));
    QVERIFY(flickable);
    flickable->setProperty("contentY", scroll->property("contentHeight").toReal() - scroll->height());
    auto* last = findNamedItem(popupContent, "choice-29");
    QVERIFY(last);
    QTRY_VERIFY(last->mapToScene(QPointF()).y() < window->height());
    const auto offset = flickable->property("contentY");
    last->setProperty("checked", true);
    QVERIFY(QMetaObject::invokeMethod(last, "clicked"));
    QCOMPARE(findNamedItem(popupContent, "choice-0"), choice);
    QCOMPARE(flickable->property("contentY"), offset);
    QCOMPARE(controller.choices()->index(29, 0).data(ChoiceModel::Selected).toString(), QString("true"));
    auto* accept = window->findChild<QQuickItem*>("accept");
    QVERIFY(accept);
    QVERIFY(accept->mapToScene(QPointF(accept->width(), accept->height())).x() <= window->width());
    presenter.close(&controller);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }

  void chooserIconArtworkAtDisplayScale() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QVERIFY(QDir(temp.path()).mkpath("entries/test-folder"));
    const QDir theme(temp.filePath("chooser-test-theme"));
    struct Variant {
      const char* directory;
      int size;
      int scale;
      Qt::GlobalColor color;
    };
    const std::array variants{
        Variant{.directory = "16", .size = 16, .scale = 1, .color = Qt::gray},
        Variant{.directory = "16@2", .size = 16, .scale = 2, .color = Qt::darkGray},
        Variant{.directory = "20", .size = 20, .scale = 1, .color = Qt::red},
        Variant{.directory = "20@2", .size = 20, .scale = 2, .color = Qt::black},
        Variant{.directory = "32", .size = 32, .scale = 1, .color = Qt::blue},
    };
    QByteArray metadata = "[Icon Theme]\nName=chooser-test-theme\nDirectories=16,20,32\nScaledDirectories=16@2,20@2\n";
    for (const auto& [directory, size, scale, color] : variants) {
      QVERIFY(theme.mkpath(directory));
      metadata += QByteArray("\n[") + directory + "]\nSize=" + QByteArray::number(size) +
                  "\nType=Fixed\nScale=" + QByteArray::number(scale) + '\n';
      QImage image(size * scale, size * scale, QImage::Format_ARGB32);
      image.fill(color);
      for (const auto* name : {"user-home", "folder"}) {
        QVERIFY(image.save(theme.filePath(QString::fromLatin1(directory) + '/' + name + ".png")));
      }
    }
    QFile index(theme.filePath("index.theme"));
    QVERIFY(index.open(QIODevice::WriteOnly));
    QCOMPARE(index.write(metadata), metadata.size());
    index.close();

    const auto previousPaths = QIcon::themeSearchPaths();
    const auto previousTheme = QIcon::themeName();
    const auto restoreTheme = qScopeGuard([&] {
      QIcon::setThemeSearchPaths(previousPaths);
      QIcon::setThemeName(previousTheme);
    });
    QIcon::setThemeSearchPaths({temp.path()});
    QIcon::setThemeName("chooser-test-theme");

    const auto options = folderOptions(QFile::encodeName(temp.filePath("entries")));
    Controller controller(options);
    QQuickWindow* window = nullptr;
    QmlPresenter presenter([&](QWindow* created, const QString& handle) {
      window = qobject_cast<QQuickWindow*>(created);
      return new WaylandParent(created, handle, created);
    });
    QVERIFY(presenter.show(&controller, options));
    QVERIFY(window);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    const auto scale = window->effectiveDevicePixelRatio();
    const auto expectedScale =
        qEnvironmentVariableIsSet("QT_SCALE_FACTOR") ? qgetenv("QT_SCALE_FACTOR").toDouble() : 1.0;
    QCOMPARE(scale, expectedScale);

    auto* places = window->findChild<QQuickItem*>("places");
    auto* listing = window->findChild<QQuickItem*>("listing");
    QVERIFY(places);
    QVERIFY(listing);
    QQuickItem* home = nullptr;
    QQuickItem* folder = nullptr;
    QTRY_VERIFY((home = findEntry(places, controller.places().first().toMap().value("name").toString())));
    QTRY_VERIFY((folder = findEntry(listing, "test-folder")));
    QQuickItem* placeIcon = nullptr;
    QQuickItem* folderIcon = nullptr;
    QTRY_VERIFY((placeIcon = findNamedItem(home, "placeIcon")));
    QTRY_VERIFY((folderIcon = findNamedItem(folder, "themeFileIcon")));
    for (const auto& [icon, extent] : {std::pair{placeIcon, 16}, std::pair{folderIcon, 32}}) {
      const QUrlQuery query(icon->property("source").toUrl());
      QCOMPARE(query.queryItemValue("logicalSize"), QString::number(extent));
      QVERIFY(!query.queryItemValue("revision").isEmpty());
      QCOMPARE(icon->size(), QSizeF(extent, extent));
    }

    // The solid artwork must fill the icon's physical bounds in the rendered chooser.
    const auto rendersArtwork = [&](QQuickItem* icon, int pixels, QColor color) {
      const auto capture = window->grabWindow();
      const auto origin = (icon->mapToScene(QPointF{}) * scale).toPoint();
      const QRect bounds(origin, QSize(pixels, pixels));
      return capture.rect().contains(bounds) && capture.pixelColor(bounds.center()) == color &&
             capture.pixelColor(bounds.topLeft() + QPoint(1, 1)) == color &&
             capture.pixelColor(bounds.bottomRight() - QPoint(1, 1)) == color;
    };
    QTRY_VERIFY(rendersArtwork(placeIcon, qRound(16 * scale), scale == 2.0 ? Qt::darkGray : Qt::gray));
    QTRY_VERIFY(rendersArtwork(folderIcon, qRound(32 * scale), Qt::blue));
  }

  void placesHighlightOnlyTheCurrentLocation() {
    QTemporaryDir temp;
    QTemporaryDir config;
    QVERIFY(QDir(temp.path()).mkdir("documents"));
    QFile userDirs(config.filePath("user-dirs.dirs"));
    QVERIFY(userDirs.open(QIODevice::WriteOnly));
    QVERIFY(userDirs.write("XDG_DOCUMENTS_DIR=\"" + QFile::encodeName(temp.filePath("documents")) + "\"\n") > 0);
    userDirs.close();
    const bool hadConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
    const auto previousConfig = qgetenv("XDG_CONFIG_HOME");
    const auto restoreConfig = qScopeGuard([&] {
      if (hadConfig) {
        qputenv("XDG_CONFIG_HOME", previousConfig);
      } else {
        qunsetenv("XDG_CONFIG_HOME");
      }
    });
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(config.path()));
    const auto options = folderOptions(QFile::encodeName(temp.path()));
    Controller controller(options);
    QmlPresenter presenter;
    QVERIFY(presenter.show(&controller, options));
    QTRY_VERIFY(!controller.busy());
    QQuickWindow* window = nullptr;
    for (auto* candidate : QGuiApplication::topLevelWindows()) {
      if (candidate->isVisible()) {
        window = qobject_cast<QQuickWindow*>(candidate);
      }
    }
    QVERIFY(window);
    auto* places = window->findChild<QQuickItem*>("places");
    QVERIFY(places);
    const auto entries = controller.places();
    QVERIFY(entries.size() >= 2);
    const auto home = entries.at(0).toMap();
    const auto next = entries.at(1).toMap();
    QQuickItem* homeDelegate = nullptr;
    QQuickItem* nextDelegate = nullptr;
    QTRY_VERIFY((homeDelegate = findEntry(places, home.value("name").toString())));
    QTRY_VERIFY((nextDelegate = findEntry(places, next.value("name").toString())));
    QVERIFY(!homeDelegate->property("selected").toBool());
    QVERIFY(!nextDelegate->property("selected").toBool());
    QVERIFY(QMetaObject::invokeMethod(homeDelegate, "clicked"));
    QTRY_COMPARE(controller.location(), home.value("path").toString());
    QTRY_VERIFY(homeDelegate->property("selected").toBool());
    QVERIFY(!nextDelegate->property("selected").toBool());
    QVERIFY(QMetaObject::invokeMethod(nextDelegate, "clicked"));
    QTRY_COMPARE(controller.location(), next.value("path").toString());
    QTRY_VERIFY(!homeDelegate->property("selected").toBool());
    QTRY_VERIFY(nextDelegate->property("selected").toBool());
    controller.goBack();
    QTRY_COMPARE(controller.location(), home.value("path").toString());
    QTRY_VERIFY(homeDelegate->property("selected").toBool());
    QVERIFY(!nextDelegate->property("selected").toBool());
    controller.navigate(temp.path());
    QTRY_VERIFY(!homeDelegate->property("selected").toBool());
    QVERIFY(!nextDelegate->property("selected").toBool());
    presenter.close(&controller);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }

  void qmlFilteredRowsStayConsistent() {
    QTemporaryDir temp;
    QVERIFY(QDir(temp.path()).mkdir("files"));
    const auto folder = QFile::encodeName(temp.filePath("files"));
    QStringList names;
    for (int index = 0; index < 100; ++index) {
      const auto name = QString("%1.%2").arg(index, 3, 10, QLatin1Char('0')).arg(index % 10 == 0 ? "dcm" : "txt");
      names.append(name);
      writeFile(joinPath(folder, name.toUtf8()));
    }
    const auto options = folderOptions(QFile::encodeName(temp.path()));
    Controller controller(options);
    QmlPresenter presenter;
    QVERIFY(presenter.show(&controller, options));
    QTRY_VERIFY(!controller.busy());
    QQuickWindow* window = nullptr;
    for (auto* candidate : QGuiApplication::topLevelWindows()) {
      if (candidate->isVisible()) {
        window = qobject_cast<QQuickWindow*>(candidate);
      }
    }
    QVERIFY(window);
    auto* listing = window->findChild<QQuickItem*>("listing");
    auto* search = window->findChild<QQuickItem*>("search");
    QVERIFY(listing && search);
    controller.activate(findRow(controller, "files"));
    QTRY_COMPARE(controller.location(), temp.filePath("files"));
    QTRY_VERIFY(!controller.busy());
    QTRY_COMPARE(controller.entries()->rowCount(), names.size());
    auto* content = qvariant_cast<QQuickItem*>(listing->property("contentItem"));
    QVERIFY(content);
    for (const auto& query : {
             QString("d"),
             QString("dc"),
             QString("dcm"),
             QString(),
             QString("dcm"),
             QString("no-match"),
             QString("dcm"),
             QString(),
         }) {
      QVERIFY(search->setProperty("text", query));
      QCOMPARE(controller.query(), query);
      QStringList expected;
      for (const auto& name : names) {
        if (name.contains(query)) {
          expected.append(name);
        }
      }
      QTRY_COMPARE(controller.entries()->rowCount(), expected.size());
      for (int row = 0; row < expected.size(); ++row) {
        const auto modelIndex = controller.entries()->index(row, 0);
        QCOMPARE(modelIndex.data(DirectoryRoles::NameRole).toString(), expected.at(row));
        QCOMPARE(modelIndex.data(DirectoryRoles::NativePathRole).toByteArray(),
                 joinPath(folder, expected.at(row).toUtf8()));
      }
      QTRY_COMPARE(listing->property("count").toInt(), expected.size());
      QTRY_VERIFY2(renderedRowsMatch(content, expected, controller.entries()),
                   qPrintable("Rendered rows disagree with filtered model for query: " + query));
    }
    presenter.close(&controller);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }

  void qmlFolderOpenAndKeyboardRecovery() {
    QTest::failOnWarning(QRegularExpression(".*image://icon/undefined.*"));
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    QVERIFY(QDir(temp.path()).mkdir("child"));
    writeFile(joinPath(folder, "child/a"));
    writeFile(joinPath(folder, "child/b"));
    Controller controller(folderOptions(folder));
    QmlPresenter presenter;
    QVERIFY(presenter.show(&controller, folderOptions(folder)));
    QTRY_VERIFY(!controller.busy());
    QQuickWindow* window = nullptr;
    for (auto* candidate : QGuiApplication::topLevelWindows()) {
      if (candidate->isVisible()) {
        window = qobject_cast<QQuickWindow*>(candidate);
      }
    }
    if (window == nullptr) {
      QFAIL("Chooser window was not created.");
      return;
    }
    auto* content = window->contentItem();
    QQuickItem* entry = nullptr;
    QTRY_VERIFY((entry = findEntry(content, "child")));
    auto* listing = window->findChild<QQuickItem*>("listing");
    QVERIFY(listing);
    entry->forceActiveFocus();
    QVERIFY(QMetaObject::invokeMethod(entry, "clicked"));
    QTRY_VERIFY(listing->hasActiveFocus());
    auto* accept = window->findChild<QQuickItem*>("accept");
    QVERIFY(accept);
    accept->forceActiveFocus();
    QVERIFY(QMetaObject::invokeMethod(accept, "clicked"));
    QTRY_COMPARE(controller.location(), temp.filePath("child"));
    QTRY_VERIFY(!controller.busy());
    auto* back = window->findChild<QQuickItem*>("historyBack");
    auto* forward = window->findChild<QQuickItem*>("historyForward");
    QVERIFY(back && forward);
    QTRY_VERIFY(back->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(back, "clicked"));
    QTRY_COMPARE(controller.location(), temp.path());
    QTRY_VERIFY(!controller.busy());
    QTRY_VERIFY(forward->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(forward, "clicked"));
    QTRY_COMPARE(controller.location(), temp.filePath("child"));
    QTRY_VERIFY(!controller.busy());
    QVERIFY(controller.explanation().isEmpty());
    verifyReopenedDirectoryKeyboard(window, listing, controller);
    presenter.close(&controller);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }
  void emptyFileSelectionExplainsRequiredType() {
    QTemporaryDir temp;
    auto options = folderOptions(QFile::encodeName(temp.path()));
    options.multiple = true;
    writeFile(joinPath(options.folder, "a"));
    Controller controller(options);
    QTRY_VERIFY(!controller.busy());
    controller.setCursor(findRow(controller, "a"));
    controller.accept();
    QTRY_COMPARE(controller.explanation(), QString("Select a file."));
  }
  // QtTest requires the _data suffix.
  // NOLINTNEXTLINE(readability-identifier-naming)
  void qmlBoundedDialog_data() {
    QTest::addColumn<bool>("save");
    QTest::addColumn<bool>("directory");
    QTest::addColumn<bool>("multiple");
    QTest::addColumn<QString>("purposeText");
    QTest::newRow("OpenFile") << false << false << false << QString("Open File");
    QTest::newRow("OpenFiles") << false << false << true << QString("Open Files");
    QTest::newRow("OpenFolder") << false << true << false << QString("Select Folder");
    QTest::newRow("OpenFolders") << false << true << true << QString("Select Folders");
    QTest::newRow("SaveFile") << true << false << false << QString("Save File");
    QTest::newRow("SaveFiles") << false << true << false << QString("Save Files");
  }
  void qmlBoundedDialog() {
    QFETCH(bool, save);
    QFETCH(bool, directory);
    QFETCH(bool, multiple);
    QFETCH(QString, purposeText);
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    for (int index = 0; index < 80; ++index) {
      writeFile(joinPath(folder, QByteArray::number(index)));
    }
    auto options = folderOptions(folder);
    options.directory = directory;
    options.multiple = multiple;
    options.filters = {{.name = "All files", .patterns = {{.kind = 0, .value = "*"}}}};
    if (purposeText == "Save Files") {
      options.operation = Operation::SaveMany;
    }
    if (save) {
      options.operation = Operation::Save;
      options.name = "new";
    }
    QmlPresenter presenter;
    Controller controller(options);
    QVERIFY(presenter.show(&controller, options));
    QTRY_VERIFY(!controller.busy());
    QQuickWindow* window = nullptr;
    for (auto* candidate : QGuiApplication::topLevelWindows()) {
      if (candidate->isVisible()) {
        window = qobject_cast<QQuickWindow*>(candidate);
      }
    }
    QVERIFY(window);
    QCOMPARE(window->type(), Qt::Dialog);
    const int limit = qMax(1, qMin(600, window->screen()->availableGeometry().height() - 48));
    QCOMPARE(window->width(), qMax(600, qMin(1160, window->screen()->availableGeometry().width() - 48)));
    QCOMPARE(window->height(), limit);
    QCOMPARE(window->maximumHeight(), limit);
    QCOMPARE(window->minimumHeight(), qMin(400, limit));
    auto* accept = window->findChild<QQuickItem*>("accept");
    auto* cancel = window->findChild<QQuickItem*>("cancel");
    auto* listing = window->findChild<QQuickItem*>("listing");
    QVERIFY(accept);
    QVERIFY(cancel);
    QVERIFY(listing);
    auto* purpose = window->findChild<QQuickItem*>("purpose");
    QVERIFY(purpose);
    QCOMPARE(purpose->property("title").toString(), purposeText);
    auto* places = window->findChild<QQuickItem*>("places");
    QVERIFY(places);
    auto* sidebar = window->findChild<QQuickItem*>("placesPanel");
    auto* previewDock = window->findChild<QQuickItem*>("previewDock");
    auto* toolbar = window->findChild<QQuickItem*>("toolbarSurface");
    QVERIFY(sidebar && previewDock && toolbar);
    QCOMPARE(sidebar->width(), 220);
    auto* back = window->findChild<QQuickItem*>("historyBack");
    auto* forward = window->findChild<QQuickItem*>("historyForward");
    auto* parentButton = window->findChild<QQuickItem*>("parentFolder");
    QVERIFY(back && forward && parentButton);
    QVERIFY(!back->isEnabled() && !forward->isEnabled());
    QVERIFY(!window->findChild<QQuickItem*>("showHidden"));
    for (const auto* name : {"purposeSurface", "toolbarSurface", "placesPanel", "previewDock", "footerSurface"}) {
      QCOMPARE(window->findChild<QQuickItem*>(name)->property("color"), sidebar->property("color"));
    }
    QCOMPARE(window->minimumWidth(), 600);
    for (int width : {1160, 800, 600}) {
      for (int height : {limit, window->minimumHeight()}) {
        window->resize(width, height);
        QTRY_COMPARE(toolbar->mapToScene(QPointF(toolbar->width(), 0)).x(), window->width());
        QCOMPARE(toolbar->mapToScene(QPointF()).x(), sidebar->width());
        if (width >= 900) {
          QTRY_COMPARE(previewDock->width(), sidebar->width());
          QVERIFY(previewDock->mapToScene(QPointF()).y() >= toolbar->mapToScene(QPointF(0, toolbar->height())).y());
        }
        for (auto* button : {accept, cancel}) {
          QTRY_VERIFY(button->isVisible() && button->height() > 0);
          QTRY_VERIFY(button->mapToScene(QPointF(0, button->height())).y() <= window->height());
        }
        QQuickItem* filter = nullptr;
        QTRY_VERIFY((filter = window->findChild<QQuickItem*>("filter")) && filter->isVisible());
        auto* form = window->findChild<QQuickItem*>("browserForm");
        QVERIFY(form);
        if (save || width < 900) {
          QTRY_VERIFY(form->isVisible());
          QVERIFY(filter->mapToScene(QPointF()).y() >= listing->mapToScene(QPointF(0, listing->height())).y());
        } else {
          QTRY_VERIFY(!form->isVisible());
          QVERIFY(filter->mapToScene(QPointF()).y() >= accept->mapToScene(QPointF()).y() - 8);
        }
        QTRY_VERIFY(listing->height() > 0);
        QTRY_VERIFY(listing->property("contentHeight").toReal() > listing->height());
        QVERIFY(QMetaObject::invokeMethod(listing, "positionViewAtEnd"));
        QTRY_VERIFY(listing->property("contentY").toReal() > 0);
      }
    }
    presenter.close(&controller);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }
  void sharedNavigationProfiles_data() {
    QTest::addColumn<bool>("vim");
    QTest::newRow("standard") << false;
    QTest::newRow("vim-navigation") << true;
  }
  void sharedNavigationProfiles() {
    QFETCH(bool, vim);
    QTemporaryDir config;
    const auto previous = qgetenv("XDG_CONFIG_HOME");
    const auto restore = qScopeGuard([&] {
      if (previous.isNull()) {
        qunsetenv("XDG_CONFIG_HOME");
      } else {
        qputenv("XDG_CONFIG_HOME", previous);
      }
    });
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(config.path()));
    QDir().mkpath(config.filePath("holonight"));
    QFile preferences(config.filePath("holonight/config.toml"));
    QVERIFY(preferences.open(QIODevice::WriteOnly));
    preferences.write(vim ? "[input]\nnavigation = 'vim-navigation'\n" : "[input]\nnavigation = 'standard'\n");
    preferences.close();
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    for (const auto* name : {"a", "b", "c"}) {
      writeFile(joinPath(folder, name));
    }
    auto options = folderOptions(folder);
    options.multiple = true;
    Controller controller(options);
    QmlPresenter presenter;
    QVERIFY(presenter.show(&controller, options));
    QTRY_VERIFY(!controller.busy());
    QQuickWindow* window = nullptr;
    for (auto* candidate : QGuiApplication::topLevelWindows()) {
      if (candidate->isVisible()) {
        window = qobject_cast<QQuickWindow*>(candidate);
      }
    }
    QVERIFY(window);
    auto* listing = window->findChild<QQuickItem*>("listing");
    QVERIFY(listing);
    listing->forceActiveFocus();
    controller.setCursor(0);
    QTest::keyClick(window, Qt::Key_J);
    QCOMPARE(controller.cursor(), vim ? 1 : 0);
    QTest::keyClick(window, Qt::Key_End);
    QCOMPARE(controller.cursor(), 2);
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(controller.cursor(), 2);
    QTest::keyClick(window, Qt::Key_Home);
    QCOMPARE(controller.cursor(), 0);
    QTest::keyClick(window, Qt::Key_J, Qt::AltModifier);
    QCOMPARE(controller.cursor(), 0);
    if (vim) {
      QTest::keyClick(window, Qt::Key_2);
      QTest::keyClick(window, Qt::Key_J);
      QCOMPARE(controller.cursor(), 2);
      QTest::keyClick(window, Qt::Key_G);
      QTest::keyClick(window, Qt::Key_G);
      QCOMPARE(controller.cursor(), 0);
    }
    QTest::keyClick(window, Qt::Key_Space);
    const auto selected = controller.selection()->selected();
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(controller.selection()->selected(), selected);
    QTest::keyClick(window, Qt::Key_D, Qt::AltModifier);
    auto* location = window->findChild<QQuickItem*>("location");
    QTRY_VERIFY(location->hasActiveFocus());
    const int cursor = controller.cursor();
    QTest::keyClick(window, Qt::Key_J);
    QCOMPARE(controller.cursor(), cursor);
    QSignalSpy finished(&controller, &Controller::completed);
    QTest::keyClick(window, Qt::Key_Escape);
    QTRY_COMPARE(finished.size(), 1);
    presenter.close(&controller);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }

  void qmlKeyboardAndFilenameFocus() {
    QTemporaryDir temp;
    const auto folder = QFile::encodeName(temp.path());
    writeFile(joinPath(folder, "a"));
    writeFile(joinPath(folder, "b"));
    writeFile(joinPath(folder, ".hidden"));
    QmlPresenter presenter;
    auto options = folderOptions(folder);
    options.multiple = true;
    Controller controller(options);
    QVERIFY(presenter.show(&controller, options));
    QTRY_VERIFY(!controller.busy());
    QQuickWindow* window = nullptr;
    for (auto* candidate : QGuiApplication::topLevelWindows()) {
      if (candidate->isVisible()) {
        window = qobject_cast<QQuickWindow*>(candidate);
      }
    }
    QVERIFY(window);
    QVERIFY(!window->findChild<QQuickItem*>("showHidden"));
    QCOMPARE(findRow(controller, ".hidden"), -1);
    window->findChild<QQuickItem*>("listing")->forceActiveFocus();
    QTest::keyClick(window, Qt::Key_H, Qt::ControlModifier);
    QTRY_VERIFY(findRow(controller, ".hidden") >= 0);
    QTest::keyClick(window, Qt::Key_H, Qt::ControlModifier);
    QTRY_COMPARE(findRow(controller, ".hidden"), -1);
    QVERIFY(!controller.hiddenVisible());
    auto* listing = window->findChild<QQuickItem*>("listing");
    QVERIFY(listing);
    controller.setCursor(findRow(controller, "a"));
    auto* accept = window->findChild<QQuickItem*>("accept");
    QVERIFY(accept);
    accept->forceActiveFocus();
    QVERIFY(QMetaObject::invokeMethod(accept, "clicked"));
    QTRY_COMPARE(controller.explanation(), QString("Select a file."));
    QQuickItem* clickedEntry = nullptr;
    QTRY_VERIFY((clickedEntry = findEntry(window->contentItem(), "a")));
    clickedEntry->forceActiveFocus();
    QVERIFY(QMetaObject::invokeMethod(clickedEntry, "clicked"));
    QTRY_VERIFY(listing->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(controller.cursor(), findRow(controller, "b"));
    controller.setCursor(findRow(controller, "a"));
    QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
    const auto selection = controller.selection()->selected();
    QVERIFY(!selection.isEmpty());
    controller.select(findRow(controller, "b"));
    QCOMPARE(controller.selection()->selected(), selection);
    controller.setCursor(findRow(controller, "a"));
    QTest::keyClick(window, Qt::Key_Down);
    QCOMPARE(controller.selection()->selected(), selection);
    QCOMPARE(controller.cursor(), findRow(controller, "b"));
    QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
    QTRY_VERIFY(window->findChild<QQuickItem*>("location")->hasActiveFocus());
    presenter.close(&controller);
    options.operation = Operation::Save;
    options.name = "new";
    Controller save(options);
    QVERIFY(presenter.show(&save, options));
    QTRY_VERIFY(!save.busy());
    window = nullptr;
    for (auto* candidate : QGuiApplication::topLevelWindows()) {
      if (candidate->isVisible()) {
        window = qobject_cast<QQuickWindow*>(candidate);
      }
    }
    QVERIFY(window);
    QTRY_VERIFY(window->findChild<QQuickItem*>("filename")->hasActiveFocus());
    presenter.close(&save);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }
};
// NOLINTEND(readability-convert-member-functions-to-static)
int main(int argc, char** argv) {
  QGuiApplication app(argc, argv);
  QQuickStyle::setStyle("Holonight");
  PortalTests tests;
  auto arguments = QGuiApplication::arguments();
  for (const auto& [option, destination] : {
           std::pair{"--image-runtime", &acceptanceRuntime},
           std::pair{"--fixtures", &acceptanceFixtures},
           std::pair{"--portal-bus", &acceptanceBus},
       }) {
    const auto index = arguments.indexOf(option);
    if (index >= 0) {
      if (index + 1 >= arguments.size()) {
        return 1;
      }
      *destination = arguments.takeAt(index + 1);
      arguments.removeAt(index);
    }
  }
  return QTest::qExec(&tests, arguments);
}
#include "test_portal.moc"
