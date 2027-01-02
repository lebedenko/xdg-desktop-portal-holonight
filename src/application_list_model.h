#pragma once
#include <QAbstractListModel>

namespace Portal {
struct ApplicationRecord {
  QString appId;  // NOLINT(readability-identifier-naming) -- Match the application role.
  QString name;
  QString description;
  QString icon;
  bool recommended = false;
  bool isDefault = false;  // NOLINT(readability-identifier-naming) -- Match the application role.
  bool resolved = false;
};

enum class ApplicationGroup : std::uint8_t { All, Recommended, Other };

class ApplicationListModel final : public QAbstractListModel {
 public:
  static constexpr int AppId = Qt::UserRole + 1;
  static constexpr int Name = Qt::UserRole + 2;
  static constexpr int Description = Qt::UserRole + 3;
  static constexpr int Icon = Qt::UserRole + 4;
  static constexpr int Recommended = Qt::UserRole + 5;
  static constexpr int IsDefault = Qt::UserRole + 6;
  static constexpr int Resolved = Qt::UserRole + 7;
  static constexpr int FirstInGroup = Qt::UserRole + 8;
  static constexpr int LastInGroup = Qt::UserRole + 9;
  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;
  [[nodiscard]] int rowFor(const QString& appId) const { return rows_.value(appId, -1); }
  [[nodiscard]] const ApplicationRecord* at(int row) const;
  void replace(QList<ApplicationRecord> records);
  bool filter(const QString& query, ApplicationGroup group);

 private:
  void rebuild();
  QList<ApplicationRecord> records_;
  QList<int> visible_;
  QHash<QString, int> rows_;
  QString query_;
  ApplicationGroup group_ = ApplicationGroup::All;
};
}  // namespace Portal
