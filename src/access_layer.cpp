#include "access.h"
#include "presentation-time-client.h"

#include <QGuiApplication>
#include <QJSValue>
#include <QPlatformSurfaceEvent>
#include <QQuickItem>
#include <QQuickView>
#include <QScreen>
#include <QTimer>
#include <QtGui/qpa/qplatformwindow_p.h>

#include <atomic>
#include <cstring>
#include <holonight/wayland/layersurfacehost.h>
#include <private/qhighdpiscaling_p.h>
#include <utility>
#include <wayland-client.h>

namespace Portal {
namespace {
using namespace Holonight::Wayland;

class LayerAccessDialog final : public AccessDialog {
  Q_OBJECT
 public:
  LayerAccessDialog() {
    connect(&host_, &LayerSurfaceHost::closed, this, [this] {
      if (!closed_) {
        failed("The Access surface or its output was lost.");
      }
    });
    connect(&host_, &LayerSurfaceHost::failed, this, [this](const QString& reason) { failed(reason); });
    connect(&dispatch_, &QTimer::timeout, this, [this] {
      if (wl_display_dispatch_queue_pending(display_, queue_) == -1) {
        failed("The Wayland connection was lost.");
      }
    });
  }

  ~LayerAccessDialog() override {
    close();
    if (presentation_) {
      wp_presentation_destroy(presentation_);
    }
    if (registry_) {
      wl_registry_destroy(registry_);
    }
    if (discovery_) {
      wl_callback_destroy(discovery_);
    }
    if (queue_) {
      wl_event_queue_destroy(queue_);
    }
  }

  bool show(const QVariantMap& properties, bool modal) override {
    auto* output = QGuiApplication::primaryScreen();
    if (!output) {
      return false;
    }
    auto spec = LayerSurfaceSpec{};
    spec.output = output;
    spec.name_space = "holonight-access";
    spec.layer = Layer::Overlay;
    spec.width = qBound(1, output->availableGeometry().width() - 32, 480);
    spec.height = qBound(1, output->availableGeometry().height() - 32, 340);
    spec.keyboard_interactivity = modal ? KeyboardInteractivity::Exclusive : KeyboardInteractivity::OnDemand;
    spec.qml_url = QUrl(QStringLiteral("qrc:/qt/qml/HolonightPortal/AccessCard.qml"));
    spec.initial_properties = properties;
    for (const auto& entry : properties.value("choices").toList()) {
      choiceIds_.append(entry.toMap().value("id").toString());
    }
    if (!host_.open(spec) || !host_.rootObject()) {
      return false;
    }
    auto* root = host_.rootObject();
    if (!connect(root, SIGNAL(approved(QVariant)), this, SLOT(approve(QVariant))) ||
        !connect(root, SIGNAL(denied()), this, SLOT(deny())) ||
        !connect(root, SIGNAL(canceled()), this, SLOT(cancel()))) {
      return false;
    }
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this, output](QScreen* removed) {
      if (!closed_ && removed == output) {
        failed("The Access output was lost.");
      }
    });
    host_.view()->installEventFilter(this);
    connect(
        host_.view(), &QQuickWindow::sceneGraphError, this, [this](auto, const QString& reason) { failed(reason); },
        Qt::QueuedConnection);
    return discoverPresentation();
  }

  void clear() override {
    auto* view = host_.view();
    if (!view || !host_.rootObject() || surfaceLost_ || (discovered_ && !presentation_)) {
      failed("Wayland presentation feedback is unavailable.");
      return;
    }
    host_.rootObject()->setProperty("cleared", true);
    // Qt Quick popups can render in the window overlay outside the card.
    view->contentItem()->setOpacity(0);
    if (!host_.setKeyboardInteractivity(KeyboardInteractivity::None) ||
        !host_.setInputRegion(InputRegionPolicy::Empty)) {
      failed("Could not release Access input.");
      return;
    }
    // A swap already in progress can still contain the card. Arm the swap
    // callback only after Qt synchronizes the scene with the cleared property.
    auto synced = std::make_shared<std::atomic_bool>(false);
    auto submitted = std::make_shared<std::atomic_bool>(false);
    connect(view, &QQuickWindow::afterSynchronizing, view, [synced] { synced->store(true); }, Qt::DirectConnection);
    connect(
        view, &QQuickWindow::frameSwapped, view,
        [view, synced, submitted, dialog = QPointer(this)] {
          if (synced->load() && !submitted->exchange(true)) {
            QMetaObject::invokeMethod(
                view,
                [dialog] {
                  if (dialog && !dialog->closed_) {
                    dialog->blankSwapped_ = true;
                    dialog->requestFeedback();
                  }
                },
                Qt::QueuedConnection);
          }
        },
        Qt::DirectConnection);
    view->update();
  }

  void close() override {
    if (std::exchange(closed_, true)) {
      return;
    }
    dispatch_.stop();
    destroyFeedback();
    host_.close();
  }

 private slots:
  void approve(const QVariant& selections) {
    const auto values = selections.metaType() == QMetaType::fromType<QJSValue>()
                            ? selections.value<QJSValue>().toVariant().toList()
                            : selections.toList();
    if (values.size() != choiceIds_.size()) {
      failed("Could not read the Access choices.");
      return;
    }
    Pairs result;
    for (qsizetype index = 0; index < values.size(); ++index) {
      result.append({choiceIds_[index], values[index].toString()});
    }
    allow(std::move(result));
  }

  void deny() { reject(2); }
  void cancel() { reject(1); }

 private:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == QEvent::PlatformSurface && static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() ==
                                                        QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed) {
      surfaceLost_ = true;
      QMetaObject::invokeMethod(
          this,
          [this] {
            if (!closed_) {
              failed("The Access surface was destroyed.");
            }
          },
          Qt::QueuedConnection);
    }
    return AccessDialog::eventFilter(watched, event);
  }

  bool discoverPresentation() {
    auto* app = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    display_ = app ? app->display() : nullptr;
    if (!display_) {
      return false;
    }
    queue_ = wl_display_create_queue(display_);
    auto* wrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(display_));
    if (!queue_ || !wrapper) {
      if (wrapper) {
        wl_proxy_wrapper_destroy(wrapper);
      }
      return false;
    }
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper), queue_);
    registry_ = wl_display_get_registry(wrapper);
    discovery_ = wl_display_sync(wrapper);
    wl_proxy_wrapper_destroy(wrapper);
    static constexpr wl_registry_listener registryListener{
        .global =
            [](void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t) {
              auto& self = *static_cast<LayerAccessDialog*>(data);
              if (!self.closed_ && !self.presentation_ && std::strcmp(interface, wp_presentation_interface.name) == 0) {
                self.presentationName_ = name;
                self.presentation_ =
                    static_cast<wp_presentation*>(wl_registry_bind(registry, name, &wp_presentation_interface, 1));
                static constexpr wp_presentation_listener clockListener{
                    .clock_id = [](void*, wp_presentation*, uint32_t) {}};
                wp_presentation_add_listener(self.presentation_, &clockListener, nullptr);
              }
            },
        .global_remove =
            [](void* data, wl_registry*, uint32_t name) {
              auto& self = *static_cast<LayerAccessDialog*>(data);
              if (self.presentation_ && name == self.presentationName_) {
                wp_presentation_destroy(self.presentation_);
                self.presentation_ = nullptr;
                if (self.blankSwapped_) {
                  self.failed("Wayland presentation feedback was removed.");
                }
              }
            },
    };
    static constexpr wl_callback_listener discoveryListener{
        .done =
            [](void* data, wl_callback* callback, uint32_t) {
              auto& self = *static_cast<LayerAccessDialog*>(data);
              wl_callback_destroy(callback);
              self.discovery_ = nullptr;
              self.discovered_ = true;
              self.dispatch_.stop();
              self.requestFeedback();
            },
    };
    wl_registry_add_listener(registry_, &registryListener, this);
    wl_callback_add_listener(discovery_, &discoveryListener, this);
    dispatch_.start(10);
    wl_display_flush(display_);
    return true;
  }

  void requestFeedback() {
    if (closed_ || !blankSwapped_ || !discovered_ || feedback_) {
      return;
    }
    auto* view = host_.view();
    auto* native = view ? view->nativeInterface<QNativeInterface::Private::QWaylandWindow>() : nullptr;
    auto* surface = native ? native->surface() : nullptr;
    if (!presentation_ || !surface || surfaceLost_ || host_.state() != LayerSurfaceHost::State::Configured) {
      failed("Wayland presentation feedback is unavailable for the Access surface.");
      return;
    }
    struct wp_presentation_feedback* feedback = wp_presentation_feedback(presentation_, surface);
    if (!feedback) {
      failed("Could not request presentation feedback for the Access surface.");
      return;
    }
    feedback_ = feedback;
    static constexpr wp_presentation_feedback_listener listener{
        .sync_output = [](void*, struct wp_presentation_feedback*, wl_output*) {},
        .presented =
            [](void* data, struct wp_presentation_feedback*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
               uint32_t) {
              auto& self = *static_cast<LayerAccessDialog*>(data);
              self.destroyFeedback();
              self.dispatch_.stop();
              if (self.surfaceLost_) {
                self.failed("The Access surface was destroyed.");
              } else {
                self.presented();
              }
            },
        .discarded =
            [](void* data, struct wp_presentation_feedback*) {
              auto& self = *static_cast<LayerAccessDialog*>(data);
              self.destroyFeedback();
              self.failed("The compositor discarded the transparent Access update.");
            },
    };
    wp_presentation_feedback_add_listener(feedback, &listener, this);
    // Keep Qt's transparent buffer attached and damage the entire surface.
    // Surface damage uses logical coordinates and covers every buffer scale.
    const QSize size = QHighDpi::toNativePixels(view->size(), view);
    wl_surface_damage(surface, 0, 0, size.width(), size.height());
    wl_surface_commit(surface);
    dispatch_.start(10);
    wl_display_flush(display_);
  }

  void destroyFeedback() {
    if (feedback_) {
      wp_presentation_feedback_destroy(feedback_);
      feedback_ = nullptr;
    }
  }

  QStringList choiceIds_;
  LayerSurfaceHost host_;
  QTimer dispatch_;
  wl_display* display_ = nullptr;
  wl_event_queue* queue_ = nullptr;
  wl_registry* registry_ = nullptr;
  wl_callback* discovery_ = nullptr;
  wp_presentation* presentation_ = nullptr;
  struct wp_presentation_feedback* feedback_ = nullptr;
  uint32_t presentationName_ = 0;
  bool discovered_ = false;
  bool blankSwapped_ = false;
  bool surfaceLost_ = false;
  bool closed_ = false;
};
}  // namespace

std::unique_ptr<AccessDialog> makeLayerAccessDialog() { return std::make_unique<LayerAccessDialog>(); }
}  // namespace Portal

#include "src/access_layer.moc"
