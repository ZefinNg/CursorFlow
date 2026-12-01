#include "data/Database.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QVariant>

namespace {

QString dateKey(const QDate& date)
{
    return date.toString(Qt::ISODate);
}

QString nowIso()
{
    return QDateTime::currentDateTime().toString(Qt::ISODate);
}

// 备注字段 NOT NULL：空/未填统一落空串，避免绑定成 SQL NULL
QString remarkText(const QString& remark)
{
    const QString trimmed = remark.trimmed();
    return trimmed.isNull() ? QStringLiteral("") : trimmed;
}

// v2 统计表 DDL（09 号文档 §2.4 / 03 号文档 §2）：daily/hourly 均以 session_id 区分归属。
const QString kDailyStatsDdl = QStringLiteral(
    "CREATE TABLE daily_stats ("
    "date TEXT NOT NULL, "
    "session_id INTEGER NOT NULL, "
    "mouse_distance_m REAL NOT NULL DEFAULT 0, "
    "key_press_count INTEGER NOT NULL DEFAULT 0, "
    "left_click_count INTEGER NOT NULL DEFAULT 0, "
    "right_click_count INTEGER NOT NULL DEFAULT 0, "
    "scroll_steps INTEGER NOT NULL DEFAULT 0, "
    "active_minutes INTEGER NOT NULL DEFAULT 0, "
    "PRIMARY KEY(date, session_id))");

const QString kHourlyStatsDdl = QStringLiteral(
    "CREATE TABLE hourly_stats ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT, "
    "date TEXT NOT NULL, "
    "hour INTEGER NOT NULL CHECK(hour BETWEEN 0 AND 23), "
    "session_id INTEGER NOT NULL, "
    "mouse_distance_m REAL NOT NULL DEFAULT 0, "
    "key_press_count INTEGER NOT NULL DEFAULT 0, "
    "UNIQUE(date, hour, session_id))");

} // namespace

Database::~Database()
{
    close();
}

QString Database::connectionName()
{
    return QStringLiteral("cursorflow");
}

// GenericDataLocation 在三平台分别对应 %APPDATA%、~/Library/Application Support、
// ~/.local/share，与 03 号文档 §2 的路径表一致。
QString Database::defaultFilePath()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + QStringLiteral("/CursorFlow/stats.db");
}

bool Database::open(const QString& filePath)
{
    close();
    filePath_ = filePath;

    if (!QDir().mkpath(QFileInfo(filePath).absolutePath())) {
        qWarning() << "Database: cannot create directory for" << filePath;
        return false;
    }

    db_ = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName());
    db_.setDatabaseName(filePath);
    if (!db_.open()) {
        qWarning() << "Database: open failed:" << db_.lastError().text();
        return false;
    }

    {
        QSqlQuery pragma(db_);
        pragma.exec(QStringLiteral("PRAGMA journal_mode=WAL"));
        pragma.exec(QStringLiteral("PRAGMA synchronous=NORMAL"));
        pragma.finish();
    }

    {
        QSqlQuery check(db_);
        check.exec(QStringLiteral("PRAGMA quick_check"));
        const bool ok = check.isActive() && check.next()
            && check.value(0).toString() == QLatin1String("ok");
        check.finish();
        if (!ok) {
            qWarning() << "Database: quick_check failed, file may be corrupted:" << filePath;
            return handleCorruption();
        }
    }

    // meta 先建：版本探测依赖它（03 号文档 §5 升级链）
    {
        QSqlQuery meta(db_);
        if (!meta.exec(QStringLiteral("CREATE TABLE IF NOT EXISTS meta ("
                                      "key TEXT PRIMARY KEY, value TEXT NOT NULL)"))) {
            qWarning() << "Database: create meta failed:" << meta.lastError().text();
            return false;
        }
        meta.finish();
    }

    const int version = schemaVersion();
    if (version > kSchemaVersion) {
        qWarning() << "Database: schema version" << version << "is newer than supported"
                   << kSchemaVersion << "(program may misbehave)";
    } else if (version == 0) {
        // 全新库
        if (!createSchema()) {
            return false;
        }
    } else if (version < kSchemaVersion) {
        // v1 → v2：重建统计表并补齐类别/会话（03 号文档 §5）
        if (!migrate(version) || !createSchema()) {
            return false;
        }
    } else if (!createSchema()) {
        // 已是 v2：幂等补齐表/索引/内置类别
        return false;
    }

    // 类比规则库首次导入（M6 增补，PRD 3.8.1）：空表时从 qrc 资源导入 200 条
    seedAnalogyRules();

    // 恢复活跃会话（异常退出可能遗留 ended_at 为空的旧会话，直接复用）
    const int active = activeSessionId();
    defaultSessionId_ = active > 0 ? active : ensureDefaultSession();

    return true;
}

void Database::close()
{
    if (db_.isValid()) {
        const QString name = db_.connectionName();
        db_.close();
        db_ = QSqlDatabase();
        QSqlDatabase::removeDatabase(name);
    }
    defaultSessionId_ = 1;
}

bool Database::beginTransaction()
{
    return db_.transaction();
}

bool Database::commitTransaction()
{
    return db_.commit();
}

void Database::rollbackTransaction()
{
    db_.rollback();
}

// 类别 / 会话表与内置数据（可重复执行，供建库与迁移共用）
bool Database::createCategoryTables()
{
    const QStringList statements = {
        QStringLiteral("CREATE TABLE IF NOT EXISTS categories ("
                       "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                       "name TEXT NOT NULL UNIQUE, "
                       "remark TEXT NOT NULL DEFAULT '', "
                       "is_builtin INTEGER NOT NULL DEFAULT 0, "
                       "created_at TEXT NOT NULL)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS sessions ("
                       "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                       "category_id INTEGER NOT NULL, "
                       "started_at TEXT NOT NULL, "
                       "ended_at TEXT, "
                       "FOREIGN KEY(category_id) REFERENCES categories(id))"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_sessions_category ON sessions(category_id)"),
        // 全库至多一条活跃会话（单设备模型，09 号文档 Q7）
        QStringLiteral("CREATE UNIQUE INDEX IF NOT EXISTS idx_sessions_single_active "
                       "ON sessions(ended_at) WHERE ended_at IS NULL"),
        // 内置"日常统计"：id 固定为 1，历史数据迁移后统一归入其初始会话
        QStringLiteral("INSERT OR IGNORE INTO categories(id, name, remark, is_builtin, created_at) "
                       "VALUES(1, '日常统计', '', 1, '%1')")
            .arg(nowIso()),
        QStringLiteral("INSERT OR IGNORE INTO sessions(id, category_id, started_at, ended_at) "
                       "VALUES(1, 1, '1970-01-01T00:00:00', NULL)"),
    };

    QSqlQuery query(db_);
    for (const QString& sql : statements) {
        if (!query.exec(sql)) {
            qWarning() << "Database: createCategoryTables failed:" << query.lastError().text();
            return false;
        }
    }
    return true;
}

bool Database::createSchema()
{
    // meta 可能尚未建立（损坏重建路径直接调用本函数）
    QSqlQuery meta(db_);
    if (!meta.exec(QStringLiteral("CREATE TABLE IF NOT EXISTS meta ("
                                  "key TEXT PRIMARY KEY, value TEXT NOT NULL)"))) {
        qWarning() << "Database: create meta failed:" << meta.lastError().text();
        return false;
    }

    if (!createCategoryTables()) {
        return false;
    }

    const QStringList statements = {
        QStringLiteral("CREATE TABLE IF NOT EXISTS daily_stats ("
                       "date TEXT NOT NULL, "
                       "session_id INTEGER NOT NULL, "
                       "mouse_distance_m REAL NOT NULL DEFAULT 0, "
                       "key_press_count INTEGER NOT NULL DEFAULT 0, "
                       "left_click_count INTEGER NOT NULL DEFAULT 0, "
                       "right_click_count INTEGER NOT NULL DEFAULT 0, "
                       "scroll_steps INTEGER NOT NULL DEFAULT 0, "
                       "active_minutes INTEGER NOT NULL DEFAULT 0, "
                       "PRIMARY KEY(date, session_id))"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS hourly_stats ("
                       "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                       "date TEXT NOT NULL, "
                       "hour INTEGER NOT NULL CHECK(hour BETWEEN 0 AND 23), "
                       "session_id INTEGER NOT NULL, "
                       "mouse_distance_m REAL NOT NULL DEFAULT 0, "
                       "key_press_count INTEGER NOT NULL DEFAULT 0, "
                       "UNIQUE(date, hour, session_id))"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_daily_session ON daily_stats(session_id)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_hourly_date ON hourly_stats(date)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_hourly_session ON hourly_stats(session_id)"),
        // 成就表（M5 7.3，07 号文档 §3.2）：只记已达成 id 与时间，定义在代码内维护
        QStringLiteral("CREATE TABLE IF NOT EXISTS achievements ("
                       "id TEXT PRIMARY KEY, "
                       "unlocked_at TEXT NOT NULL)"),
        // 类比规则表（M6 增补，PRD 3.8.1）：参照物基准值 + 描述文本，定义随资源内置
        QStringLiteral("CREATE TABLE IF NOT EXISTS analogy_rules ("
                       "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                       "kind TEXT NOT NULL CHECK(kind IN ('distance','keystrokes')), "
                       "ref_value REAL NOT NULL, "
                       "ref_text TEXT NOT NULL)"),
        QStringLiteral("INSERT OR IGNORE INTO meta(key, value) VALUES('first_run_date', '%1')")
            .arg(dateKey(QDate::currentDate())),
        QStringLiteral("INSERT INTO meta(key, value) VALUES('schema_version', '%1') "
                       "ON CONFLICT(key) DO UPDATE SET value = excluded.value")
            .arg(kSchemaVersion),
    };

    QSqlQuery query(db_);
    for (const QString& sql : statements) {
        if (!query.exec(sql)) {
            qWarning() << "Database: createSchema failed:" << query.lastError().text();
            return false;
        }
    }
    return true;
}

bool Database::migrate(int fromVersion)
{
    if (fromVersion == 1) {
        return migrateV1ToV2();
    }
    qWarning() << "Database: no migration path from schema version" << fromVersion;
    return false;
}

// v1 → v2（09 号文档 §2.3 / 03 号文档 §5）：
// 新增 categories/sessions，统计表重建为 (date|date,hour, session_id) 主键，
// 旧数据统一归入内置"日常统计"的初始会话（session_id = 1）。
bool Database::migrateV1ToV2()
{
    if (!beginTransaction()) {
        return false;
    }

    auto exec = [this](const QString& sql) {
        QSqlQuery query(db_);
        if (!query.exec(sql)) {
            qWarning() << "Database: migration statement failed:" << sql
                       << query.lastError().text();
            return false;
        }
        query.finish(); // 显式释放语句，避免后续 DROP TABLE 报 "table is locked"
        return true;
    };

    const bool ok = createCategoryTables()
        && exec(QStringLiteral("DROP TABLE IF EXISTS daily_stats_v1"))
        && exec(QStringLiteral("ALTER TABLE daily_stats RENAME TO daily_stats_v1"))
        && exec(kDailyStatsDdl)
        && exec(QStringLiteral("INSERT INTO daily_stats(date, session_id, mouse_distance_m, "
                               "key_press_count, left_click_count, right_click_count, "
                               "scroll_steps, active_minutes) "
                               "SELECT date, 1, mouse_distance_m, key_press_count, "
                               "left_click_count, right_click_count, scroll_steps, "
                               "active_minutes FROM daily_stats_v1"))
        && exec(QStringLiteral("DROP TABLE daily_stats_v1"))
        && exec(QStringLiteral("DROP TABLE IF EXISTS hourly_stats_v1"))
        && exec(QStringLiteral("ALTER TABLE hourly_stats RENAME TO hourly_stats_v1"))
        && exec(kHourlyStatsDdl)
        && exec(QStringLiteral("INSERT INTO hourly_stats(date, hour, session_id, "
                               "mouse_distance_m, key_press_count) "
                               "SELECT date, hour, 1, mouse_distance_m, key_press_count "
                               "FROM hourly_stats_v1"))
        && exec(QStringLiteral("DROP TABLE hourly_stats_v1"))
        && exec(QStringLiteral(
            "CREATE INDEX IF NOT EXISTS idx_daily_session ON daily_stats(session_id)"))
        && exec(QStringLiteral(
            "CREATE INDEX IF NOT EXISTS idx_hourly_date ON hourly_stats(date)"))
        && exec(QStringLiteral(
            "CREATE INDEX IF NOT EXISTS idx_hourly_session ON hourly_stats(session_id)"))
        && exec(QStringLiteral("INSERT INTO meta(key, value) VALUES('schema_version', '%1') "
                               "ON CONFLICT(key) DO UPDATE SET value = excluded.value")
                    .arg(kSchemaVersion));

    if (!ok || !commitTransaction()) {
        rollbackTransaction();
        qWarning() << "Database: v1 -> v2 migration failed, rolled back";
        return false;
    }

    qInfo() << "Database: schema migrated v1 -> v2";
    defaultSessionId_ = 1;
    return true;
}

bool Database::handleCorruption()
{
    close();

    const QString stamp = QString::number(QDateTime::currentSecsSinceEpoch());
    const QStringList sidecars = {
        filePath_,
        filePath_ + QStringLiteral("-wal"),
        filePath_ + QStringLiteral("-shm"),
    };
    for (const QString& file : sidecars) {
        if (QFileInfo::exists(file)) {
            const QString backup = file + QStringLiteral(".corrupt-") + stamp;
            if (!QFile::rename(file, backup)) {
                qWarning() << "Database: failed to back up corrupted file:" << file;
            }
        }
    }

    db_ = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName());
    db_.setDatabaseName(filePath_);
    if (!db_.open()) {
        qWarning() << "Database: reopen after corruption failed:" << db_.lastError().text();
        return false;
    }

    QSqlQuery pragma(db_);
    pragma.exec(QStringLiteral("PRAGMA journal_mode=WAL"));
    pragma.exec(QStringLiteral("PRAGMA synchronous=NORMAL"));

    if (!createSchema()) {
        return false;
    }

    qWarning() << "Database: corrupted database was backed up and rebuilt:" << filePath_;
    return true;
}

bool Database::upsertDaily(const DailyStats& record)
{
    const int sessionId =
        record.sessionId > 0 ? record.sessionId : (defaultSessionId_ > 0 ? defaultSessionId_ : 1);

    QSqlQuery query(db_);
    query.prepare(QStringLiteral(
        "INSERT INTO daily_stats(date, session_id, mouse_distance_m, key_press_count, "
        "left_click_count, right_click_count, scroll_steps, active_minutes) "
        "VALUES(?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(date, session_id) DO UPDATE SET "
        "mouse_distance_m = excluded.mouse_distance_m, "
        "key_press_count = excluded.key_press_count, "
        "left_click_count = excluded.left_click_count, "
        "right_click_count = excluded.right_click_count, "
        "scroll_steps = excluded.scroll_steps, "
        "active_minutes = excluded.active_minutes"));
    query.addBindValue(dateKey(record.date));
    query.addBindValue(sessionId);
    query.addBindValue(record.mouseDistanceM);
    query.addBindValue(record.keyPressCount);
    query.addBindValue(record.leftClickCount);
    query.addBindValue(record.rightClickCount);
    query.addBindValue(record.scrollSteps);
    query.addBindValue(record.activeMinutes);

    if (!query.exec()) {
        qWarning() << "Database: upsertDaily failed:" << query.lastError().text();
        return false;
    }
    return true;
}

bool Database::upsertHourly(const QDate& date, const HourlyStats& record)
{
    const int sessionId =
        record.sessionId > 0 ? record.sessionId : (defaultSessionId_ > 0 ? defaultSessionId_ : 1);

    QSqlQuery query(db_);
    query.prepare(QStringLiteral(
        "INSERT INTO hourly_stats(date, hour, session_id, mouse_distance_m, key_press_count) "
        "VALUES(?, ?, ?, ?, ?) "
        "ON CONFLICT(date, hour, session_id) DO UPDATE SET "
        "mouse_distance_m = excluded.mouse_distance_m, "
        "key_press_count = excluded.key_press_count"));
    query.addBindValue(dateKey(date));
    query.addBindValue(record.hour);
    query.addBindValue(sessionId);
    query.addBindValue(record.mouseDistanceM);
    query.addBindValue(record.keyPressCount);

    if (!query.exec()) {
        qWarning() << "Database: upsertHourly failed:" << query.lastError().text();
        return false;
    }
    return true;
}

QList<DailyStats> Database::queryDaily(const QDate& from, const QDate& to, int sessionId,
                                       int categoryId) const
{
    QList<DailyStats> result;

    QString sql = QStringLiteral(
        "SELECT d.date, SUM(d.mouse_distance_m), SUM(d.key_press_count), "
        "SUM(d.left_click_count), SUM(d.right_click_count), SUM(d.scroll_steps), "
        "SUM(d.active_minutes) FROM daily_stats d");
    const bool filterByCategory = sessionId < 0 && categoryId >= 0;
    if (filterByCategory) {
        sql += QStringLiteral(" JOIN sessions s ON s.id = d.session_id");
    }
    sql += QStringLiteral(" WHERE d.date >= ? AND d.date <= ?");
    if (sessionId >= 0) {
        sql += QStringLiteral(" AND d.session_id = ?");
    } else if (filterByCategory) {
        sql += QStringLiteral(" AND s.category_id = ?");
    }
    sql += QStringLiteral(" GROUP BY d.date ORDER BY d.date");

    QSqlQuery query(db_);
    query.prepare(sql);
    query.addBindValue(dateKey(from));
    query.addBindValue(dateKey(to));
    if (sessionId >= 0) {
        query.addBindValue(sessionId);
    } else if (filterByCategory) {
        query.addBindValue(categoryId);
    }

    if (!query.exec()) {
        qWarning() << "Database: queryDaily failed:" << query.lastError().text();
        return result;
    }

    while (query.next()) {
        DailyStats record;
        record.date = QDate::fromString(query.value(0).toString(), Qt::ISODate);
        record.sessionId = sessionId >= 0 ? sessionId : 0;
        record.mouseDistanceM = query.value(1).toDouble();
        record.keyPressCount = query.value(2).toInt();
        record.leftClickCount = query.value(3).toInt();
        record.rightClickCount = query.value(4).toInt();
        record.scrollSteps = query.value(5).toInt();
        record.activeMinutes = query.value(6).toInt();
        result.append(record);
    }
    return result;
}

QList<HourlyStats> Database::queryHourly(const QDate& date, int sessionId, int categoryId) const
{
    QList<HourlyStats> result;
    for (int hour = 0; hour < 24; ++hour) {
        HourlyStats record;
        record.hour = hour;
        record.sessionId = sessionId >= 0 ? sessionId : 0;
        result.append(record);
    }

    QString sql = QStringLiteral(
        "SELECT d.hour, SUM(d.mouse_distance_m), SUM(d.key_press_count) FROM hourly_stats d");
    const bool filterByCategory = sessionId < 0 && categoryId >= 0;
    if (filterByCategory) {
        sql += QStringLiteral(" JOIN sessions s ON s.id = d.session_id");
    }
    sql += QStringLiteral(" WHERE d.date = ?");
    if (sessionId >= 0) {
        sql += QStringLiteral(" AND d.session_id = ?");
    } else if (filterByCategory) {
        sql += QStringLiteral(" AND s.category_id = ?");
    }
    sql += QStringLiteral(" GROUP BY d.hour");

    QSqlQuery query(db_);
    query.prepare(sql);
    query.addBindValue(dateKey(date));
    if (sessionId >= 0) {
        query.addBindValue(sessionId);
    } else if (filterByCategory) {
        query.addBindValue(categoryId);
    }

    if (!query.exec()) {
        qWarning() << "Database: queryHourly failed:" << query.lastError().text();
        return result;
    }

    while (query.next()) {
        const int hour = query.value(0).toInt();
        if (hour >= 0 && hour < 24) {
            result[hour].mouseDistanceM = query.value(1).toDouble();
            result[hour].keyPressCount = query.value(2).toInt();
        }
    }
    return result;
}

int Database::purgeBefore(const QDate& cutoff)
{
    if (!beginTransaction()) {
        return -1;
    }

    QSqlQuery query(db_);
    query.prepare(QStringLiteral("DELETE FROM daily_stats WHERE date < ?"));
    query.addBindValue(dateKey(cutoff));
    if (!query.exec()) {
        qWarning() << "Database: purge daily failed:" << query.lastError().text();
        rollbackTransaction();
        return -1;
    }
    const int removed = query.numRowsAffected();

    query.prepare(QStringLiteral("DELETE FROM hourly_stats WHERE date < ?"));
    query.addBindValue(dateKey(cutoff));
    if (!query.exec()) {
        qWarning() << "Database: purge hourly failed:" << query.lastError().text();
        rollbackTransaction();
        return -1;
    }

    if (!commitTransaction()) {
        return -1;
    }
    return removed;
}

QList<Category> Database::categories() const
{
    QList<Category> result;
    QSqlQuery query(db_);
    if (!query.exec(QStringLiteral(
            "SELECT id, name, remark, is_builtin, created_at FROM categories "
            "ORDER BY is_builtin DESC, name"))) {
        qWarning() << "Database: query categories failed:" << query.lastError().text();
        return result;
    }
    while (query.next()) {
        Category category;
        category.id = query.value(0).toInt();
        category.name = query.value(1).toString();
        category.remark = query.value(2).toString();
        category.isBuiltin = query.value(3).toInt() != 0;
        category.createdAt = query.value(4).toString();
        result.append(category);
    }
    return result;
}

int Database::createCategory(const QString& name, const QString& remark)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        return -1;
    }

    QSqlQuery query(db_);
    query.prepare(QStringLiteral(
        "INSERT INTO categories(name, remark, is_builtin, created_at) VALUES(?, ?, 0, ?)"));
    query.addBindValue(trimmed);
    query.addBindValue(remarkText(remark));
    query.addBindValue(nowIso());
    if (!query.exec()) {
        qWarning() << "Database: create category failed:" << query.lastError().text();
        return -1;
    }
    return query.lastInsertId().toInt();
}

bool Database::updateCategory(int id, const QString& name, const QString& remark)
{
    const QString trimmed = name.trimmed();
    if (id <= 0 || trimmed.isEmpty()) {
        return false;
    }

    // 内置类别只允许改备注（09 号文档 Q8）
    QSqlQuery info(db_);
    info.prepare(QStringLiteral("SELECT is_builtin FROM categories WHERE id = ?"));
    info.addBindValue(id);
    if (!info.exec() || !info.next()) {
        return false;
    }
    const bool isBuiltin = info.value(0).toInt() != 0;

    QSqlQuery query(db_);
    if (isBuiltin) {
        query.prepare(QStringLiteral("UPDATE categories SET remark = ? WHERE id = ?"));
        query.addBindValue(remarkText(remark));
        query.addBindValue(id);
    } else {
        query.prepare(
            QStringLiteral("UPDATE categories SET name = ?, remark = ? WHERE id = ?"));
        query.addBindValue(trimmed);
        query.addBindValue(remarkText(remark));
        query.addBindValue(id);
    }
    if (!query.exec()) {
        qWarning() << "Database: update category failed:" << query.lastError().text();
        return false;
    }
    return query.numRowsAffected() > 0;
}

bool Database::removeCategory(int id)
{
    if (id <= 0) {
        return false;
    }

    QSqlQuery info(db_);
    info.prepare(QStringLiteral("SELECT is_builtin FROM categories WHERE id = ?"));
    info.addBindValue(id);
    if (!info.exec() || !info.next() || info.value(0).toInt() != 0) {
        return false; // 不存在或内置类别
    }

    if (!beginTransaction()) {
        return false;
    }
    QSqlQuery delSessions(db_);
    delSessions.prepare(QStringLiteral("DELETE FROM sessions WHERE category_id = ?"));
    delSessions.addBindValue(id);
    QSqlQuery delCategory(db_);
    delCategory.prepare(QStringLiteral("DELETE FROM categories WHERE id = ?"));
    delCategory.addBindValue(id);
    if (!delSessions.exec() || !delCategory.exec() || !commitTransaction()) {
        rollbackTransaction();
        qWarning() << "Database: remove category failed";
        return false;
    }
    return true;
}

int Database::builtinCategoryId() const
{
    QSqlQuery query(db_);
    if (!query.exec(QStringLiteral(
            "SELECT id FROM categories WHERE is_builtin = 1 ORDER BY id LIMIT 1"))) {
        return -1;
    }
    if (!query.next()) {
        return -1;
    }
    return query.value(0).toInt();
}

int Database::activeSessionId() const
{
    QSqlQuery query(db_);
    if (!query.exec(QStringLiteral(
            "SELECT id FROM sessions WHERE ended_at IS NULL ORDER BY id DESC LIMIT 1"))) {
        qWarning() << "Database: query active session failed:" << query.lastError().text();
        return -1;
    }
    if (!query.next()) {
        return -1;
    }
    return query.value(0).toInt();
}

int Database::sessionCategoryId(int sessionId) const
{
    if (sessionId <= 0) {
        return -1;
    }
    QSqlQuery query(db_);
    query.prepare(QStringLiteral("SELECT category_id FROM sessions WHERE id = ?"));
    query.addBindValue(sessionId);
    if (!query.exec() || !query.next()) {
        return -1;
    }
    return query.value(0).toInt();
}

int Database::startSession(int categoryId)
{
    QSqlQuery check(db_);
    check.prepare(QStringLiteral("SELECT 1 FROM categories WHERE id = ?"));
    check.addBindValue(categoryId);
    if (!check.exec() || !check.next()) {
        qWarning() << "Database: start session for unknown category" << categoryId;
        return -1;
    }

    if (!beginTransaction()) {
        return -1;
    }

    const QString startedAt = nowIso();
    QSqlQuery end(db_);
    end.prepare(QStringLiteral("UPDATE sessions SET ended_at = ? WHERE ended_at IS NULL"));
    end.addBindValue(startedAt);
    if (!end.exec()) {
        rollbackTransaction();
        qWarning() << "Database: end active session failed:" << end.lastError().text();
        return -1;
    }

    // 当日已有该类别的已结束会话（切换走又切回，如"项目 A"→"日常统计"）：
    // 复用原会话而不是新建空会话，保证当日的既有数据能被读回并与后续增量累加。
    int sessionId = -1;
    {
        QSqlQuery reuse(db_);
        reuse.prepare(QStringLiteral(
            "SELECT id FROM sessions WHERE category_id = ? AND ended_at IS NOT NULL "
            "AND substr(ended_at, 1, 10) = ? ORDER BY id DESC LIMIT 1"));
        reuse.addBindValue(categoryId);
        reuse.addBindValue(dateKey(QDate::currentDate()));
        if (reuse.exec() && reuse.next()) {
            sessionId = reuse.value(0).toInt();
        }
        reuse.finish();
    }

    if (sessionId > 0) {
        QSqlQuery revive(db_);
        revive.prepare(QStringLiteral("UPDATE sessions SET ended_at = NULL WHERE id = ?"));
        revive.addBindValue(sessionId);
        if (!revive.exec()) {
            rollbackTransaction();
            qWarning() << "Database: revive session failed:" << revive.lastError().text();
            return -1;
        }
    } else {
        QSqlQuery start(db_);
        start.prepare(QStringLiteral(
            "INSERT INTO sessions(category_id, started_at, ended_at) VALUES(?, ?, NULL)"));
        start.addBindValue(categoryId);
        start.addBindValue(startedAt);
        if (!start.exec()) {
            rollbackTransaction();
            qWarning() << "Database: start session failed:" << start.lastError().text();
            return -1;
        }
        sessionId = start.lastInsertId().toInt();
    }

    if (!commitTransaction()) {
        return -1;
    }

    // 该类别当日数据可能分散在多个会话（历次切换产生）：合并到本次会话，
    // 保证界面读回的是"今天该类别"的完整数据并继续累加。
    consolidateCategoryRows(categoryId, sessionId, QDate::currentDate());

    defaultSessionId_ = sessionId;
    return sessionId;
}

// 同一类别同一天的统计数据只应落在一个会话里（界面按会话读取当日总量）。
// 历史上多次切换/旧版本会留下多个会话，这里按日期把该类别所有会话的当日行
// 求和后写入目标会话，并删除其它会话的当日行，避免"切回类别只看到几米"。
bool Database::consolidateCategoryRows(int categoryId, int sessionId, const QDate& date)
{
    if (categoryId <= 0 || sessionId <= 0 || !date.isValid()) {
        return false;
    }
    const QString day = dateKey(date);

    // 1) 先读出该类别当日的合计（含目标会话自身）
    DailyStats total;
    bool hasDaily = false;
    {
        QSqlQuery query(db_);
        query.prepare(QStringLiteral(
            "SELECT SUM(d.mouse_distance_m), SUM(d.key_press_count), SUM(d.left_click_count), "
            "SUM(d.right_click_count), SUM(d.scroll_steps), SUM(d.active_minutes) "
            "FROM daily_stats d JOIN sessions s ON s.id = d.session_id "
            "WHERE s.category_id = ? AND d.date = ?"));
        query.addBindValue(categoryId);
        query.addBindValue(day);
        if (query.exec() && query.next() && !query.value(0).isNull()) {
            hasDaily = true;
            total.mouseDistanceM = query.value(0).toDouble();
            total.keyPressCount = query.value(1).toInt();
            total.leftClickCount = query.value(2).toInt();
            total.rightClickCount = query.value(3).toInt();
            total.scrollSteps = query.value(4).toInt();
            total.activeMinutes = query.value(5).toInt();
        }
    }

    struct HourSum {
        int hour = 0;
        double distanceM = 0.0;
        int keyPresses = 0;
    };
    QList<HourSum> hours;
    {
        QSqlQuery query(db_);
        query.prepare(QStringLiteral(
            "SELECT d.hour, SUM(d.mouse_distance_m), SUM(d.key_press_count) "
            "FROM hourly_stats d JOIN sessions s ON s.id = d.session_id "
            "WHERE s.category_id = ? AND d.date = ? GROUP BY d.hour"));
        query.addBindValue(categoryId);
        query.addBindValue(day);
        if (query.exec()) {
            while (query.next()) {
                HourSum sum;
                sum.hour = query.value(0).toInt();
                sum.distanceM = query.value(1).toDouble();
                sum.keyPresses = query.value(2).toInt();
                hours.append(sum);
            }
        }
    }

    if (!hasDaily && hours.isEmpty()) {
        return true; // 当日无数据，无需归并
    }

    if (!beginTransaction()) {
        return false;
    }

    // 2) 清掉该类别当日的全部行（包含目标会话自身的旧行）
    const QString deleteDaily = QStringLiteral(
        "DELETE FROM daily_stats WHERE date = ? AND session_id IN "
        "(SELECT id FROM sessions WHERE category_id = ?)");
    const QString deleteHourly = QStringLiteral(
        "DELETE FROM hourly_stats WHERE date = ? AND session_id IN "
        "(SELECT id FROM sessions WHERE category_id = ?)");
    {
        QSqlQuery query(db_);
        query.prepare(deleteDaily);
        query.addBindValue(day);
        query.addBindValue(categoryId);
        if (!query.exec()) {
            qWarning() << "Database: consolidate daily delete failed:" << query.lastError().text();
            rollbackTransaction();
            return false;
        }
        query.prepare(deleteHourly);
        query.addBindValue(day);
        query.addBindValue(categoryId);
        if (!query.exec()) {
            qWarning() << "Database: consolidate hourly delete failed:" << query.lastError().text();
            rollbackTransaction();
            return false;
        }
    }

    // 3) 合计写回目标会话
    if (hasDaily) {
        total.date = date;
        total.sessionId = sessionId;
        if (!upsertDaily(total)) {
            rollbackTransaction();
            return false;
        }
    }
    for (const HourSum& sum : hours) {
        HourlyStats record;
        record.hour = sum.hour;
        record.sessionId = sessionId;
        record.mouseDistanceM = sum.distanceM;
        record.keyPressCount = sum.keyPresses;
        if (!upsertHourly(date, record)) {
            rollbackTransaction();
            return false;
        }
    }

    if (!commitTransaction()) {
        return false;
    }
    return true;
}

bool Database::endActiveSession()
{
    QSqlQuery query(db_);
    query.prepare(QStringLiteral("UPDATE sessions SET ended_at = ? WHERE ended_at IS NULL"));
    query.addBindValue(nowIso());
    if (!query.exec()) {
        qWarning() << "Database: end session failed:" << query.lastError().text();
        return false;
    }
    return true;
}

int Database::ensureDefaultSession()
{
    const int active = activeSessionId();
    if (active > 0) {
        // 启动时也可能存在旧版本留下的多会话碎片：先归并到活跃会话再读缓存
        const int categoryId = sessionCategoryId(active);
        if (categoryId > 0) {
            consolidateCategoryRows(categoryId, active, QDate::currentDate());
        }
        defaultSessionId_ = active;
        return active;
    }

    int categoryId = builtinCategoryId();
    if (categoryId <= 0) {
        QSqlQuery seed(db_);
        seed.prepare(QStringLiteral(
            "INSERT OR IGNORE INTO categories(id, name, remark, is_builtin, created_at) "
            "VALUES(1, '日常统计', '', 1, ?)"));
        seed.addBindValue(nowIso());
        if (!seed.exec()) {
            qWarning() << "Database: seed builtin category failed:" << seed.lastError().text();
            return -1;
        }
        categoryId = builtinCategoryId();
    }
    if (categoryId <= 0) {
        return -1;
    }
    return startSession(categoryId);
}

bool Database::recordAchievement(const QString& id, const QString& unlockedAtIso)
{
    QSqlQuery query(db_);
    query.prepare(
        QStringLiteral("INSERT OR IGNORE INTO achievements(id, unlocked_at) VALUES(?, ?)"));
    query.addBindValue(id);
    query.addBindValue(unlockedAtIso);
    if (!query.exec()) {
        qWarning() << "Database: record achievement failed:" << query.lastError().text();
        return false;
    }
    return query.numRowsAffected() > 0; // 0 = 已存在（幂等，不重复弹窗，07 号文档 §3.2）
}

QVariantMap Database::achievementUnlocks() const
{
    QVariantMap result;
    QSqlQuery query(db_);
    if (!query.exec(QStringLiteral("SELECT id, unlocked_at FROM achievements"))) {
        qWarning() << "Database: query achievements failed:" << query.lastError().text();
        return result;
    }
    while (query.next()) {
        result.insert(query.value(0).toString(), query.value(1).toString());
    }
    return result;
}

int Database::seedAnalogyRules()
{
    // 空表时从 qrc 内置资源导入（M6 增补，PRD 3.8.1：200 条，距离/按键各 100）
    QSqlQuery count(db_);
    if (!count.exec(QStringLiteral("SELECT COUNT(*) FROM analogy_rules")) || !count.next()) {
        qWarning() << "Database: count analogy_rules failed:" << count.lastError().text();
        return -1;
    }
    int total = count.value(0).toInt();
    if (total > 0) {
        return total;
    }

    QFile file(QStringLiteral(":/qml/analogy.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        qWarning() << "Database: analogy rules asset missing :/qml/analogy.json";
        return 0;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    const QJsonObject root = doc.object();

    struct KindMap {
        const char* key;
        const char* kind;
    };
    const KindMap kinds[] = {
        {"distance", "distance"},
        {"keystrokes", "keystrokes"},
    };

    if (!beginTransaction()) {
        return total;
    }
    QSqlQuery insert(db_);
    insert.prepare(QStringLiteral(
        "INSERT INTO analogy_rules(kind, ref_value, ref_text) VALUES(?, ?, ?)"));
    for (const KindMap& km : kinds) {
        const QJsonArray arr = root.value(QLatin1String(km.key)).toArray();
        for (const QJsonValue& v : arr) {
            const QJsonObject o = v.toObject();
            const double refValue = o.value(QStringLiteral("refValue")).toDouble();
            const QString text = o.value(QStringLiteral("text")).toString();
            if (refValue <= 0.0 || text.isEmpty()) {
                continue;
            }
            insert.addBindValue(QLatin1String(km.kind));
            insert.addBindValue(refValue);
            insert.addBindValue(text);
            if (!insert.exec()) {
                qWarning() << "Database: seed analogy failed:" << insert.lastError().text();
            }
        }
    }
    if (!commitTransaction()) {
        return total;
    }

    if (!count.exec(QStringLiteral("SELECT COUNT(*) FROM analogy_rules")) || !count.next()) {
        return 0;
    }
    total = count.value(0).toInt();
    qInfo() << "Database: analogy rules seeded," << total << "entries";
    return total;
}

QList<AnalogyRule> Database::analogyRules(const QString& kind) const
{
    QList<AnalogyRule> result;
    QSqlQuery query(db_);
    query.prepare(QStringLiteral(
        "SELECT ref_value, ref_text FROM analogy_rules WHERE kind = ? ORDER BY id"));
    query.addBindValue(kind);
    if (!query.exec()) {
        qWarning() << "Database: query analogy_rules failed:" << query.lastError().text();
        return result;
    }
    while (query.next()) {
        AnalogyRule rule;
        rule.refValue = query.value(0).toDouble();
        rule.text = query.value(1).toString();
        result.append(rule);
    }
    return result;
}

int Database::schemaVersion() const
{
    QSqlQuery query(db_);
    if (!query.exec(QStringLiteral("SELECT value FROM meta WHERE key = 'schema_version'"))
        || !query.next()) {
        return 0;
    }
    return query.value(0).toInt();
}
