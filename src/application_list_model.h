#pragma once
#include <QAbstractListModel>

namespace Portal {
struct ApplicationRecord {
  QString appId;
  QString name;
  QString description;
  QString icon;
  bool recommended = false;
  bool isDefault = false;
  bool resolved = false;
};

enum class ApplicationGroup : std::uint8_t { All, Recommended, Other };

class ApplicationListModel final : public QAbstractListModel {
 public:
  enum Role : int {
    AppId = Qt::UserRole + 1,
    Name,
    Description,
    Icon,
    Recommended,
    IsDefault,
    Resolved,
    FirstInGroup,
    LastInGroup
  };
  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;
  [[nodiscard]] int rowFor(const QString& id) const { return rows_.value(id, -1); }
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
