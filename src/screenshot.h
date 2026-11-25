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
class AccessPortal;

class ScreenshotPortal final : public QObject {
 public:
  enum class Target { Desktop, Area, Choice, Color };
  using ImageResult = std::function<void(const QImage&)>;
  using ColorResult = std::function<void(const QColor&)>;
  enum class ReviewOutcome { Canceled, Failed };
  using EndReview = std::function<void(ReviewOutcome)>;
  using Capture = std::function<void(ImageResult)>;
  using Review = std::function<void(Target, const QString&, const QImage&, ImageResult, ColorResult, EndReview)>;

  explicit ScreenshotPortal(Capture capture = {}, Review review = {});
  ~ScreenshotPortal() override;
  static QString introspection();
  bool handleMessage(const QDBusMessage& message, QDBusConnection connection, bool stopping,
                     AccessPortal* access = nullptr);
  bool active() const;
  void shutdown();

 private:
  Capture capture_;
  Review review_;
  QPointer<ScreenshotRequest> active_;
};
}  // namespace Portal
