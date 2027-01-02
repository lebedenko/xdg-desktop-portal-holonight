#include "app_chooser.h"

#include "filesystem.h"

#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QLocale>
#include <QMimeDatabase>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QtConcurrent>

#include <HolonightFileBrowser/icon_name_resolver.h>
#include <memory>
#include <sys/stat.h>

// GDBusSignalInfo uses the Qt keyword signals as a field name.
#pragma push_macro("signals")
#undef signals
#include <gio/gdesktopappinfo.h>
#pragma pop_macro("signals")

namespace Portal {
namespace {
using Application = std::unique_ptr<GDesktopAppInfo, decltype(&g_object_unref)>;
Application application(const QString& appId) {
  if (appId.contains('/') || appId.contains(QChar::Null) || appId == "." || appId == "..") {
    return {nullptr, g_object_unref};
  }
  const auto desktop = appId.endsWith(".desktop") ? appId : appId + ".desktop";
  return {g_desktop_app_info_new(desktop.toUtf8().constData()), g_object_unref};
}
QString desktopId(GAppInfo* app) { return QString::fromUtf8(g_app_info_get_id(app)); }
QString iconName(GAppInfo* app) {
  auto* icon = g_app_info_get_icon(app);
  if (G_IS_THEMED_ICON(icon)) {
    return QString::fromUtf8(*g_themed_icon_get_names(G_THEMED_ICON(icon)));
  }
  if (G_IS_FILE_ICON(icon)) {
    const auto path =
        std::unique_ptr<char, decltype(&g_free)>(g_file_get_path(g_file_icon_get_file(G_FILE_ICON(icon))), g_free);
    return QString::fromUtf8(path.get());
  }
  return {};
}
QString fileIcon(const QMimeType& type, const QString& name) {
  QStringList candidates;
  if (type.isValid() && !type.isDefault()) {
    candidates << type.iconName() << type.genericIconName();
  }
  candidates += IconNameResolver::candidateIconNames(S_IFREG, name);
  const auto generic = IconNameResolver::genericFallbackName(false);
  candidates.removeAll(generic);
  candidates.removeAll(QString{});
  candidates.removeDuplicates();
  candidates.append(generic);
  return candidates.join(IconNameResolver::kChainSeparator);
}
struct FileInfo {
  QByteArray path;
  struct stat metadata{};
};
FileInfo fileInfo(const QByteArray& path) {
  FileInfo info;
  if (::stat(path.constData(), &info.metadata) == 0 && S_ISREG(info.metadata.st_mode)) {
    info.path = path;
  }
  return info;
}
}  // namespace

AppChooser::AppChooser(const QStringList& choices, const QVariantMap& options,
                       HolonightFileBrowser::ImageRuntimeOptions runtime)
    : preview_(new PreviewService(std::move(runtime))), last_choice_(options.value("last_choice").toString()) {
  const auto mime = options.value("content_type").toString();
  details_["type"] = mime;
  const auto uri = options.value("uri").toString();
  const auto filename = options.value("filename").toString();
  const auto name = filename.isEmpty() ? QUrl(uri).fileName() : filename;
  details_["name"] = name;
  if (details_["name"].toString().isEmpty()) {
    details_["name"] = uri;
  }
  static const QRegularExpression validMime("^[a-zA-Z0-9][a-zA-Z0-9!#$&^_.+-]*/[a-zA-Z0-9][a-zA-Z0-9!#$&^_.+-]*$");
  QMimeType type;
  if (validMime.match(mime).hasMatch() && !mime.startsWith("x-scheme-handler/") && !mime.startsWith("inode/")) {
    type = QMimeDatabase().mimeTypeForName(mime);
    if (type.isValid()) {
      content_type_ = type.name();
      details_["description"] = type.comment();
    }
  }
  details_["iconName"] = fileIcon(type, name);
  deadline_.setSingleShot(true);
  connect(&deadline_, &QTimer::timeout, this, [this] { finish(pending_.generation, {}); });
  resolve(choices, true);
  loadFile(uri);
}

AppChooser::~AppChooser() { stop(); }

void AppChooser::stop() {
  if (state_ == State::Stopped) {
    return;
  }
  discardAttempt();
  state_ = State::Stopped;
  preview_->clear();
  connect(preview_, &PreviewService::shutdownFinished, preview_, &QObject::deleteLater);
  preview_->shutdown();
}

void AppChooser::loadFile(const QString& uri) {
  const QUrl url(uri, QUrl::StrictMode);
  if (!url.isValid() || !url.isLocalFile() || !url.authority().isEmpty() || url.hasQuery() || url.hasFragment()) {
    return;
  }
  const auto path = QByteArray::fromPercentEncoding(url.path(QUrl::FullyEncoded).toLatin1());
  if (!path.startsWith('/') || path.contains('\0')) {
    return;
  }
  auto* watcher = new QFutureWatcher<FileInfo>(this);
  connect(watcher, &QFutureWatcher<FileInfo>::finished, this, [this, watcher] {
    const auto info = watcher->result();
    watcher->deleteLater();
    if (state_ == State::Stopped || info.path.isEmpty()) {
      return;
    }
    const auto separator = info.path.lastIndexOf('/');
    const auto name = QString::fromUtf8(info.path.mid(separator + 1));
    const auto modified = QDateTime::fromSecsSinceEpoch(info.metadata.st_mtime);
    details_["name"] = name;
    const auto icon = fileIcon(QMimeDatabase().mimeTypeForName(content_type_), name);
    details_["iconName"] = icon;
    const auto folder = parentPath(info.path);
    const auto home = QFile::encodeName(QDir::homePath());
    const bool inHome = folder == home || folder.startsWith(home + '/');
    details_["location"] = QString::fromUtf8(inHome ? "~" + folder.mid(home.size()) : folder);
    details_["size"] = QLocale().formattedDataSize(info.metadata.st_size);
    details_["modified"] = QLocale().toString(modified, QLocale::ShortFormat);
    preview_->setTarget(QString::fromUtf8(info.path), false, info.metadata.st_size, modified, info.metadata.st_mode,
                        false, {}, icon, 1, name, info.path);
    emit detailsChanged();
  });
  watcher->setFuture(QtConcurrent::run(fileInfo, path));
}

void AppChooser::update(const QStringList& choices) {
  if (state_ != State::Stopped) {
    resolve(choices, false);
  }
}

QString AppChooser::defaultHandler(QSet<QString>& recommended) {
  QString defaultId;
  if (!content_type_.isEmpty()) {
    const auto type = content_type_.toUtf8();
    auto* handler = g_app_info_get_default_for_type(type.constData(), FALSE);
    if (handler != nullptr) {
      defaultId = desktopId(handler);
      details_["handler"] = QString::fromUtf8(g_app_info_get_display_name(handler));
      g_object_unref(handler);
    } else {
      details_.remove("handler");
    }
    auto* apps = g_app_info_get_recommended_for_type(type.constData());
    for (auto* item = apps; item != nullptr; item = item->next) {
      recommended.insert(desktopId(G_APP_INFO(item->data)));
    }
    g_list_free_full(apps, g_object_unref);
  }
  return defaultId;
}

void AppChooser::resolve(const QStringList& choices, bool initial) {
  QSet<QString> recommended;
  const auto defaultId = defaultHandler(recommended);
  QSet<QString> seen;
  QVariantList preferred;
  QVariantList other;
  QString offeredDefault;
  for (const auto& appId : choices) {
    if (appId.isEmpty() || seen.contains(appId)) {
      continue;
    }
    seen.insert(appId);
    const auto desktop = application(appId);
    auto* app = G_APP_INFO(desktop.get());
    const bool resolved = app != nullptr;
    const bool current = resolved && !defaultId.isEmpty() && desktopId(app) == defaultId;
    const bool suggested = resolved && (current || recommended.contains(desktopId(app)));
    if (current && offeredDefault.isEmpty()) {
      offeredDefault = appId;
    }
    const auto name = resolved ? QString::fromUtf8(g_app_info_get_display_name(app)) : appId;
    const auto description = resolved ? QString::fromUtf8(g_app_info_get_description(app)) : QString{};
    const auto icon = resolved ? iconName(app) : QString{};
    QVariantMap row{
        {"appId", appId},           {"name", name},         {"description", description}, {"icon", icon},
        {"recommended", suggested}, {"isDefault", current}, {"resolved", resolved},
    };
    (suggested ? preferred : other).append(row);
  }
  applications_ = preferred + other;
  if (initial) {
    selected_ = seen.contains(last_choice_) ? last_choice_ : offeredDefault;
    if (selected_.isEmpty() && !applications_.isEmpty()) {
      selected_ = applications_.first().toMap().value("appId").toString();
    }
  } else if (!seen.contains(selected_)) {
    selected_.clear();
  }
  error_.clear();
  refresh();
  emit detailsChanged();
}

void AppChooser::filter(const QString& query, int group) {
  query_ = query.trimmed();
  group_ = group;
  refresh();
}

void AppChooser::refresh() {
  rows_.clear();
  for (const auto& item : applications_) {
    const auto row = item.toMap();
    if (group_ != 0 && row.value("recommended").toBool() != (group_ == 1)) {
      continue;
    }
    if (row.value("name").toString().contains(query_, Qt::CaseInsensitive) ||
        row.value("description").toString().contains(query_, Qt::CaseInsensitive) ||
        row.value("appId").toString().contains(query_, Qt::CaseInsensitive)) {
      rows_.append(item);
    }
  }
  if (state_ == State::Activating && std::ranges::none_of(rows_, [this](const auto& item) {
        return item.toMap().value("appId").toString() == pending_.id;
      })) {
    discardAttempt();
  }
  emit rowsChanged();
  emit selectionChanged();
}

bool AppChooser::canOpen() const {
  return state_ == State::Idle && !selected_.isEmpty() && std::ranges::any_of(rows_, [this](const auto& item) {
           return item.toMap().value("appId").toString() == selected_;
         });
}

bool AppChooser::canPersist() const {
  return canOpen() && !content_type_.isEmpty() && std::ranges::any_of(rows_, [this](const auto& item) {
           const auto row = item.toMap();
           return row.value("appId").toString() == selected_ && row.value("resolved").toBool();
         });
}

void AppChooser::select(const QString& appId) {
  if (state_ != State::Idle || appId == selected_ || appId.isEmpty()) {
    return;
  }
  for (const auto& item : rows_) {
    if (item.toMap().value("appId").toString() == appId) {
      selected_ = appId;
      error_.clear();
      emit selectionChanged();
      return;
    }
  }
}

void AppChooser::open(bool persist) {
  if (!canOpen()) {
    return;
  }
  state_ = State::Activating;
  pending_ = {selected_, persist, ++generation_};
  deadline_.start(400);
  emit selectionChanged();
  emit activationRequested(generation_);
}

void AppChooser::discardAttempt() {
  deadline_.stop();
  pending_ = {};
  state_ = State::Idle;
}

void AppChooser::finish(quint64 generation, const QString& token) {
  if (state_ != State::Activating || generation != pending_.generation) {
    return;
  }
  const auto attempt = pending_;
  discardAttempt();
  if (selected_ != attempt.id || !canOpen()) {
    emit selectionChanged();
    return;
  }
  if (attempt.persist) {
    const auto app = application(selected_);
    GError* failure = nullptr;
    if (!canPersist() || !app ||
        g_app_info_set_as_default_for_type(G_APP_INFO(app.get()), content_type_.toUtf8().constData(), &failure) ==
            FALSE) {
      error_ = tr("Could not save the default application. Try again or uncheck the box to open once.");
      g_clear_error(&failure);
      emit selectionChanged();
      return;
    }
  }
  QVariantMap result{{"choice", selected_}};
  if (!token.isEmpty()) {
    result["activation_token"] = token;
  }
  stop();
  emit completed(0, result);
}

void AppChooser::cancel() {
  if (state_ != State::Stopped) {
    stop();
    emit completed(1, {});
  }
}
}  // namespace Portal
