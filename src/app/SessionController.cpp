#include "app/SessionController.h"

#include <QDebug>
#include <QVariantMap>

#include "data/DataManager.h"
#include "data/Database.h"

SessionController::SessionController(Database* database, DataManager* dataManager,
                                     QObject* parent)
    : QObject(parent)
    , db_(database)
    , dataManager_(dataManager)
{
    Q_ASSERT(db_);
    Q_ASSERT(dataManager_);
    syncActiveCategory();
}

QVariantList SessionController::categories() const
{
    QVariantList list;
    for (const Category& category : db_->categories()) {
        QVariantMap map;
        map.insert(QStringLiteral("id"), category.id);
        map.insert(QStringLiteral("name"), category.name);
        map.insert(QStringLiteral("remark"), category.remark);
        map.insert(QStringLiteral("isBuiltin"), category.isBuiltin);
        list.append(map);
    }
    return list;
}

QString SessionController::activeCategoryName() const
{
    if (activeCategoryId_ <= 0) {
        return QString();
    }
    for (const Category& category : db_->categories()) {
        if (category.id == activeCategoryId_) {
            return category.name;
        }
    }
    return QString();
}

QString SessionController::categoryName(int categoryId) const
{
    for (const Category& category : db_->categories()) {
        if (category.id == categoryId) {
            return category.name;
        }
    }
    return QString();
}

int SessionController::createCategory(const QString& name, const QString& remark, bool activate)
{
    const int id = db_->createCategory(name, remark);
    if (id <= 0) {
        return -1;
    }
    emit categoriesChanged();
    if (activate) {
        switchCategory(id);
    }
    return id;
}

bool SessionController::switchCategory(int categoryId)
{
    if (categoryId == activeCategoryId_) {
        return true;
    }
    if (categoryId <= 0) {
        return false;
    }

    // 先落盘旧会话（09 号文档 Q4），再结束旧会话并开启新会话
    dataManager_->flush();
    const int sessionId = db_->startSession(categoryId);
    if (sessionId <= 0) {
        qWarning() << "SessionController: switch to category" << categoryId << "failed";
        return false;
    }
    dataManager_->setActiveSession(sessionId);
    syncActiveCategory();
    emit activeChanged();
    return true;
}

bool SessionController::renameCategory(int categoryId, const QString& name,
                                       const QString& remark)
{
    if (!db_->updateCategory(categoryId, name, remark)) {
        return false;
    }
    emit categoriesChanged();
    if (categoryId == activeCategoryId_) {
        emit activeChanged();
    }
    return true;
}

bool SessionController::updateCategoryRemark(int categoryId, const QString& remark)
{
    const QString name = categoryName(categoryId);
    if (name.isEmpty()) {
        return false; // 类别不存在
    }
    return renameCategory(categoryId, name, remark);
}

bool SessionController::removeCategory(int categoryId)
{
    const int builtinId = db_->builtinCategoryId();
    if (builtinId <= 0 || categoryId == builtinId) {
        return false; // 内置类别不可删除（09 号文档 Q3）
    }

    // 删除的是当前活跃类别：先切回"日常统计"，让后续数据有归属
    if (categoryId == activeCategoryId_ && !switchCategory(builtinId)) {
        return false;
    }
    if (!db_->removeCategory(categoryId)) {
        return false;
    }
    emit categoriesChanged();
    syncActiveCategory();
    emit activeChanged();
    return true;
}

void SessionController::syncActiveCategory()
{
    const int sessionId = dataManager_->activeSessionId();
    const int categoryId = db_->sessionCategoryId(sessionId);
    if (categoryId != activeCategoryId_) {
        activeCategoryId_ = categoryId;
    }
}
