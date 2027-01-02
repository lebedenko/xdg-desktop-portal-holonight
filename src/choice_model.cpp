#include "choice_model.h"

#include <algorithm>

namespace Portal {
ChoiceModel::ChoiceModel(Choices choices) : choices_(std::move(choices)) {
  for (auto& choice : choices_) {
    if (choice.values.isEmpty()) {
      if (choice.selected != "true" && choice.selected != "false") {
        choice.selected = "false";
      }
    } else if (std::ranges::none_of(choice.values, [&](const Pair& item) { return item.id == choice.selected; })) {
      choice.selected = choice.values.front().id;
    }
    QVariantList items;
    for (const auto& item : std::as_const(choice.values)) {
      items.append(QVariantMap{{"id", item.id}, {"label", item.label}});
    }
    items_.append(items);
  }
}

int ChoiceModel::rowCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : static_cast<int>(choices_.size());
}

QHash<int, QByteArray> ChoiceModel::roleNames() const {
  return {{Identifier, "identifier"}, {Label, "label"}, {Selected, "selected"}, {Items, "items"}};
}

QVariant ChoiceModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.row() >= rowCount()) {
    return {};
  }
  const auto& choice = choices_.at(index.row());
  switch (role) {
    case Identifier:
      return choice.id;
    case Label:
      return choice.label;
    case Selected:
      return choice.selected;
    case Items:
      return items_.at(index.row());
    default:
      return {};
  }
}

void ChoiceModel::select(int row, const QString& identifier) {
  if (row < 0 || row >= rowCount() || choices_.at(row).selected == identifier) {
    return;
  }
  auto& choice = choices_[row];
  if (choice.values.isEmpty()
          ? (identifier == "true" || identifier == "false")
          : std::ranges::any_of(choice.values, [&](const Pair& item) { return item.id == identifier; })) {
    choice.selected = identifier;
    emit dataChanged(index(row), index(row), {Selected});
  }
}

Pairs ChoiceModel::results() const {
  Pairs results;
  for (const auto& choice : choices_) {
    results.append({.id = choice.id, .label = choice.selected});
  }
  return results;
}
}  // namespace Portal
