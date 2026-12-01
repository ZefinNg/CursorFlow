#pragma once

#include <QObject>
#include <QVariantList>

class Database;
class DataManager;

// 统计类别 / 会话绑定层（09 号文档 §3.3）：向 QML 暴露类别列表与当前活跃类别，
// 并承接"新建 / 切换 / 重命名 / 删除"操作。所有写库动作同步执行（数据量小）。
class SessionController : public QObject
{
    Q_OBJECT
    // [{id, name, remark, isBuiltin}]，内置"日常统计"恒在首位
    Q_PROPERTY(QVariantList categories READ categories NOTIFY categoriesChanged)
    Q_PROPERTY(int activeCategoryId READ activeCategoryId NOTIFY activeChanged)
    Q_PROPERTY(QString activeCategoryName READ activeCategoryName NOTIFY activeChanged)

public:
    explicit SessionController(Database* database, DataManager* dataManager,
                               QObject* parent = nullptr);

    SessionController(const SessionController&) = delete;
    SessionController& operator=(const SessionController&) = delete;

    QVariantList categories() const;
    int activeCategoryId() const { return activeCategoryId_; }
    QString activeCategoryName() const;

    // 新建类别；activate=true 时立即切换为活跃类别（默认行为，09 号文档 Q2）。
    // 返回新类别 id，名称空/重名/写库失败返回 -1。
    Q_INVOKABLE int createCategory(const QString& name, const QString& remark, bool activate);

    // 切换活跃类别：先落盘旧会话，再结束旧会话并开启新会话。
    Q_INVOKABLE bool switchCategory(int categoryId);

    // 重命名/改备注；删除（内置不可删，删除活跃类别时自动回到"日常统计"）。
    Q_INVOKABLE bool renameCategory(int categoryId, const QString& name, const QString& remark);
    // 仅更新备注（管理页只允许编辑备注，名称保持不变）。
    Q_INVOKABLE bool updateCategoryRemark(int categoryId, const QString& remark);
    Q_INVOKABLE bool removeCategory(int categoryId);

    Q_INVOKABLE QString categoryName(int categoryId) const;

signals:
    void categoriesChanged();
    void activeChanged();

private:
    void syncActiveCategory();

    Database* db_ = nullptr;
    DataManager* dataManager_ = nullptr;
    int activeCategoryId_ = -1;
};
