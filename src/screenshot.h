#pragma once

#include <QDBusConnection>
#include <QDBusMessage>
#include <QObject>
#include <QPointer>

#include <cstdint>
#include <functional>

class QColor;
class QImage;

namespace Portal {
class ScreenshotRequest;
class AccessPortal;

class ScreenshotPortal final : public QObject {
  Q_OBJECT
 public:
  enum class Target { Desktop, Area, Choice, Color };
  using ImageResult = std::function<void(const QImage&)>;
  using ColorResult = std::function<void(const QColor&)>;
  enum class ReviewOutcome { Canceled, Failed };
  using EndReview = std::function<void(ReviewOutcome)>;
  using Capture = std::function<void(ImageResult)>;
  using Review = std::function<void(Target, const QString&, const QImage&, ImageResult, ColorResult, EndReview)>;

  // Optional test observer. The first three checkpoints run on the worker.
  enum class Checkpoint : std::uint8_t { BeforeEncode, Encoding, Encoded, Cancelling, Ready, Staged };
  using Observer = std::function<void(Checkpoint)>;

  explicit ScreenshotPortal(Capture capture = {}, Review review = {}, Observer observer = {});
  ~ScreenshotPortal() override;
  static QString introspection();
  bool handleMessage(const QDBusMessage& message, QDBusConnection connection, bool stopping,
                     AccessPortal* access = nullptr);
  bool active() const;
  void shutdown();

 signals:
  void retired();

 private:
  Observer observer_;
  Capture capture_;
  Review review_;
  QPointer<ScreenshotRequest> active_;
};
}  // namespace Portal
