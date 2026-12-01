#include <QtTest>

#include <QDate>
#include <QTemporaryDir>

#include "app/SessionController.h"
#include "data/DataManager.h"
#include "data/Database.h"
#include "data/InputDelta.h"

namespace {

InputDelta makeDelta(int keys)
{
    InputDelta delta;
    delta.keyPresses = keys;
    return delta;
}

} // namespace

// 统计类别 / 会话绑定层测试（09 号文档 §5.3）
class TestSessionController : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    void freshDbHasBuiltinCategory();
    void createAndActivateSwitchesOwnership();
    void createdWithoutActivationKeepsActive();
    void remarkOnlyEditKeepsName(); // 管理页只允许改备注，名称不变
    void switchKeepsPreviousSessionData();
    void switchBackRestoresAndAccumulates(); // 切回原类别：读回当日数据并继续累加
    void removeCategoryFallsBackToBuiltin();

private:
    QString dbPath() const { return tempDir_->filePath(QStringLiteral("stats.db")); }

    QTemporaryDir* tempDir_ = nullptr;
    Database* db_ = nullptr;
    DataManager* mgr_ = nullptr;
    SessionController* controller_ = nullptr;
};

void TestSessionController::init()
{
    tempDir_ = new QTemporaryDir();
    QVERIFY(tempDir_->isValid());
    db_ = new Database();
    mgr_ = new DataManager(db_);
    QVERIFY(mgr_->start(dbPath()));
    controller_ = new SessionController(db_, mgr_);
}

void TestSessionController::cleanup()
{
    delete controller_;
    controller_ = nullptr;
    delete mgr_;
    mgr_ = nullptr;
    delete db_;
    db_ = nullptr;
    delete tempDir_;
    tempDir_ = nullptr;
}

void TestSessionController::freshDbHasBuiltinCategory()
{
    const QVariantList categories = controller_->categories();
    QCOMPARE(categories.size(), 1);
    const QVariantMap builtin = categories.first().toMap();
    QCOMPARE(builtin.value("name").toString(), QStringLiteral("日常统计"));
    QVERIFY(builtin.value("isBuiltin").toBool());
    QCOMPARE(controller_->activeCategoryId(), builtin.value("id").toInt());
    QVERIFY(mgr_->activeSessionId() > 0);
}

void TestSessionController::createAndActivateSwitchesOwnership()
{
    const int categoryId =
        controller_->createCategory(QStringLiteral("项目 Alpha"), QStringLiteral("备注"), true);
    QVERIFY(categoryId > 0);
    QCOMPARE(controller_->activeCategoryId(), categoryId);

    mgr_->applyDelta(makeDelta(5));
    mgr_->flush();

    const QDate today = QDate::currentDate();
    const auto rows = db_->queryDaily(today, today, -1, categoryId);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().keyPressCount, 5);

    // 内置类别名下当日无数据
    QVERIFY(db_->queryDaily(today, today, -1, db_->builtinCategoryId()).isEmpty());
}

void TestSessionController::createdWithoutActivationKeepsActive()
{
    const int builtinId = db_->builtinCategoryId();
    const int categoryId = controller_->createCategory(QStringLiteral("周末"), QString(), false);
    QVERIFY(categoryId > 0);
    QCOMPARE(controller_->activeCategoryId(), builtinId);
    QCOMPARE(controller_->categories().size(), 2);
}

void TestSessionController::remarkOnlyEditKeepsName()
{
    const int builtinId = db_->builtinCategoryId();
    const int categoryId = controller_->createCategory(QStringLiteral("项目 Alpha"),
                                                      QStringLiteral("旧备注"), false);
    QVERIFY(categoryId > 0);

    QVERIFY(controller_->updateCategoryRemark(categoryId, QStringLiteral("新备注")));
    QCOMPARE(controller_->categoryName(categoryId), QStringLiteral("项目 Alpha"));

    // 内置类别同样只允许改备注
    QVERIFY(controller_->updateCategoryRemark(builtinId, QStringLiteral("默认类别")));
    QCOMPARE(controller_->categoryName(builtinId), QStringLiteral("日常统计"));

    // 不存在的类别返回失败
    QVERIFY(!controller_->updateCategoryRemark(999, QStringLiteral("x")));
}

void TestSessionController::switchKeepsPreviousSessionData()
{
    const int builtinId = db_->builtinCategoryId();

    mgr_->applyDelta(makeDelta(3));
    mgr_->flush();

    const int categoryId = controller_->createCategory(QStringLiteral("专项"), QString(), true);
    QVERIFY(categoryId > 0);
    mgr_->applyDelta(makeDelta(4));
    mgr_->flush();

    const QDate today = QDate::currentDate();
    QCOMPARE(db_->queryDaily(today, today, -1, builtinId).first().keyPressCount, 3);
    QCOMPARE(db_->queryDaily(today, today, -1, categoryId).first().keyPressCount, 4);
    // "全部"视角按日期聚合
    QCOMPARE(db_->queryDaily(today, today).first().keyPressCount, 7);
}

void TestSessionController::switchBackRestoresAndAccumulates()
{
    const int builtinId = db_->builtinCategoryId();

    // 日常统计累积 10 键
    mgr_->applyDelta(makeDelta(10));
    mgr_->flush();
    const QDate today = QDate::currentDate();
    QCOMPARE(db_->queryDaily(today, today, -1, builtinId).first().keyPressCount, 10);

    // 新建类别并切换过去，再累积 5 键
    const int categoryId = controller_->createCategory(QStringLiteral("项目 A"), QString(), true);
    QVERIFY(categoryId > 0);
    mgr_->applyDelta(makeDelta(5));
    mgr_->flush();

    // 切回"日常统计"：应读回当日 10 键，而不是从 0 开始
    QVERIFY(controller_->switchCategory(builtinId));
    QCOMPARE(mgr_->today().keyPressCount, 10);

    // 继续累积 7 键 → 当日累计 17 键（与既有数据相加）
    mgr_->applyDelta(makeDelta(7));
    QCOMPARE(mgr_->today().keyPressCount, 17);
    mgr_->flush();
    QCOMPARE(db_->queryDaily(today, today, -1, builtinId).first().keyPressCount, 17);
    QCOMPARE(db_->queryDaily(today, today, -1, categoryId).first().keyPressCount, 5);
    QCOMPARE(db_->queryDaily(today, today).first().keyPressCount, 22);
}

void TestSessionController::removeCategoryFallsBackToBuiltin()
{
    const int builtinId = db_->builtinCategoryId();
    QVERIFY(!controller_->removeCategory(builtinId)); // 内置不可删

    const int categoryId = controller_->createCategory(QStringLiteral("临时"), QString(), true);
    QVERIFY(categoryId > 0);
    QVERIFY(controller_->removeCategory(categoryId));
    QCOMPARE(controller_->activeCategoryId(), builtinId);
    QCOMPARE(controller_->categories().size(), 1);
}

QTEST_GUILESS_MAIN(TestSessionController)
#include "tst_SessionController.moc"
