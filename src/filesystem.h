#pragma once
#include "wire.h"

#include <atomic>
#include <expected>
#include <memory>

namespace Portal {
QByteArray unterminate(QByteArray value);
bool validName(const QByteArray& name);
bool absolutePath(const QByteArray& path);
bool directoryExists(const QByteArray& path);
QByteArray parentPath(const QByteArray& value);
QByteArray joinPath(const QByteArray& folder, const QByteArray& name);
QString localUri(const QByteArray& path);
enum class ValidationError : std::uint8_t {
  Unavailable,
  InvalidName,
  InspectionFailed,
  NotWritable,
  MissingNames,
  InvalidComponent,
  NotAbsolute,
  InvalidFolder,
  SelectFolder,
  SelectFile,
  Cancelled,
};
struct ValidatedPaths {
  QList<QByteArray> paths;
  bool overwrite = false;
};
using ValidationResult = std::expected<ValidatedPaths, ValidationError>;
ValidationResult validate(Operation operation, bool directory, const QList<QByteArray>& paths, const Names& names,
                          const std::shared_ptr<std::atomic_bool>& cancelled, qsizetype* probes = nullptr);
}  // namespace Portal
