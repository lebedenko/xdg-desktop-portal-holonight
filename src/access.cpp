#include "access.h"

#include "backend.h"

#include <QDBusConnectionInterface>
#include <QDBusObjectPath>
#include <QTimer>

#include <chrono>
#include <utility>

namespace Portal {
std::unique_ptr<AccessDialog> makeLayerAccessDialog();

namespace {
constexpr auto Interface = "org.freedesktop.impl.portal.Access";
constexpr auto Broker = "org.freedesktop.portal.Desktop";
constexpr auto RequestInterface = "org.freedesktop.impl.portal.Request";
constexpr auto Busy = "org.holonight.Portal.Error.Busy";
constexpr auto PresentationTimeout = "Timed out waiting for the Access surface to become transparent.";
using namespace std::chrono_literals;

bool isBroker(const QDBusConnection& connection, const QString& sender) {
  if (sender.isEmpty() || !connection.interface()) {
    return false;
  }
  const auto owner = connection.interface()->serviceOwner(Broker);
  return owner.isValid() && owner.value() == sender;
}

QVariantList choiceProperties(const Choices& choices) {
  QVariantList properties;
  for (const auto& choice : choices) {
    QVariantList values;
    int index = 0;
    int selected = 0;
    for (const auto& value : choice.values) {
      values.append(QVariantMap{{"id", value.id}, {"label", value.label}});
      if (value.id == choice.selected) {
        selected = index;
      }
      ++index;
    }
    properties.append(QVariantMap{{"id", choice.id},
                                  {"label", choice.label},
                                  {"values", values},
                                  {"selected", selected},
                                  {"checked", choice.selected == "true"}});
  }
  return properties;
}
}  // namespace

class AccessRequest final : public QDBusVirtualObject {
 public:
  AccessRequest(const QDBusConnection& connection, const QDBusMessage& call, QString handle,
                std::unique_ptr<AccessDialog> dialog, std::function<void()> retired)
      : connection_(connection),
        call_(call),
        handle_(std::move(handle)),
        dialog_(std::move(dialog)),
        retired_(std::move(retired)),
        broker_(Broker, connection_, QDBusServiceWatcher::WatchForOwnerChange) {
    connect(&broker_, &QDBusServiceWatcher::serviceOwnerChanged, this,
            [this](const QString&, const QString& oldOwner, const QString& newOwner) {
              if (oldOwner == call_.service() && oldOwner != newOwner) {
                fail("The requesting broker lost ownership.");
              }
            });
    deadline_.setSingleShot(true);
    deadline_.setTimerType(Qt::PreciseTimer);
    connect(&deadline_, &QTimer::timeout, this, [this] {
      if (stage_ == Stage::Clearing) {
        fail(PresentationTimeout);
      } else {
        retire();
      }
    });
    dialog_->allow = [this](Pairs choices) {
      if (stage_ != Stage::Visible) {
        return;
      }
      stage_ = Stage::Clearing;
      choices_ = std::move(choices);
      deadline_.start(2s);
      dialog_->clear();
    };
    dialog_->reject = [this](uint response) {
      if (stage_ == Stage::Visible) {
        respond(response);
        retire();
      }
    };
    dialog_->presented = [this] {
      if (stage_ != Stage::Clearing) {
        return;
      }
      if (!isBroker(connection_, call_.service())) {
        fail("The requesting broker lost ownership.");
        return;
      }
      if (deadline_.remainingTime() <= 0) {
        fail(PresentationTimeout);
        return;
      }
      stage_ = Stage::Holding;
      if (!respond(0, choices_.isEmpty() ? QVariantMap{} : QVariantMap{{"choices", QVariant::fromValue(choices_)}})) {
        retire();
        return;
      }
      deadline_.start(5s);
    };
    dialog_->failed = [this](const QString& reason) { fail(reason); };
  }

  QString introspect(const QString&) const override {
    return R"(<interface name="org.freedesktop.impl.portal.Request"><method name="Close"/></interface>)";
  }

  bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
    if (message.interface() != RequestInterface || message.member() != "Close") {
      return false;
    }
    if (message.service() != call_.service() || !isBroker(connection, message.service())) {
      return connection.send(
          message.createErrorReply(QDBusError::AccessDenied, "Only the requesting broker may close."));
    }
    if (!message.signature().isEmpty()) {
      return connection.send(message.createErrorReply(QDBusError::InvalidArgs, "Close takes no arguments."));
    }
    respond(1);
    retire();
    return connection.send(message.createReply());
  }

  void start(const QVariantMap& properties, bool modal) {
    registered_ = true;
    if (!isBroker(connection_, call_.service()) || !dialog_->show(properties, modal)) {
      fail("Could not open the Access layer surface.");
    }
  }

  bool blocksCapture() const { return stage_ == Stage::Visible || stage_ == Stage::Clearing; }

  std::function<void()> match(const QString& owner, const QString& handle) {
    if (stage_ != Stage::Holding || owner != call_.service() || handle != handle_) {
      return {};
    }
    if (deadline_.remainingTime() <= 0) {
      retire();
      return {};
    }
    stage_ = Stage::Acquiring;
    deadline_.stop();
    return [request = QPointer(this)] {
      if (request) {
        request->retire();
      }
    };
  }

  void fail(const QString& reason) {
    if (registered_) {
      unregisterRequest();
      connection_.send(call_.createErrorReply(QDBusError::Failed, reason));
    }
    retire();
  }

 private:
  enum class Stage { Visible, Clearing, Holding, Acquiring, Finished };

  void unregisterRequest() {
    connection_.unregisterObject(handle_);
    registered_ = false;
  }

  bool respond(uint response, const QVariantMap& results = {}) {
    unregisterRequest();
    return connection_.send(call_.createReply({response, results}));
  }

  void retire() {
    if (stage_ == Stage::Finished) {
      return;
    }
    stage_ = Stage::Finished;
    deadline_.stop();
    retired_();
    dialog_->close();
    deleteLater();
  }

  QDBusConnection connection_;
  QDBusMessage call_;
  QString handle_;
  std::unique_ptr<AccessDialog> dialog_;
  std::function<void()> retired_;
  QDBusServiceWatcher broker_;
  QTimer deadline_;
  Pairs choices_;
  Stage stage_ = Stage::Visible;
  bool registered_ = false;
};

AccessPortal::AccessPortal(DialogFactory factory) : factory_(factory ? std::move(factory) : makeLayerAccessDialog) {}
AccessPortal::~AccessPortal() { shutdown(); }

QString AccessPortal::introspection() {
  return R"(<interface name="org.freedesktop.impl.portal.Access"><method name="AccessDialog">
    <arg name="handle" type="o" direction="in"/>
    <arg name="app_id" type="s" direction="in"/>
    <arg name="parent_window" type="s" direction="in"/>
    <arg name="title" type="s" direction="in"/>
    <arg name="subtitle" type="s" direction="in"/>
    <arg name="body" type="s" direction="in"/>
    <arg name="options" type="a{sv}" direction="in"/>
    <arg name="response" type="u" direction="out"/>
    <arg name="results" type="a{sv}" direction="out"/>
    </method></interface>)";
}

bool AccessPortal::handleMessage(const QDBusMessage& message, QDBusConnection connection, bool stopping,
                                 bool captureActive) {
  if (message.interface() != Interface || message.member() != "AccessDialog") {
    return false;
  }
  if (!isBroker(connection, message.service())) {
    return connection.send(
        message.createErrorReply(QDBusError::AccessDenied, "Only the current portal broker may ask."));
  }
  if (message.signature() != "osssssa{sv}") {
    return connection.send(message.createErrorReply(QDBusError::InvalidArgs, "Expected osssssa{sv}."));
  }
  const auto args = message.arguments();
  const auto handle = args[0].value<QDBusObjectPath>().path();
  if (handle == DesktopPath || handle == "/") {
    return connection.send(message.createErrorReply(QDBusError::InvalidArgs, "Invalid Access request handle."));
  }
  if (stopping || active_ || captureActive) {
    return connection.send(message.createErrorReply(Busy, "An Access dialog or capture is active. Retry shortly."));
  }
  const auto options = decode<QVariantMap>(args[6]);
  const QVariantMap properties{{"heading", args[3]},
                               {"subtitle", args[4]},
                               {"body", args[5]},
                               {"denyLabel", options.value("deny_label").toString()},
                               {"grantLabel", options.value("grant_label").toString()},
                               {"iconName", options.value("icon").toString()},
                               {"choices", choiceProperties(decode<Choices>(options.value("choices")))}};
  auto* request = new AccessRequest(connection, message, handle, factory_(), [this] { active_.clear(); });
  if (!connection.registerVirtualObject(handle, request)) {
    delete request;
    return connection.send(message.createErrorReply(Busy, "The request handle is in use. Retry shortly."));
  }
  message.setDelayedReply(true);
  request->setParent(this);
  active_ = request;
  request->start(properties, options.value("modal", true).toBool());
  return true;
}

bool AccessPortal::blocksCapture() const { return active_ && active_->blocksCapture(); }

std::function<void()> AccessPortal::matchCapture(const QString& owner, const QString& handle) {
  return active_ ? active_->match(owner, handle) : std::function<void()>{};
}

void AccessPortal::shutdown() {
  if (active_) {
    active_->fail("The portal is shutting down.");
  }
}
}  // namespace Portal
