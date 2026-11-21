#pragma once

#include <QDBusConnection>
#include <QDBusMessage>
#include <QObject>
#include <QPointer>

#include <functional>

class QColor;
class QImage;

namespace Portal {
class ScreenshotRequest;

class ScreenshotPortal final : public QObject {
 public:
  enum class Target { Desktop, Area, Choice, Color };
  using ImageResult = std::function<void(const QImage&)>;
  using ColorResult = std::function<void(const QColor&)>;
  using EndReview = std::function<void(uint)>;
  using Capture = std::function<void(ImageResult)>;
  using Review = std::function<void(Target, const QString&, const QImage&, ImageResult, ColorResult, EndReview)>;

  explicit ScreenshotPortal(Capture capture = {}, Review review = {});
  ~ScreenshotPortal() override;
  static QString introspection();
  bool handleMessage(const QDBusMessage& message, QDBusConnection connection, bool stopping);
  void shutdown();

 private:
  Capture capture_;
  Review review_;
  QPointer<ScreenshotRequest> active_;
};
}  // namespace Portal
