#pragma once

#include "wire.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QObject>
#include <QPointer>

#include <functional>
#include <memory>

namespace Portal {
class AccessRequest;

class AccessDialog : public QObject {
 public:
  using QObject::QObject;
  virtual bool show(const QVariantMap& properties, bool modal) = 0;
  virtual void clear() = 0;
  virtual void close() = 0;

  std::function<void(Pairs)> allow;
  std::function<void(uint)> reject;
  std::function<void()> presented;
  std::function<void(QString)> failed;
};

class AccessPortal final : public QObject {
 public:
  using DialogFactory = std::function<std::unique_ptr<AccessDialog>()>;
  explicit AccessPortal(DialogFactory factory = {});
  ~AccessPortal() override;

  static QString introspection();
  bool handleMessage(const QDBusMessage& message, QDBusConnection connection, bool stopping, bool captureActive);
  bool blocksCapture() const;
  std::function<void()> matchCapture(const QString& owner, const QString& handle);
  void shutdown();

 private:
  DialogFactory factory_;
  QPointer<AccessRequest> active_;
};
}  // namespace Portal
