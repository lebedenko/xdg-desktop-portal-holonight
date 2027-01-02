#pragma once
#include "wire.h"

#include <QAbstractListModel>

namespace Portal {
class ChoiceModel final : public QAbstractListModel {
 public:
  static constexpr int Identifier = Qt::UserRole + 1;
  static constexpr int Label = Qt::UserRole + 2;
  static constexpr int Selected = Qt::UserRole + 3;
  static constexpr int Items = Qt::UserRole + 4;

  explicit ChoiceModel(Choices choices);
  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
  void select(int row, const QString& identifier);
  [[nodiscard]] Pairs results() const;

 private:
  Choices choices_;
  QList<QVariantList> items_;
};
}  // namespace Portal
