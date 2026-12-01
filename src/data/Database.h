#pragma once

#include <QDate>
#include <QList>
#include <QSqlDatabase>
#include <QString>
#include <QVariantMap>

// 当日聚合统计（对应 daily_stats 表）
struct DailyStats {
    QDate date;
    int sessionId = 0; // 归属会话；0 = 未指定（写入时取当前活跃会话）
    double mouseDistanceM = 0.0;
    int keyPressCount = 0;
    int leftClickCount = 0;
    int rightClickCount = 0;
    int scrollSteps = 0;
    int activeMinutes = 0;
};

// 单小时统计（对应 hourly_stats 表）
struct HourlyStats {
    int hour = 0; // 0-23
    int sessionId = 0;
    double mouseDistanceM = 0.0;
    int keyPressCount = 0;
};

// 类比规则条目（对应 analogy_rules 表）：参照物基准值与描述文本
// （M6 增补，PRD 3.8.1：距离单位米、按键单位次）
struct AnalogyRule {
    double refValue = 1.0;
    QString text;
};

// 统计类别（对应 categories 表，09 号文档 §1.3）
struct Category {
    int id = 0;
    QString name;
    QString remark;
    bool isBuiltin = false;
    QString createdAt;
};

// 统计会话（对应 sessions 表）：一次"激活某类别"的时间段，
// endedAt 为空表示当前活跃（全库至多一条，见唯一索引）。
struct Session {
    int id = 0;
    int categoryId = 0;
    QString startedAt;
    QString endedAt;
};

// SQLite 存储层封装（设计见 docs/tech/03-数据存储设计.md）。
// 仅限主线程使用；写入为"覆盖写"UPSERT，同一快照重复写入不翻倍。
class Database
{
public:
    static constexpr int kSchemaVersion = 2;

    Database() = default;
    ~Database();

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    static QString connectionName();

    // 默认数据库文件位置（03 号文档 §2：%APPDATA%\CursorFlow\stats.db 等）
    static QString defaultFilePath();

    // 打开数据库并确保 schema 就绪（v1 库自动迁移到 v2，见 03 号文档 §5）。
    // 检测到损坏文件时自动备份（*.corrupt-<ts>）后重建，见 03 号文档 §7。
    bool open(const QString& filePath);
    void close();
    bool isOpen() const { return db_.isOpen(); }

    bool beginTransaction();
    bool commitTransaction();
    void rollbackTransaction();

    // sessionId <= 0 时写入当前活跃会话（03 号文档 §3.2）。
    bool upsertDaily(const DailyStats& record);
    bool upsertHourly(const QDate& date, const HourlyStats& record);

    // 指定日期区间（含边界）的日统计，按日期升序。
    // 默认（sessionId<0 且 categoryId<0）按日期聚合全部会话，兼容旧行为；
    // sessionId>=0 只看该会话；否则 categoryId>=0 看该类别下所有会话。
    QList<DailyStats> queryDaily(const QDate& from, const QDate& to, int sessionId = -1,
                                 int categoryId = -1) const;

    // 固定返回 24 项，缺失小时补零（03 号文档 §4）；过滤语义同 queryDaily。
    QList<HourlyStats> queryHourly(const QDate& date, int sessionId = -1,
                                   int categoryId = -1) const;

    // 删除早于 cutoff 的日/小时数据，返回删除的 daily 行数，失败返回 -1（03 号文档 §3.3）。
    int purgeBefore(const QDate& cutoff);

    // ---- 统计类别（09 号文档 §2.2）----
    // 按"内置优先、名称升序"返回全部类别。
    QList<Category> categories() const;
    // 名称必填且唯一；返回新类别 id，失败（空名/重名/写库失败）返回 -1。
    int createCategory(const QString& name, const QString& remark);
    bool updateCategory(int id, const QString& name, const QString& remark);
    // 内置类别不可删除；删除时一并移除其会话记录，历史统计数据保留（孤儿行仍计入"全部"）。
    bool removeCategory(int id);
    // 内置"日常统计"类别 id（迁移/兜底用，找不到返回 -1）。
    int builtinCategoryId() const;

    // ---- 统计会话（09 号文档 §1.3）----
    int activeSessionId() const;
    int sessionCategoryId(int sessionId) const;
    // 结束当前活跃会话并开启指定类别的新会话；返回新会话 id，失败返回 -1。
    int startSession(int categoryId);
    bool endActiveSession();
    // 没有活跃会话时（如全新库/异常退出）为内置类别补开一个；返回活跃会话 id。
    // 已存在活跃会话时会把该类别当日分散在多个会话里的数据合并到活跃会话。
    int ensureDefaultSession();

    // 成就（M5 7.3，07 号文档 §3.2）：INSERT OR IGNORE 幂等写入，返回是否"新"解锁
    // （false = 已存在或写入失败，不重复弹窗）。
    bool recordAchievement(const QString& id, const QString& unlockedAtIso);

    // 已解锁成就：id → 达成时间（ISO 字符串）
    QVariantMap achievementUnlocks() const;

    // 类比规则库（M6 增补，PRD 3.8.1）：kind = "distance"（米）/ "keystrokes"（次）。
    // 首次建库时从 qrc :/qml/analogy.json（200 条）导入空表，返回表内条目总数。
    int seedAnalogyRules();

    // 读取指定类别的全部类比条目（按 id 升序）。
    QList<AnalogyRule> analogyRules(const QString& kind) const;

    int schemaVersion() const;

private:
    bool createSchema();
    bool migrate(int fromVersion);
    bool createCategoryTables();
    bool migrateV1ToV2();
    // 把同一类别在指定日期的所有会话数据归并到目标会话（同一天数据不因多次切换而分散）
    bool consolidateCategoryRows(int categoryId, int sessionId, const QDate& date);
    bool handleCorruption();

    QSqlDatabase db_;
    QString filePath_;
    int defaultSessionId_ = 1;
};
