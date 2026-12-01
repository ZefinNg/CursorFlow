#include "app/HistoryController.h"

#include <QDate>
#include <QHash>
#include <QVariantMap>

HistoryController::HistoryController(Database* database, DataManager* dataManager,
                                     QObject* parent)
    : QObject(parent)
    , db_(database)
    , dataManager_(dataManager)
{
    Q_ASSERT(db_);
    Q_ASSERT(dataManager_);
    connect(dataManager_, &DataManager::todayChanged, this, &HistoryController::dataChanged);
    connect(dataManager_, &DataManager::statsSaved, this, &HistoryController::dataChanged);
}

QVariantMap HistoryController::hourlyToMap(const HourlyStats& record)
{
    QVariantMap map;
    map.insert(QStringLiteral("hour"), record.hour);
    map.insert(QStringLiteral("distance"), record.mouseDistanceM);
    map.insert(QStringLiteral("keys"), record.keyPressCount);
    return map;
}

QVariantList HistoryController::todayHourly() const
{
    const QList<HourlyStats> hours = dataManager_->todayHourly();
    QVariantList list;
    list.reserve(hours.size());
    for (const HourlyStats& record : hours) {
        list.append(hourlyToMap(record));
    }
    return list;
}

QVariantList HistoryController::dailySeries(int days) const
{
    return dailySeriesForCategory(days, -1);
}

QVariantList HistoryController::dailySeriesForCategory(int days, int categoryId) const
{
    QVariantList list;
    if (days <= 0) {
        return list;
    }

    const QDate today = QDate::currentDate();
    const QDate from = today.addDays(-(days - 1));

    QHash<QDate, DailyStats> byDate;
    const QList<DailyStats> rows = db_->queryDaily(from, today, -1, categoryId);
    byDate.reserve(rows.size());
    for (const DailyStats& row : rows) {
        byDate.insert(row.date, row);
    }

    // 今日以内存缓存为准：1h 落盘间隔内的实时增量尚不在库中（03 号文档 §3.2），
    // 且仅当查看"全部"或"当前活跃类别"时才合并（其它类别不含今天的实时数据）。
    // 注意：库中今日可能已有其它会话的数据，合并时按
    // "库内聚合 - 活跃会话已落盘部分 + 活跃会话实时缓存" 计算，避免重复或丢失。
    if (includesLiveData(categoryId)) {
        const DailyStats live = dataManager_->today();
        if (live.date == today) {
            DailyStats merged = byDate.value(today);
            const QList<DailyStats> persisted =
                db_->queryDaily(today, today, dataManager_->activeSessionId());
            if (!persisted.isEmpty()) {
                merged.mouseDistanceM -= persisted.first().mouseDistanceM;
                merged.keyPressCount -= persisted.first().keyPressCount;
                merged.leftClickCount -= persisted.first().leftClickCount;
                merged.rightClickCount -= persisted.first().rightClickCount;
                merged.scrollSteps -= persisted.first().scrollSteps;
                merged.activeMinutes -= persisted.first().activeMinutes;
            }
            merged.date = today;
            merged.mouseDistanceM = qMax(0.0, merged.mouseDistanceM) + live.mouseDistanceM;
            merged.keyPressCount = qMax(0, merged.keyPressCount) + live.keyPressCount;
            merged.leftClickCount = qMax(0, merged.leftClickCount) + live.leftClickCount;
            merged.rightClickCount = qMax(0, merged.rightClickCount) + live.rightClickCount;
            merged.scrollSteps = qMax(0, merged.scrollSteps) + live.scrollSteps;
            merged.activeMinutes = qMax(0, merged.activeMinutes) + live.activeMinutes;
            byDate.insert(today, merged);
        }
    }

    // 缺失日期补零（03 号文档 §4 queryDaily 语义）
    list.reserve(days);
    for (QDate date = from; date <= today; date = date.addDays(1)) {
        QVariantMap map;
        map.insert(QStringLiteral("date"), date.toString(Qt::ISODate));
        const auto it = byDate.constFind(date);
        map.insert(QStringLiteral("distance"),
                   it == byDate.constEnd() ? 0.0 : it->mouseDistanceM);
        map.insert(QStringLiteral("keys"), it == byDate.constEnd() ? 0 : it->keyPressCount);
        list.append(map);
    }
    return list;
}

QVariantList HistoryController::hourlySeries(const QDate& date) const
{
    return hourlySeriesForCategory(date, -1);
}

QVariantList HistoryController::hourlySeriesForCategory(const QDate& date, int categoryId) const
{
    // 24 项，已补零；categoryId < 0 时按小时聚合全部类别
    QList<HourlyStats> hours = db_->queryHourly(date, -1, categoryId);

    // 今日实时增量只归属活跃会话：按"库内聚合 - 活跃已落盘 + 活跃实时"合并
    if (date == QDate::currentDate() && includesLiveData(categoryId)) {
        const QList<HourlyStats> persisted =
            db_->queryHourly(date, dataManager_->activeSessionId());
        const QList<HourlyStats> live = dataManager_->todayHourly();
        for (int hour = 0; hour < hours.size() && hour < 24; ++hour) {
            hours[hour].mouseDistanceM = qMax(0.0, hours[hour].mouseDistanceM
                                                     - persisted[hour].mouseDistanceM)
                + live[hour].mouseDistanceM;
            hours[hour].keyPressCount =
                qMax(0, hours[hour].keyPressCount - persisted[hour].keyPressCount)
                + live[hour].keyPressCount;
        }
    }

    QVariantList list;
    list.reserve(hours.size());
    for (const HourlyStats& record : hours) {
        list.append(hourlyToMap(record));
    }
    return list;
}

bool HistoryController::includesLiveData(int categoryId) const
{
    if (categoryId < 0) {
        return true; // 全部类别
    }
    const int activeCategory = db_->sessionCategoryId(dataManager_->activeSessionId());
    return activeCategory > 0 && activeCategory == categoryId;
}
