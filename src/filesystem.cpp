#include "filesystem.h"

#include <QHash>
#include <QSet>

#include <HolonightFileBrowser/native_path.h>
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>

namespace Portal {
QByteArray unterminate(QByteArray value) {
  if (value.endsWith('\0')) {
    value.chop(1);
  }
  return value;
}
bool validName(const QByteArray& name) {
  return !name.isEmpty() && name != "." && name != ".." && !name.contains('/') && !name.contains('\0');
}
bool absolutePath(const QByteArray& path) { return path.startsWith('/') && !path.contains('\0'); }
bool directoryExists(const QByteArray& path) {
  struct stat metadata{};
  return absolutePath(path) && ::stat(path.constData(), &metadata) == 0 && S_ISDIR(metadata.st_mode);
}
QByteArray parentPath(const QByteArray& value) {
  QByteArray path = value;
  while (path.size() > 1 && path.endsWith('/')) {
    path.chop(1);
  }
  const auto slash = path.lastIndexOf('/');
  return slash <= 0 ? QByteArray("/") : path.left(slash);
}
QByteArray joinPath(const QByteArray& folder, const QByteArray& name) {
  return folder + (folder.endsWith('/') ? "" : "/") + name;
}
QString localUri(const QByteArray& path) { return HolonightFileBrowser::localUrl(path).toString(QUrl::FullyEncoded); }
namespace {
ValidationResult validateOpen(bool directory, const QList<QByteArray>& paths,
                              const std::shared_ptr<std::atomic_bool>& cancelled) {
  for (const auto& path : paths) {
    if (cancelled->load()) {
      return std::unexpected(ValidationError::Cancelled);
    }
    struct stat metadata{};
    if (::stat(path.constData(), &metadata) != 0 || directory != S_ISDIR(metadata.st_mode)) {
      return std::unexpected(ValidationError::Unavailable);
    }
  }
  return ValidatedPaths{.paths = paths};
}
ValidationResult validateSave(const QByteArray& path) {
  const auto name = path.mid(path.lastIndexOf('/') + 1);
  if (!validName(name)) {
    return std::unexpected(ValidationError::InvalidName);
  }
  struct stat metadata{};
  const bool exists = ::lstat(path.constData(), &metadata) == 0;
  if (!exists && errno != ENOENT) {
    return std::unexpected(ValidationError::InspectionFailed);
  }
  struct stat target{};
  if (exists &&
      (::stat(path.constData(), &target) != 0 || S_ISDIR(target.st_mode) || ::access(path.constData(), W_OK) != 0)) {
    return std::unexpected(ValidationError::NotWritable);
  }
  return ValidatedPaths{.paths = {path}, .overwrite = exists};
}
QByteArray numberedName(const QByteArray& name, int number) {
  auto dot = name.lastIndexOf('.');
  if (dot <= 0) {
    dot = name.size();
  }
  return name.left(dot) + " (" + QByteArray::number(number) + ")" + name.mid(dot);
}
ValidationResult validateMany(const QByteArray& folder, const Names& names,
                              const std::shared_ptr<std::atomic_bool>& cancelled, qsizetype* probes) {
  if (names.isEmpty()) {
    return std::unexpected(ValidationError::MissingNames);
  }
  ValidatedPaths result;
  QSet<QByteArray> used;
  QHash<QByteArray, int> nextSuffix;
  for (const auto& supplied : names) {
    const auto name = unterminate(supplied);
    if (!validName(name)) {
      return std::unexpected(ValidationError::InvalidComponent);
    }
    auto& next = nextSuffix[name];
    for (;;) {
      if (cancelled->load()) {
        return std::unexpected(ValidationError::Cancelled);
      }
      const int number = next++;
      const auto path = joinPath(folder, number == 0 ? name : numberedName(name, number));
      if (used.contains(path)) {
        continue;
      }
      if (probes != nullptr) {
        ++*probes;
      }
      struct stat metadata{};
      const bool exists = ::lstat(path.constData(), &metadata) == 0;
      if (!exists && errno != ENOENT) {
        return std::unexpected(ValidationError::InspectionFailed);
      }
      if (!exists) {
        used.insert(path);
        result.paths.append(path);
        break;
      }
    }
  }
  return result;
}
}  // namespace
ValidationResult validate(Operation operation, bool directory, const QList<QByteArray>& paths, const Names& names,
                          const std::shared_ptr<std::atomic_bool>& cancelled, qsizetype* probes) {
  if (cancelled->load()) {
    return std::unexpected(ValidationError::Cancelled);
  }
  if (paths.isEmpty()) {
    return std::unexpected(directory ? ValidationError::SelectFolder : ValidationError::SelectFile);
  }
  for (const auto& path : paths) {
    if (!absolutePath(path)) {
      return std::unexpected(ValidationError::NotAbsolute);
    }
  }
  if (operation == Operation::Open) {
    return validateOpen(directory, paths, cancelled);
  }
  const auto folder = operation == Operation::Save ? parentPath(paths.front()) : paths.front();
  if (!directoryExists(folder) || ::access(folder.constData(), W_OK | X_OK) != 0) {
    return std::unexpected(ValidationError::InvalidFolder);
  }
  if (cancelled->load()) {
    return std::unexpected(ValidationError::Cancelled);
  }
  return operation == Operation::Save ? validateSave(paths.front()) : validateMany(folder, names, cancelled, probes);
}
}  // namespace Portal
