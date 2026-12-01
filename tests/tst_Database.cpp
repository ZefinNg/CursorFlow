#include <QtTest>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>

#include "data/Database.h"

namespace {

DailyStats makeDaily(const QDate& date, int seed)
{
    DailyStats record;
    record.date = date;
    record.mouseDistanceM = seed * 1.5;
    record.keyPressCount = seed * 10;
    record.leftClickCount = seed;
    record.rightClickCount = seed * 2;
    record.scrollSteps = seed * 3;
    record.activeMinutes = seed * 4;
    return record;
}

} // namespace

class TestDatabase : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    // 03 号文档 §8 测试要点
    void openCreatesSchema();
    void upsertDailyIdempotent();     // UPSERT 幂等：同一快照写两次数据不翻倍
    void upsertHourlyIdempotent();    // 覆盖写语义 + 唯一约束
    void queryDailyRange();           // 区间查询边界与排序
    void queryHourlyZeroFill();       // 缺失小时补零
    void retentionBoundary();         // 保留天数清理边界：恰好第 N 天应保留
    void transactionRollback();       // 回滚后无残留
    void corruptionRecovery();        // 损坏检测：备份重建（03 号文档 §7）
    void queryDailyPerformance();     // 10 万行规模查询性能

    // 统计类别（09 号文档 §5.3）
    void migrateV1ToV2();             // v1 库升级：旧数据归入"日常统计"会话 1
    void categoriesCrud();            // 类别增删改 + 内置保护
    void sessionsIsolateStats();      // 会话隔离 + 全部聚合
    void consolidateFragmentedSessions(); // 同日同类分散在多个会话时归并

private:
    QString dbPath() const { return tempDir_->filePath(QStringLiteral("stats.db")); }

    QTemporaryDir* tempDir_ = nullptr;
    Database db_;
};

void TestDatabase::init()
{
    tempDir_ = new QTemporaryDir();
    QVERIFY(tempDir_->isValid());
}

void TestDatabase::cleanup()
{
    db_.close();
    delete tempDir_;
    tempDir_ = nullptr;
}

void TestDatabase::openCreatesSchema()
{
    QVERIFY(db_.open(dbPath()));
    QVERIFY(db_.isOpen());
    QCOMPARE(db_.schemaVersion(), Database::kSchemaVersion);

    // 关闭后重开，schema 仍在
    db_.close();
    QVERIFY(db_.open(dbPath()));
    QCOMPARE(db_.schemaVersion(), Database::kSchemaVersion);

    // WAL 模式（03 号文档 §3.2）
    QSqlQuery query(QSqlDatabase::database(Database::connectionName()));
    query.exec(QStringLiteral("PRAGMA journal_mode"));
    QVERIFY(query.next());
    QCOMPARE(query.value(0).toString(), QLatin1String("wal"));
}

void TestDatabase::upsertDailyIdempotent()
{
    QVERIFY(db_.open(dbPath()));

    const QDate date(2026, 10, 30);
    const DailyStats record = makeDaily(date, 7);
    QVERIFY(db_.upsertDaily(record));
    QVERIFY(db_.upsertDaily(record));

    const auto rows = db_.queryDaily(date, date);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().date, date);
    QCOMPARE(rows.first().mouseDistanceM, 7 * 1.5);
    QCOMPARE(rows.first().keyPressCount, 70);
    QCOMPARE(rows.first().activeMinutes, 28);
}

void TestDatabase::upsertHourlyIdempotent()
{
    QVERIFY(db_.open(dbPath()));

    const QDate date(2026, 10, 30);
    HourlyStats record;
    record.hour = 9;
    record.mouseDistanceM = 12.5;
    record.keyPressCount = 100;
    QVERIFY(db_.upsertHourly(date, record));

    // 覆盖写：第二次写入的值生效且不累加
    record.mouseDistanceM = 25.0;
    QVERIFY(db_.upsertHourly(date, record));

    const auto hours = db_.queryHourly(date);
    QCOMPARE(hours.size(), 24);
    QCOMPARE(hours[9].mouseDistanceM, 25.0);
    QCOMPARE(hours[9].keyPressCount, 100);

    QSqlQuery query(QSqlDatabase::database(Database::connectionName()));
    query.exec(QStringLiteral("SELECT COUNT(*) FROM hourly_stats"));
    QVERIFY(query.next());
    QCOMPARE(query.value(0).toInt(), 1);
}

void TestDatabase::queryDailyRange()
{
    QVERIFY(db_.open(dbPath()));

    for (int day = 26; day <= 30; ++day) {
        QVERIFY(db_.upsertDaily(makeDaily(QDate(2026, 10, day), day)));
    }

    const auto rows = db_.queryDaily(QDate(2026, 10, 27), QDate(2026, 10, 29));
    QCOMPARE(rows.size(), 3);
    QCOMPARE(rows[0].date, QDate(2026, 10, 27));
    QCOMPARE(rows[1].date, QDate(2026, 10, 28));
    QCOMPARE(rows[2].date, QDate(2026, 10, 29));
    QCOMPARE(rows[0].keyPressCount, 270);
}

void TestDatabase::queryHourlyZeroFill()
{
    QVERIFY(db_.open(dbPath()));

    const QDate date(2026, 10, 30);
    HourlyStats first;
    first.hour = 0;
    first.keyPressCount = 5;
    HourlyStats last;
    last.hour = 23;
    last.keyPressCount = 95;
    QVERIFY(db_.upsertHourly(date, first));
    QVERIFY(db_.upsertHourly(date, last));

    const auto hours = db_.queryHourly(date);
    QCOMPARE(hours.size(), 24);
    QCOMPARE(hours[0].keyPressCount, 5);
    QCOMPARE(hours[23].keyPressCount, 95);
    for (int hour = 1; hour < 23; ++hour) {
        QCOMPARE(hours[hour].keyPressCount, 0);
        QCOMPARE(hours[hour].mouseDistanceM, 0.0);
    }
}

void TestDatabase::retentionBoundary()
{
    QVERIFY(db_.open(dbPath()));

    const QDate cutoff(2026, 10, 30);
    QVERIFY(db_.upsertDaily(makeDaily(cutoff.addDays(-1), 1)));
    QVERIFY(db_.upsertDaily(makeDaily(cutoff, 2)));
    QVERIFY(db_.upsertDaily(makeDaily(cutoff.addDays(1), 3)));

    HourlyStats record;
    record.hour = 5;
    record.keyPressCount = 9;
    QVERIFY(db_.upsertHourly(cutoff.addDays(-1), record));
    QVERIFY(db_.upsertHourly(cutoff, record));

    // 恰好等于 cutoff 的数据保留，更早的清理
    QCOMPARE(db_.purgeBefore(cutoff), 1);

    QCOMPARE(db_.queryDaily(QDate(2026, 1, 1), QDate(2027, 1, 1)).size(), 2);

    const auto purgedHours = db_.queryHourly(cutoff.addDays(-1));
    QCOMPARE(purgedHours[5].keyPressCount, 0);
    const auto keptHours = db_.queryHourly(cutoff);
    QCOMPARE(keptHours[5].keyPressCount, 9);
}

void TestDatabase::transactionRollback()
{
    QVERIFY(db_.open(dbPath()));

    const QDate date(2026, 10, 30);
    QVERIFY(db_.beginTransaction());
    QVERIFY(db_.upsertDaily(makeDaily(date, 5)));
    db_.rollbackTransaction();

    QVERIFY(db_.queryDaily(date, date).isEmpty());
}

void TestDatabase::corruptionRecovery()
{
    QVERIFY(db_.open(dbPath()));
    QVERIFY(db_.upsertDaily(makeDaily(QDate(2026, 10, 30), 1)));
    db_.close();

    // 破坏文件头，制造损坏
    QFile file(dbPath());
    QVERIFY(file.open(QIODevice::ReadWrite));
    file.write(QByteArray(4096, 'X'));
    file.close();

    // 重新打开：应自动备份损坏文件并重建（03 号文档 §7）
    QVERIFY(db_.open(dbPath()));

    QDir dir(QFileInfo(dbPath()).absolutePath());
    const QStringList corrupted =
        dir.entryList(QStringList() << QStringLiteral("*.corrupt-*"), QDir::Files);
    QVERIFY(!corrupted.isEmpty());

    // 重建后的库可正常读写
    QVERIFY(db_.upsertDaily(makeDaily(QDate(2026, 10, 30), 2)));
    const auto rows = db_.queryDaily(QDate(2026, 10, 30), QDate(2026, 10, 30));
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().keyPressCount, 20);
}

void TestDatabase::queryDailyPerformance()
{
    QVERIFY(db_.open(dbPath()));

    const QDate start(2000, 1, 1);
    QVERIFY(db_.beginTransaction());
    DailyStats record;
    for (int i = 0; i < 100000; ++i) {
        record = makeDaily(start.addDays(i), i % 100);
        QVERIFY(db_.upsertDaily(record));
    }
    QVERIFY(db_.commitTransaction());

    QElapsedTimer timer;
    timer.start();
    const auto rows = db_.queryDaily(start.addDays(50000), start.addDays(50030));
    const qint64 elapsed = timer.elapsed();
    QCOMPARE(rows.size(), 31);
    // 设计目标 < 10 ms（03 号文档 §8），CI 环境波动放宽至 200 ms
    QVERIFY2(elapsed < 200,
             qPrintable(QStringLiteral("queryDaily took %1 ms").arg(elapsed)));
}

void TestDatabase::migrateV1ToV2()
{
    // 手工构造 v1 库（03 号文档 §5 升级链起点）
    {
        QSqlDatabase legacy = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                        QStringLiteral("legacy_v1"));
        legacy.setDatabaseName(dbPath());
        QVERIFY(legacy.open());
        QSqlQuery query(legacy);
        QVERIFY(query.exec(QStringLiteral(
            "CREATE TABLE daily_stats ("
            "date TEXT PRIMARY KEY, mouse_distance_m REAL NOT NULL DEFAULT 0, "
            "key_press_count INTEGER NOT NULL DEFAULT 0, "
            "left_click_count INTEGER NOT NULL DEFAULT 0, "
            "right_click_count INTEGER NOT NULL DEFAULT 0, "
            "scroll_steps INTEGER NOT NULL DEFAULT 0, "
            "active_minutes INTEGER NOT NULL DEFAULT 0)")));
        QVERIFY(query.exec(QStringLiteral(
            "CREATE TABLE hourly_stats ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT, date TEXT NOT NULL, "
            "hour INTEGER NOT NULL, mouse_distance_m REAL NOT NULL DEFAULT 0, "
            "key_press_count INTEGER NOT NULL DEFAULT 0, UNIQUE(date, hour))")));
        QVERIFY(query.exec(QStringLiteral(
            "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)")));
        QVERIFY(query.exec(
            QStringLiteral("INSERT INTO meta(key, value) VALUES('schema_version', '1')")));
        QVERIFY(query.exec(QStringLiteral(
            "INSERT INTO daily_stats VALUES('2026-10-30', 1234.5, 99, 1, 2, 3, 45)")));
        QVERIFY(query.exec(QStringLiteral(
            "INSERT INTO hourly_stats(date, hour, mouse_distance_m, key_press_count) "
            "VALUES('2026-10-30', 9, 12.5, 7)")));
        legacy.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("legacy_v1"));

    QVERIFY(db_.open(dbPath()));
    QCOMPARE(db_.schemaVersion(), Database::kSchemaVersion);
    QCOMPARE(db_.activeSessionId(), 1);
    QCOMPARE(db_.sessionCategoryId(1), db_.builtinCategoryId());
    QCOMPARE(db_.categories().size(), 1);
    QCOMPARE(db_.categories().first().name, QStringLiteral("日常统计"));

    // 旧数据完好且归入内置会话
    const QDate date(2026, 10, 30);
    const auto rows = db_.queryDaily(date, date);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().mouseDistanceM, 1234.5);
    QCOMPARE(rows.first().keyPressCount, 99);
    const auto hours = db_.queryHourly(date);
    QCOMPARE(hours[9].mouseDistanceM, 12.5);
    QCOMPARE(hours[9].keyPressCount, 7);

    // 迁移后带会话写入正常。同日同类别切换会复用原会话（保证当日累加），
    // 因此这里用新建类别验证"会开辟独立会话"。
    const int newCategory = db_.createCategory(QStringLiteral("迁移后新类别"), QString());
    QVERIFY(newCategory > 0);
    const int sessionId = db_.startSession(newCategory);
    QVERIFY(sessionId > 1);
    QCOMPARE(db_.startSession(db_.builtinCategoryId()), 1); // 切回内置：复用初始会话

    DailyStats record = makeDaily(date, 2);
    record.sessionId = sessionId;
    QVERIFY(db_.upsertDaily(record));
    QCOMPARE(db_.queryDaily(date, date, -1, newCategory).first().keyPressCount, 20);
    QCOMPARE(db_.queryDaily(date, date).size(), 1); // 同日按日期聚合仍为一行
}

void TestDatabase::categoriesCrud()
{
    QVERIFY(db_.open(dbPath()));

    const int builtinId = db_.builtinCategoryId();
    QVERIFY(builtinId > 0);

    const int id = db_.createCategory(QStringLiteral("  项目 Alpha  "), QStringLiteral(" 备注 "));
    QVERIFY(id > 0);
    QCOMPARE(db_.categories().size(), 2);

    // 名称必填 + 唯一
    QCOMPARE(db_.createCategory(QStringLiteral("   "), QString()), -1);
    QCOMPARE(db_.createCategory(QStringLiteral("项目 Alpha"), QString()), -1);

    // 更新名称/备注
    QVERIFY(db_.updateCategory(id, QStringLiteral("项目 Beta"), QStringLiteral("新备注")));
    bool found = false;
    for (const Category& category : db_.categories()) {
        if (category.id == id) {
            found = true;
            QCOMPARE(category.name, QStringLiteral("项目 Beta"));
            QCOMPARE(category.remark, QStringLiteral("新备注"));
        }
    }
    QVERIFY(found);

    // 内置类别不可删除，只能改备注
    QVERIFY(!db_.removeCategory(builtinId));
    QVERIFY(db_.updateCategory(builtinId, QStringLiteral("改不了"), QStringLiteral("日常")));
    QCOMPARE(db_.categories().constFirst().name, QStringLiteral("日常统计"));

    QVERIFY(db_.removeCategory(id));
    QCOMPARE(db_.categories().size(), 1);
}

void TestDatabase::sessionsIsolateStats()
{
    QVERIFY(db_.open(dbPath()));

    const QDate date(2026, 10, 30);
    const int firstSession = db_.activeSessionId();
    QVERIFY(firstSession > 0);

    DailyStats first = makeDaily(date, 1);
    QVERIFY(db_.upsertDaily(first));

    const int categoryId = db_.createCategory(QStringLiteral("专项"), QString());
    QVERIFY(categoryId > 0);
    const int secondSession = db_.startSession(categoryId);
    QVERIFY(secondSession > 0);
    QVERIFY(secondSession != firstSession);

    DailyStats second = makeDaily(date, 2);
    second.sessionId = secondSession;
    QVERIFY(db_.upsertDaily(second));

    // 会话隔离
    const auto firstRows = db_.queryDaily(date, date, firstSession);
    QCOMPARE(firstRows.size(), 1);
    QCOMPARE(firstRows.first().keyPressCount, 10);
    const auto secondRows = db_.queryDaily(date, date, secondSession);
    QCOMPARE(secondRows.size(), 1);
    QCOMPARE(secondRows.first().keyPressCount, 20);

    // 全部/类别视角按日期聚合
    QCOMPARE(db_.queryDaily(date, date).first().keyPressCount, 30);
    QCOMPARE(db_.queryDaily(date, date, -1, categoryId).first().keyPressCount, 20);
    QCOMPARE(db_.queryDaily(date, date, -1, db_.builtinCategoryId()).first().keyPressCount, 10);
}

// 模拟旧版本留下的碎片：同一类别同一天分散在多个会话，切换时应归并到活跃会话
void TestDatabase::consolidateFragmentedSessions()
{
    QVERIFY(db_.open(dbPath()));

    const QDate date = QDate::currentDate();
    const int builtinId = db_.builtinCategoryId();
    QVERIFY(builtinId > 0);

    // 旧版本遗留：内置类别下一个已结束的碎片会话（今日）
    QSqlQuery raw(QSqlDatabase::database(Database::connectionName()));
    QVERIFY(raw.exec(QStringLiteral(
        "INSERT INTO sessions(category_id, started_at, ended_at) "
        "VALUES(%1, '%2T09:00:00', '%2T10:00:00')")
        .arg(builtinId)
        .arg(date.toString(Qt::ISODate))));
    const int fragmentSession = raw.lastInsertId().toInt();
    QVERIFY(fragmentSession > 0);

    // 碎片会话里存着当天绝大部分数据
    DailyStats partA;
    partA.date = date;
    partA.sessionId = fragmentSession;
    partA.mouseDistanceM = 716.0;
    partA.keyPressCount = 13209;
    QVERIFY(db_.upsertDaily(partA));
    HourlyStats hourA;
    hourA.hour = 9;
    hourA.sessionId = fragmentSession;
    hourA.mouseDistanceM = 100.0;
    hourA.keyPressCount = 1000;
    QVERIFY(db_.upsertHourly(date, hourA));

    // 当前活跃会话（会话 1）只有切换后新增的一小部分
    DailyStats partB;
    partB.date = date;
    partB.sessionId = 1;
    partB.mouseDistanceM = 8.7;
    partB.keyPressCount = 259;
    QVERIFY(db_.upsertDaily(partB));
    HourlyStats hourB;
    hourB.hour = 9;
    hourB.sessionId = 1;
    hourB.mouseDistanceM = 5.0;
    hourB.keyPressCount = 10;
    QVERIFY(db_.upsertHourly(date, hourB));

    // 切换类别：应把同日同类别的碎片会话合并到一个会话
    const int merged = db_.startSession(builtinId);
    QVERIFY(merged > 0);

    const auto rows = db_.queryDaily(date, date, merged);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().mouseDistanceM, 724.7);
    QCOMPARE(rows.first().keyPressCount, 13468);

    // 当日该类别只剩一行（碎片行已被清理，不会重复累加）
    QCOMPARE(db_.queryDaily(date, date, -1, builtinId).size(), 1);
    const auto hours = db_.queryHourly(date, merged);
    QCOMPARE(hours[9].mouseDistanceM, 105.0);
    QCOMPARE(hours[9].keyPressCount, 1010);
}

QTEST_MAIN(TestDatabase)
#include "tst_Database.moc"