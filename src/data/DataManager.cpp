#include "data/DataManager.h"

#include <QDebug>
#include <QTime>

DataManager::DataManager(Database* database, QObject* parent)
    : QObject(parent)
    , db_(database)
{
    saveTimer_.setInterval(saveIntervalMs_);
    connect(&saveTimer_, &QTimer::timeout, this, &DataManager::onSaveTimer);
}

bool DataManager::start(const QString& filePath)
{
    if (!db_->isOpen() && !db_->open(filePath)) {
        return false;
    }

    // 恢复/补开活跃会话（09 号文档 §3.2：内存缓存只维护一个活跃会话）
    activeSessionId_ = db_->ensureDefaultSession();
    if (activeSessionId_ <= 0) {
        qWarning() << "DataManager: no active session available";
        return false;
    }

    resetCache(QDate::currentDate());
    loadFromDatabase();

    // 每日首次 flush 前的启动清理（03 号文档 §3.3）
    if (retentionDays_ > 0) {
        db_->purgeBefore(QDate::currentDate().addDays(-retentionDays_));
    }

    saveTimer_.start();
    return true;
}

void DataManager::stop()
{
    saveTimer_.stop();
    flush();
}

void DataManager::flush()
{
    saveSnapshot();
}

// 切换归属（09 号文档 Q4）：调用方须先 flush 旧会话；这里只做"切缓存 + 读回新会话当日数据"。
// 不在本函数内再次落盘：切换时 Database 已把该类别当日行归并到新会话，
// 若再用旧缓存覆盖写旧会话，会造成"全部"口径重复计数。
void DataManager::setActiveSession(int sessionId)
{
    if (sessionId <= 0 || sessionId == activeSessionId_) {
        return;
    }

    activeSessionId_ = sessionId;
    resetCache(QDate::currentDate());
    loadFromDatabase();
    emit todayChanged();
}

void DataManager::applyDelta(const InputDelta& delta)
{
    rolloverIfNeeded();

    cache_.mouseDistanceM += delta.distanceMeters;
    cache_.keyPressCount += delta.keyPresses;
    cache_.leftClickCount += delta.leftClicks;
    cache_.rightClickCount += delta.rightClicks;
    cache_.scrollSteps += delta.scrollStepsAbs;
    activeSeconds_ += delta.activeSeconds;

    const int hour = QTime::currentTime().hour();
    hours_[hour].distanceM += delta.distanceMeters;
    hours_[hour].keyPresses += delta.keyPresses;

    emit todayChanged();
}

void DataManager::setSaveIntervalMs(int ms)
{
    saveIntervalMs_ = ms;
    saveTimer_.setInterval(ms);
    if (saveTimer_.isActive()) {
        saveTimer_.stop();
        saveTimer_.start();
    }
}

void DataManager::setRetentionDays(int days)
{
    retentionDays_ = days;
}

DailyStats DataManager::today() const
{
    DailyStats result = cache_;
    result.activeMinutes = activeSeconds_ / 60;
    return result;
}

QList<HourlyStats> DataManager::todayHourly() const
{
    QList<HourlyStats> result;
    for (int hour = 0; hour < 24; ++hour) {
        HourlyStats record;
        record.hour = hour;
        record.mouseDistanceM = hours_[hour].distanceM;
        record.keyPressCount = hours_[hour].keyPresses;
        result.append(record);
    }
    return result;
}

void DataManager::onSaveTimer()
{
    rolloverIfNeeded();
    saveSnapshot();
}

// 跨零点：先落盘上一天，再开启新一天缓存（02 号文档 §5，以合并时间归属）。
bool DataManager::rolloverIfNeeded()
{
    const QDate today = QDate::currentDate();
    if (today == cache_.date) {
        return true;
    }
    saveSnapshot();
    resetCache(today);
    return true;
}

bool DataManager::saveSnapshot()
{
    const QDate date = cache_.date;
    if (!date.isValid()) {
        return false;
    }

    DailyStats daily = cache_;
    daily.activeMinutes = activeSeconds_ / 60;
    // 缓存所属会话优先（切换瞬间可能尚未更新 activeSessionId_）
    daily.sessionId = cache_.sessionId > 0 ? cache_.sessionId : activeSessionId_;

    // 切换类别/退出时可能没有任何增量：不写空行，避免为每个类别留下全零记录
    if (daily.mouseDistanceM <= 0.0 && daily.keyPressCount == 0 && daily.leftClickCount == 0
        && daily.rightClickCount == 0 && daily.scrollSteps == 0 && activeSeconds_ == 0) {
        return true;
    }

    // 写入失败重试 3 次，仍失败则保留内存缓存等待下次触发（01 号文档 §6）
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (db_->beginTransaction()) {
            bool ok = db_->upsertDaily(daily);
            for (int hour = 0; ok && hour < 24; ++hour) {
                if (!hours_[hour].active()) {
                    continue;
                }
                HourlyStats record;
                record.hour = hour;
                record.sessionId = daily.sessionId;
                record.mouseDistanceM = hours_[hour].distanceM;
                record.keyPressCount = hours_[hour].keyPresses;
                ok = db_->upsertHourly(date, record);
            }
            if (ok && db_->commitTransaction()) {
                emit statsSaved();
                return true;
            }
            db_->rollbackTransaction();
        }
        qWarning() << "DataManager: save attempt" << attempt + 1 << "failed, cache retained";
    }
    return false;
}

void DataManager::resetCache(const QDate& date)
{
    cache_ = DailyStats();
    cache_.date = date;
    cache_.sessionId = activeSessionId_;
    activeSeconds_ = 0;
    for (HourBucket& bucket : hours_) {
        bucket = HourBucket();
    }
}

// 以数据库当日（当前活跃会话）行为初值恢复缓存，保证覆盖写语义下重启不丢已有数据。
void DataManager::loadFromDatabase()
{
    const QDate today = cache_.date;

    const auto daily = db_->queryDaily(today, today, activeSessionId_);
    if (!daily.isEmpty()) {
        cache_ = daily.first();
        cache_.sessionId = activeSessionId_;
    }
    activeSeconds_ = cache_.activeMinutes * 60; // 秒级精度不落库，按分钟近似恢复

    const auto hourly = db_->queryHourly(today, activeSessionId_);
    for (const HourlyStats& record : hourly) {
        hours_[record.hour].distanceM = record.mouseDistanceM;
        hours_[record.hour].keyPresses = record.keyPressCount;
    }
}
