#include "application_list_model.h"

namespace Portal {
int ApplicationListModel::rowCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : static_cast<int>(visible_.size());
}

const ApplicationRecord* ApplicationListModel::at(int row) const {
  return row < 0 || row >= rowCount() ? nullptr : &records_.at(visible_.at(row));
}

QHash<int, QByteArray> ApplicationListModel::roleNames() const {
  return {
      {AppId, "appId"},
      {Name, "name"},
      {Description, "description"},
      {Icon, "iconName"},
      {Recommended, "recommended"},
      {IsDefault, "isDefault"},
      {Resolved, "resolved"},
      {FirstInGroup, "firstInGroup"},
      {LastInGroup, "lastInGroup"},
  };
}

QVariant ApplicationListModel::data(const QModelIndex& index, int role) const {
  const int row = index.row();
  const auto* app = at(row);
  if (app == nullptr) {
    return {};
  }
  switch (role) {
    case AppId:
      return app->appId;
    case Name:
      return app->name;
    case Description:
      return app->description;
    case Icon:
      return app->icon;
    case Recommended:
      return app->recommended;
    case IsDefault:
      return app->isDefault;
    case Resolved:
      return app->resolved;
    case FirstInGroup:
      return row == 0 || at(row - 1)->recommended != app->recommended;
    case LastInGroup:
      return row + 1 == rowCount() || at(row + 1)->recommended != app->recommended;
    default:
      return {};
  }
}

void ApplicationListModel::replace(QList<ApplicationRecord> records) {
  beginResetModel();
  records_ = std::move(records);
  rebuild();
  endResetModel();
}

bool ApplicationListModel::filter(const QString& query, ApplicationGroup group) {
  if (query_ == query && group_ == group) {
    return false;
  }
  beginResetModel();
  query_ = query;
  group_ = group;
  rebuild();
  endResetModel();
  return true;
}

void ApplicationListModel::rebuild() {
  visible_.clear();
  rows_.clear();
  for (bool recommended : {true, false}) {
    if (group_ != ApplicationGroup::All && recommended != (group_ == ApplicationGroup::Recommended)) {
      continue;
    }
    for (int i = 0; i < records_.size(); ++i) {
      const auto& app = records_.at(i);
      if (app.recommended != recommended || app.appId.isEmpty() || rows_.contains(app.appId)) {
        continue;
      }
      if (app.name.contains(query_, Qt::CaseInsensitive) || app.description.contains(query_, Qt::CaseInsensitive) ||
          app.appId.contains(query_, Qt::CaseInsensitive)) {
        rows_.insert(app.appId, rowCount());
        visible_.append(i);
      }
    }
  }
}
}  // namespace Portal
