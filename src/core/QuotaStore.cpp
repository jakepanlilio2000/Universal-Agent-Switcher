#include "core/QuotaStore.hpp"

#include <QStandardPaths>
#include <QDir>
#include <QFileInfo>
#include <QSqlQuery>
#include <QSqlError>
#include <QVariant>
#include <QDateTime>
#include <QTimeZone>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <atomic>

namespace {
std::atomic<uint64_t> s_connectionIdCounter{0};

QString nonNull(const QString &value)
{
    return value.isNull() ? QStringLiteral("") : value;
}

struct ScopedDb {
    QString connName;
    bool temporary{false};
    QSqlDatabase db;

    ScopedDb(const QString &primaryConn, const QString &dbPath, Qt::HANDLE creatorThreadId, bool initialized)
    {
        if (!initialized) {
            return;
        }
        if (QThread::currentThreadId() == creatorThreadId || dbPath == QStringLiteral(":memory:")) {
            connName = primaryConn;
            if (QSqlDatabase::contains(connName)) {
                db = QSqlDatabase::database(connName);
            }
        } else {
            temporary = true;
            const uint64_t seq = s_connectionIdCounter.fetch_add(1, std::memory_order_relaxed);
            connName = QStringLiteral("%1_w_%2").arg(primaryConn).arg(seq);
            db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
            db.setDatabaseName(dbPath);
            if (db.open()) {
                QSqlQuery pragmaQuery(db);
                pragmaQuery.exec(QStringLiteral("PRAGMA busy_timeout = 3000;"));
            }
        }
    }

    ~ScopedDb()
    {
        if (temporary) {
            if (db.isOpen()) {
                db.close();
            }
            db = QSqlDatabase();
            QSqlDatabase::removeDatabase(connName);
        }
    }

    bool isValid() const
    {
        return db.isValid() && db.isOpen();
    }
};
}

QuotaStore::QuotaStore(const QString &customDbPath)
{
    if (customDbPath.isEmpty()) {
        QString baseDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        if (baseDir.isEmpty()) {
            baseDir = QDir::currentPath();
        }
        m_dbPath = baseDir + QStringLiteral("/gemini_quotas.db");
    } else {
        m_dbPath = customDbPath;
    }

    const uint64_t uniqueId = s_connectionIdCounter.fetch_add(1, std::memory_order_relaxed);
    m_connectionName = QStringLiteral("QuotaStoreConnection_%1_%2")
        .arg(reinterpret_cast<quintptr>(this))
        .arg(uniqueId);

    initialize();
}

QuotaStore::~QuotaStore()
{
    close();
}

bool QuotaStore::initialize()
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    if (m_initialized) {
        return true;
    }

    if (m_dbPath != QStringLiteral(":memory:")) {
        const QFileInfo fileInfo(m_dbPath);
        QDir().mkpath(fileInfo.absolutePath());
    }

    QSqlDatabase db = QSqlDatabase::contains(m_connectionName)
        ? QSqlDatabase::database(m_connectionName)
        : QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);

    db.setDatabaseName(m_dbPath);
    if (!db.open()) {
        return false;
    }

    QSqlQuery query(db);
    query.exec(QStringLiteral("PRAGMA journal_mode = WAL;"));
    query.exec(QStringLiteral("PRAGMA busy_timeout = 3000;"));

    if (!createTablesIfMissing()) {
        return false;
    }

    m_creatorThreadId = QThread::currentThreadId();
    m_initialized = true;
    return true;
}

void QuotaStore::close()
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    if (QSqlDatabase::contains(m_connectionName)) {
        {
            QSqlDatabase db = QSqlDatabase::database(m_connectionName);
            if (db.isOpen()) {
                db.close();
            }
        }
        QSqlDatabase::removeDatabase(m_connectionName);
    }
    m_creatorThreadId = nullptr;
    m_initialized = false;
}

bool QuotaStore::isWalModeActive() const
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlQuery query(scoped.db);
    if (query.exec(QStringLiteral("PRAGMA journal_mode;")) && query.next()) {
        return query.value(0).toString().compare(QStringLiteral("wal"), Qt::CaseInsensitive) == 0;
    }
    return false;
}

QString QuotaStore::databasePath() const
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    return m_dbPath;
}

bool QuotaStore::createTablesIfMissing()
{
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery query(db);

    const QString createProfilesSql = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS profiles ("
        "  account_email TEXT PRIMARY KEY,"
        "  label TEXT NOT NULL,"
        "  ag_user_dir TEXT NOT NULL,"
        "  gemini_cli_home TEXT NOT NULL,"
        "  cli_daily_cap INTEGER NOT NULL DEFAULT 1500,"
        "  sort_order INTEGER NOT NULL DEFAULT 0,"
        "  sync_state TEXT NOT NULL DEFAULT 'no_data',"
        "  account_tier TEXT NOT NULL DEFAULT 'auto',"
        "  detected_tier TEXT NOT NULL DEFAULT '',"
        "  last_synced_epoch INTEGER NOT NULL DEFAULT 0,"
        "  sync_error TEXT NOT NULL DEFAULT '',"
        "  provider TEXT NOT NULL DEFAULT 'gemini',"
        "  display_email TEXT NOT NULL DEFAULT '',"
        "  provider_account_id TEXT NOT NULL DEFAULT '',"
        "  account_structure TEXT NOT NULL DEFAULT '',"
        "  workspace_name TEXT NOT NULL DEFAULT ''"
        ");"
    );

    if (!query.exec(createProfilesSql)) {
        return false;
    }

    QSqlQuery tableInfoQuery(db);
    if (!tableInfoQuery.exec(QStringLiteral("PRAGMA table_info(profiles);"))) {
        return false;
    }
    QSet<QString> profileColumns;
    while (tableInfoQuery.next()) {
        profileColumns.insert(tableInfoQuery.value(1).toString());
    }
    tableInfoQuery.finish();
    const struct { const char *name; const char *definition; } columns[] = {
        {"sort_order", "INTEGER NOT NULL DEFAULT 0"},
        {"sync_state", "TEXT NOT NULL DEFAULT 'no_data'"},
        {"account_tier", "TEXT NOT NULL DEFAULT 'auto'"},
        {"detected_tier", "TEXT NOT NULL DEFAULT ''"},
        {"last_synced_epoch", "INTEGER NOT NULL DEFAULT 0"},
        {"sync_error", "TEXT NOT NULL DEFAULT ''"},
        {"provider", "TEXT NOT NULL DEFAULT 'gemini'"},
        {"display_email", "TEXT NOT NULL DEFAULT ''"},
        {"provider_account_id", "TEXT NOT NULL DEFAULT ''"},
        {"account_structure", "TEXT NOT NULL DEFAULT ''"},
        {"workspace_name", "TEXT NOT NULL DEFAULT ''"},
    };
    for (const auto &column : columns) {
        const auto name = QString::fromLatin1(column.name);
        if (!profileColumns.contains(name) && !query.exec(QStringLiteral("ALTER TABLE profiles ADD COLUMN %1 %2;")
                .arg(name, QString::fromLatin1(column.definition)))) {
            return false;
        }
    }

    bool quotasTableExists = false;
    bool hasWindowTypeCol = false;
    QSqlQuery quotaInfoQuery(db);
    if (quotaInfoQuery.exec(QStringLiteral("PRAGMA table_info(antigravity_quotas);"))) {
        while (quotaInfoQuery.next()) {
            quotasTableExists = true;
            if (quotaInfoQuery.value(1).toString() == QStringLiteral("window_type")) {
                hasWindowTypeCol = true;
            }
        }
    }

    if (!quotasTableExists) {
        const QString createAntigravityQuotasSql = QStringLiteral(
            "CREATE TABLE IF NOT EXISTS antigravity_quotas ("
            "  account_email TEXT NOT NULL,"
            "  model_group TEXT NOT NULL,"
            "  window_type TEXT NOT NULL DEFAULT '5h',"
            "  pool_group TEXT NOT NULL DEFAULT 'gemini',"
            "  remaining_fraction REAL NOT NULL,"
            "  reset_time_iso TEXT NOT NULL,"
            "  polled_at_epoch INTEGER NOT NULL,"
            "  PRIMARY KEY (account_email, model_group, window_type)"
            ");"
        );
        if (!query.exec(createAntigravityQuotasSql)) {
            return false;
        }
    } else if (!hasWindowTypeCol) {
        if (!db.transaction()) {
            return false;
        }
        QSqlQuery migQuery(db);
        const bool ok1 = migQuery.exec(QStringLiteral(
            "CREATE TABLE antigravity_quotas_v2 ("
            "  account_email TEXT NOT NULL,"
            "  model_group TEXT NOT NULL,"
            "  window_type TEXT NOT NULL DEFAULT '5h',"
            "  pool_group TEXT NOT NULL DEFAULT 'gemini',"
            "  remaining_fraction REAL NOT NULL,"
            "  reset_time_iso TEXT NOT NULL,"
            "  polled_at_epoch INTEGER NOT NULL,"
            "  PRIMARY KEY (account_email, model_group, window_type)"
            ");"
        ));
        const bool ok2 = ok1 && migQuery.exec(QStringLiteral(
            "INSERT INTO antigravity_quotas_v2 "
            "(account_email, model_group, window_type, pool_group, remaining_fraction, reset_time_iso, polled_at_epoch) "
            "SELECT account_email, model_group, '5h', 'gemini', remaining_fraction, reset_time_iso, polled_at_epoch "
            "FROM antigravity_quotas;"
        ));
        const bool ok3 = ok2 && migQuery.exec(QStringLiteral("DROP TABLE antigravity_quotas;"));
        const bool ok4 = ok3 && migQuery.exec(QStringLiteral("ALTER TABLE antigravity_quotas_v2 RENAME TO antigravity_quotas;"));
        if (!ok4) {
            db.rollback();
            return false;
        }
        if (!db.commit()) {
            return false;
        }
    }

    const QString createGeminiCliUsageSql = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS gemini_cli_usage ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  account_email TEXT NOT NULL,"
        "  model TEXT NOT NULL,"
        "  prompt_tokens INTEGER DEFAULT 0,"
        "  output_tokens INTEGER DEFAULT 0,"
        "  hit_quota_wall INTEGER DEFAULT 0,"
        "  recorded_at_epoch INTEGER NOT NULL"
        ");"
    );

    if (!query.exec(createGeminiCliUsageSql)) {
        return false;
    }
    if (!query.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_gemini_usage_email_epoch "
                                   "ON gemini_cli_usage(account_email, recorded_at_epoch);"))) {
        return false;
    }

    const QString createSettingsSql = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS settings ("
        "  key TEXT PRIMARY KEY,"
        "  value TEXT NOT NULL"
        ");"
    );

    return query.exec(createSettingsSql);
}

namespace {
int64_t pacificMidnight(std::chrono::system_clock::time_point now, int daysFromToday)
{
    static const QTimeZone pacific("America/Los_Angeles");
    const QTimeZone zone = pacific.isValid() ? pacific : QTimeZone(-8 * 3600);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch());
    const auto date = QDateTime::fromMSecsSinceEpoch(elapsed.count(), zone).date().addDays(daysFromToday);
    return date.startOfDay(zone).toSecsSinceEpoch();
}
}

int64_t QuotaStore::next_midnight_pacific(std::chrono::system_clock::time_point nowPoint)
{
    return pacificMidnight(nowPoint, 1);
}

int64_t QuotaStore::last_midnight_pacific(std::chrono::system_clock::time_point nowPoint)
{
    return pacificMidnight(nowPoint, 0);
}

int QuotaStore::default_cli_cap_for_tier(const QString &tier)
{
    const QString norm = normalize_tier(tier);
    if (norm == QStringLiteral("free")) {
        return 1000;
    }
    if (norm == QStringLiteral("ultra")) {
        return 2000;
    }
    return 1500;
}

QString QuotaStore::normalize_tier(const QString &rawTier)
{
    const QString t = rawTier.trimmed().toLower();
    if (t.isEmpty()) {
        return QString();
    }
    if (t.contains(QStringLiteral("ultra"))) {
        return QStringLiteral("ultra");
    }
    if (t == QStringLiteral("max") ||
        t.contains(QStringLiteral("claude_max")) ||
        t.contains(QStringLiteral("max_5x")) ||
        t.contains(QStringLiteral("max_20x")) ||
        t.startsWith(QStringLiteral("max ")) ||
        t.endsWith(QStringLiteral(" max"))) {
        return QStringLiteral("max");
    }
    if (t.contains(QStringLiteral("enterprise"))) {
        return QStringLiteral("enterprise");
    }
    if (t.contains(QStringLiteral("business"))) {
        return QStringLiteral("business");
    }
    if (t.contains(QStringLiteral("team"))) {
        return QStringLiteral("team");
    }
    if (t == QStringLiteral("k12") || t.contains(QStringLiteral("k-12"))) {
        return QStringLiteral("k12");
    }
    if (t == QStringLiteral("edu") || t.contains(QStringLiteral("education"))) {
        return QStringLiteral("edu");
    }
    if (t == QStringLiteral("plus") || t.contains(QStringLiteral("chatgpt plus"))) {
        return QStringLiteral("plus");
    }
    if (t.contains(QStringLiteral("pro")) ||
        t.contains(QStringLiteral("plus")) ||
        t.contains(QStringLiteral("standard"))) {
        return QStringLiteral("pro");
    }
    if (t.contains(QStringLiteral("free")) ||
        t.contains(QStringLiteral("individual"))) {
        return QStringLiteral("free");
    }
    return QString();
}

QString QuotaStore::classify_pool(const QString &modelGroup)
{
    const QString m = modelGroup.trimmed().toLower();
    if (m.contains(QStringLiteral("claude")) ||
        m.contains(QStringLiteral("gpt")) ||
        m.contains(QStringLiteral("anthropic")) ||
        m.contains(QStringLiteral("openai")) ||
        m.contains(QStringLiteral("sonnet")) ||
        m.contains(QStringLiteral("opus")) ||
        m.contains(QStringLiteral("haiku")) ||
        m.contains(QStringLiteral("o1")) ||
        m.contains(QStringLiteral("o3")) ||
        m.contains(QStringLiteral("o4"))) {
        return QStringLiteral("claude_gpt");
    }
    if (!m.contains(QStringLiteral("gemini"))) {
        if (m == QStringLiteral("3p") ||
            m.startsWith(QStringLiteral("3p-")) ||
            m.startsWith(QStringLiteral("3p_")) ||
            m.contains(QStringLiteral("-3p")) ||
            m.contains(QStringLiteral("_3p")) ||
            m.contains(QStringLiteral(" 3p")) ||
            m.contains(QStringLiteral("third_party")) ||
            m.contains(QStringLiteral("third-party")) ||
            m.contains(QStringLiteral("third party")) ||
            m.contains(QStringLiteral("partner"))) {
            return QStringLiteral("claude_gpt");
        }
    }
    return QStringLiteral("gemini");
}

QString QuotaStore::normalize_window(const QString &rawWindow, const QString &resetTimeIso, int64_t nowEpoch)
{
    const QString w = rawWindow.trimmed().toLower();
    if (w.contains(QStringLiteral("week")) ||
        w.contains(QStringLiteral("7d")) ||
        w.contains(QStringLiteral("long")) ||
        w.contains(QStringLiteral("168h")) ||
        w.contains(QStringLiteral("168 hour")) ||
        w.contains(QStringLiteral("7 day")) ||
        w.contains(QStringLiteral("7-day")) ||
        w.contains(QStringLiteral("7_day")) ||
        w.contains(QStringLiteral("604800"))) {
        return QStringLiteral("weekly");
    }
    if (!w.isEmpty()) {
        QString numericPart = w;
        if (numericPart.endsWith(QLatin1Char('s'))) {
            numericPart.chop(1);
        }
        bool ok = false;
        const int64_t seconds = numericPart.toLongLong(&ok);
        if (ok && seconds > 0) {
            return (seconds > 86400) ? QStringLiteral("weekly") : QStringLiteral("5h");
        }
    }
    if (w.contains(QStringLiteral("5h")) ||
        w.contains(QStringLiteral("five")) ||
        w.contains(QStringLiteral("short")) ||
        w.contains(QStringLiteral("session")) ||
        w.contains(QStringLiteral("hour")) ||
        w.contains(QStringLiteral("daily"))) {
        return QStringLiteral("5h");
    }
    const QDateTime dt = QDateTime::fromString(resetTimeIso, Qt::ISODate);
    if (dt.isValid()) {
        const int64_t refEpoch = nowEpoch > 0 ? nowEpoch : QDateTime::currentDateTimeUtc().toSecsSinceEpoch();
        if ((dt.toUTC().toSecsSinceEpoch() - refEpoch) > 86400) {
            return QStringLiteral("weekly");
        }
    }
    return QStringLiteral("5h");
}

std::vector<ProfileSnapshot> QuotaStore::load_snapshots()
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ProfileSnapshot> snapshots;

    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return snapshots;
    }

    QSqlDatabase &db = scoped.db;
    QSqlQuery profileQuery(db);
    if (!profileQuery.exec(QStringLiteral(
        "SELECT account_email, label, ag_user_dir, gemini_cli_home, cli_daily_cap, sort_order, "
        "sync_state, account_tier, detected_tier, last_synced_epoch, sync_error, "
        "provider, display_email, provider_account_id, account_structure, workspace_name "
        "FROM profiles ORDER BY sort_order ASC, label ASC;"
    ))) {
        return snapshots;
    }

    const int64_t lastMidnightBoundary = last_midnight_pacific();
    const QDateTime nowUtc = QDateTime::currentDateTimeUtc();

    struct LoadedQuotaRow {
        QString modelGroup;
        QString windowType;
        QString effectivePool;
        double fraction{1.0};
        QString resetIso;
        int64_t polledEpoch{0};
    };
    while (profileQuery.next()) {
        ProfileSnapshot snapshot;
        snapshot.accountEmail = profileQuery.value(0).toString();
        snapshot.label = profileQuery.value(1).toString();
        snapshot.agUserDir = profileQuery.value(2).toString();
        snapshot.geminiCliHome = profileQuery.value(3).toString();
        snapshot.cliDailyCap = profileQuery.value(4).toInt();
        snapshot.sortOrder = profileQuery.value(5).toInt();
        snapshot.syncState = profileQuery.value(6).toString();
        if (snapshot.syncState.isEmpty()) {
            snapshot.syncState = QStringLiteral("no_data");
        }
        snapshot.accountTier = profileQuery.value(7).toString();
        if (snapshot.accountTier.isEmpty()) {
            snapshot.accountTier = QStringLiteral("auto");
        }
        snapshot.detectedTier = profileQuery.value(8).toString();
        snapshot.lastSyncedEpoch = profileQuery.value(9).toLongLong();
        snapshot.syncError = profileQuery.value(10).toString();
        snapshot.provider = profileQuery.value(11).toString().trimmed().toLower();
        if (snapshot.provider.isEmpty()) {
            snapshot.provider = QStringLiteral("gemini");
        }
        snapshot.displayEmail = profileQuery.value(12).toString();
        snapshot.providerAccountId = profileQuery.value(13).toString();
        snapshot.accountStructure = profileQuery.value(14).toString();
        snapshot.workspaceName = profileQuery.value(15).toString();

        double lowestFraction = 1.0;
        bool hasQuotas = false;
        int64_t maxPolledEpoch = 0;

        QSqlQuery quotaQuery(db);
        quotaQuery.prepare(QStringLiteral(
            "SELECT model_group, window_type, pool_group, remaining_fraction, reset_time_iso, polled_at_epoch "
            "FROM antigravity_quotas WHERE LOWER(account_email) = LOWER(:email);"
        ));
        quotaQuery.bindValue(QStringLiteral(":email"), snapshot.accountEmail);

        std::vector<LoadedQuotaRow> loadedRows;
        QMap<QString, int64_t> maxEpochBySlot;

        if (quotaQuery.exec()) {
            while (quotaQuery.next()) {
                LoadedQuotaRow row;
                row.modelGroup = quotaQuery.value(0).toString();
                const QString rawWindowType = quotaQuery.value(1).toString();
                const QString rawPoolGroup = quotaQuery.value(2).toString();
                row.fraction = quotaQuery.value(3).toDouble();
                row.resetIso = quotaQuery.value(4).toString();
                row.polledEpoch = quotaQuery.value(5).toLongLong();
                row.windowType = (rawWindowType == QStringLiteral("weekly"))
                    ? QStringLiteral("weekly")
                    : QStringLiteral("5h");
                if (rawPoolGroup == QStringLiteral("codex")) {
                    row.effectivePool = QStringLiteral("codex");
                } else if (rawPoolGroup == QStringLiteral("claude_code")) {
                    row.effectivePool = QStringLiteral("claude_code");
                } else if (rawPoolGroup == QStringLiteral("claude_gpt") ||
                           classify_pool(row.modelGroup) == QStringLiteral("claude_gpt")) {
                    row.effectivePool = QStringLiteral("claude_gpt");
                } else {
                    row.effectivePool = QStringLiteral("gemini");
                }

                const QString slotKey = row.effectivePool + QLatin1Char('|') + row.windowType;
                if (row.polledEpoch > maxEpochBySlot.value(slotKey, 0)) {
                    maxEpochBySlot.insert(slotKey, row.polledEpoch);
                }
                loadedRows.push_back(std::move(row));
            }
        }

        for (const auto &row : loadedRows) {
            const QString slotKey = row.effectivePool + QLatin1Char('|') + row.windowType;
            const int64_t slotMaxEpoch = maxEpochBySlot.value(slotKey, 0);
            if (slotMaxEpoch > 0 && row.polledEpoch > 0 && (slotMaxEpoch - row.polledEpoch) > 60) {
                continue;
            }

            hasQuotas = true;
            double fraction = row.fraction;
            const QDateTime resetDateTime = QDateTime::fromString(row.resetIso, Qt::ISODate);
            if (!snapshot.isCodex() && resetDateTime.isValid() && resetDateTime.toUTC() <= nowUtc) {
                fraction = 1.0;
            }

            if (fraction < lowestFraction) {
                lowestFraction = fraction;
            }
            if (row.polledEpoch > maxPolledEpoch) {
                maxPolledEpoch = row.polledEpoch;
            }

            QuotaWindowSnapshot *slot = nullptr;
            if (row.effectivePool == QStringLiteral("claude_gpt")) {
                slot = (row.windowType == QStringLiteral("weekly")) ? &snapshot.claudeWeekly : &snapshot.claudeFiveHour;
            } else {
                slot = (row.windowType == QStringLiteral("weekly")) ? &snapshot.geminiWeekly : &snapshot.geminiFiveHour;
            }

            if (!slot->hasData ||
                fraction < slot->remainingFraction ||
                (fraction == slot->remainingFraction && slot->resetTimeIso.isEmpty() && !row.resetIso.isEmpty())) {
                slot->hasData = true;
                slot->remainingFraction = fraction;
                slot->resetTimeIso = row.resetIso;
                slot->polledAtEpoch = row.polledEpoch;
            }
        }

        snapshot.lowestRemainingFraction = hasQuotas ? lowestFraction : 1.0;
        snapshot.agHasData = hasQuotas;
        if (snapshot.lastSyncedEpoch == 0 && maxPolledEpoch > 0) {
            snapshot.lastSyncedEpoch = maxPolledEpoch;
        }

        QSqlQuery usageQuery(db);
        usageQuery.prepare(QStringLiteral(
            "SELECT COUNT(*), COALESCE(MAX(hit_quota_wall), 0) FROM gemini_cli_usage "
            "WHERE LOWER(account_email) = LOWER(:email) AND recorded_at_epoch >= :since_epoch;"
        ));
        usageQuery.bindValue(QStringLiteral(":email"), snapshot.accountEmail);
        usageQuery.bindValue(QStringLiteral(":since_epoch"), static_cast<qlonglong>(lastMidnightBoundary));

        if (usageQuery.exec() && usageQuery.next()) {
            snapshot.todayCliRequests = usageQuery.value(0).toInt();
            snapshot.hitQuotaWallToday = usageQuery.value(1).toBool();
        }

        snapshots.push_back(std::move(snapshot));
    }

    return snapshots;
}

bool QuotaStore::replace_antigravity_quotas(const QString &accountEmail,
                                            const std::vector<AntigravityQuotaRecord> &quotas)
{
    if (accountEmail.trimmed().isEmpty() || quotas.empty()) {
        return false;
    }

    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlDatabase &db = scoped.db;
    if (!db.transaction()) {
        return false;
    }

    QString canonicalEmail = accountEmail;
    {
        QSqlQuery canonQuery(db);
        canonQuery.prepare(QStringLiteral("SELECT account_email FROM profiles WHERE LOWER(account_email) = LOWER(:email) LIMIT 1;"));
        canonQuery.bindValue(QStringLiteral(":email"), nonNull(accountEmail));
        if (canonQuery.exec() && canonQuery.next()) {
            canonicalEmail = canonQuery.value(0).toString();
        }
    }

    QSet<QString> clearedSlots;
    for (const auto &rec : quotas) {
        const QString normWindow = (rec.windowType == QStringLiteral("weekly"))
            ? QStringLiteral("weekly")
            : QStringLiteral("5h");
        QString normPool;
        if (rec.poolGroup == QStringLiteral("codex")) {
            normPool = QStringLiteral("codex");
        } else if (rec.poolGroup == QStringLiteral("claude_code")) {
            normPool = QStringLiteral("claude_code");
        } else if (rec.poolGroup == QStringLiteral("claude_gpt")) {
            normPool = QStringLiteral("claude_gpt");
        } else {
            normPool = classify_pool(rec.modelGroup);
        }

        // The Codex and Claude usage APIs return a complete snapshot, including single-window plans.
        // Gemini can report one slot at a time, so only replace the slots it supplied.
        const bool completePool = (normPool == QStringLiteral("codex") || normPool == QStringLiteral("claude_code"));
        const QString slotKey = completePool ? normPool : normPool + QLatin1Char('|') + normWindow;
        if (!clearedSlots.contains(slotKey)) {
            clearedSlots.insert(slotKey);
            QSqlQuery delQuery(db);
            QString sql = QStringLiteral("DELETE FROM antigravity_quotas "
                                         "WHERE LOWER(account_email) = LOWER(:email) AND pool_group = :pool");
            if (!completePool) {
                sql += QStringLiteral(" AND window_type = :window");
            }
            delQuery.prepare(sql);
            delQuery.bindValue(QStringLiteral(":email"), nonNull(canonicalEmail));
            delQuery.bindValue(QStringLiteral(":pool"), nonNull(normPool));
            if (!completePool) {
                delQuery.bindValue(QStringLiteral(":window"), nonNull(normWindow));
            }
            if (!delQuery.exec()) {
                db.rollback();
                return false;
            }
        }
    }

    for (const auto &rec : quotas) {
        const QString normWindow = (rec.windowType == QStringLiteral("weekly"))
            ? QStringLiteral("weekly")
            : QStringLiteral("5h");
        QString normPool;
        if (rec.poolGroup == QStringLiteral("codex")) {
            normPool = QStringLiteral("codex");
        } else if (rec.poolGroup == QStringLiteral("claude_code")) {
            normPool = QStringLiteral("claude_code");
        } else if (rec.poolGroup == QStringLiteral("claude_gpt")) {
            normPool = QStringLiteral("claude_gpt");
        } else {
            normPool = classify_pool(rec.modelGroup);
        }

        QSqlQuery insQuery(db);
        insQuery.prepare(QStringLiteral(
            "INSERT INTO antigravity_quotas "
            "(account_email, model_group, window_type, pool_group, remaining_fraction, reset_time_iso, polled_at_epoch) "
            "VALUES (:email, :group, :window, :pool, :fraction, :reset_iso, :polled_epoch) "
            "ON CONFLICT(account_email, model_group, window_type) DO UPDATE SET "
            "pool_group = excluded.pool_group, "
            "remaining_fraction = excluded.remaining_fraction, "
            "reset_time_iso = excluded.reset_time_iso, "
            "polled_at_epoch = excluded.polled_at_epoch;"
        ));
        insQuery.bindValue(QStringLiteral(":email"), nonNull(canonicalEmail));
        insQuery.bindValue(QStringLiteral(":group"), nonNull(rec.modelGroup));
        insQuery.bindValue(QStringLiteral(":window"), nonNull(normWindow));
        insQuery.bindValue(QStringLiteral(":pool"), nonNull(normPool));
        insQuery.bindValue(QStringLiteral(":fraction"), rec.remainingFraction);
        insQuery.bindValue(QStringLiteral(":reset_iso"), nonNull(rec.resetTimeIso));
        insQuery.bindValue(QStringLiteral(":polled_epoch"), static_cast<qlonglong>(rec.polledAtEpoch));
        if (!insQuery.exec()) {
            db.rollback();
            return false;
        }
    }

    return db.commit();
}

bool QuotaStore::clear_codex_quotas(const QString &accountKey)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }
    QSqlQuery query(scoped.db);
    query.prepare(QStringLiteral("DELETE FROM antigravity_quotas WHERE LOWER(account_email) = LOWER(:key) AND pool_group = 'codex';"));
    query.bindValue(QStringLiteral(":key"), accountKey);
    return query.exec();
}

bool QuotaStore::clear_claude_quotas(const QString &accountKey)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }
    QSqlQuery query(scoped.db);
    query.prepare(QStringLiteral("DELETE FROM antigravity_quotas WHERE LOWER(account_email) = LOWER(:key) AND pool_group = 'claude_code';"));
    query.bindValue(QStringLiteral(":key"), accountKey);
    return query.exec();
}

bool QuotaStore::upsert_antigravity_quota(const QString &accountEmail,
                                         const QString &modelGroup,
                                         const QString &windowType,
                                         const QString &poolGroup,
                                         double remainingFraction,
                                         const QString &resetTimeIso,
                                         int64_t polledAtEpoch)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    const QString normWindow = (windowType == QStringLiteral("weekly"))
        ? QStringLiteral("weekly")
        : QStringLiteral("5h");
    QString normPool;
    if (poolGroup == QStringLiteral("codex")) {
        normPool = QStringLiteral("codex");
    } else if (poolGroup == QStringLiteral("claude_code")) {
        normPool = QStringLiteral("claude_code");
    } else if (poolGroup == QStringLiteral("claude_gpt")) {
        normPool = QStringLiteral("claude_gpt");
    } else {
        normPool = classify_pool(modelGroup);
    }

    QString canonicalEmail = accountEmail;
    {
        QSqlQuery canonQuery(scoped.db);
        canonQuery.prepare(QStringLiteral("SELECT account_email FROM profiles WHERE LOWER(account_email) = LOWER(:email) LIMIT 1;"));
        canonQuery.bindValue(QStringLiteral(":email"), nonNull(accountEmail));
        if (canonQuery.exec() && canonQuery.next()) {
            canonicalEmail = canonQuery.value(0).toString();
        }
    }

    QSqlQuery query(scoped.db);
    query.prepare(QStringLiteral(
        "INSERT INTO antigravity_quotas "
        "(account_email, model_group, window_type, pool_group, remaining_fraction, reset_time_iso, polled_at_epoch) "
        "VALUES (:email, :group, :window, :pool, :fraction, :reset_iso, :polled_epoch) "
        "ON CONFLICT(account_email, model_group, window_type) DO UPDATE SET "
        "pool_group = excluded.pool_group, "
        "remaining_fraction = excluded.remaining_fraction, "
        "reset_time_iso = excluded.reset_time_iso, "
        "polled_at_epoch = excluded.polled_at_epoch;"
    ));

    query.bindValue(QStringLiteral(":email"), nonNull(canonicalEmail));
    query.bindValue(QStringLiteral(":group"), nonNull(modelGroup));
    query.bindValue(QStringLiteral(":window"), nonNull(normWindow));
    query.bindValue(QStringLiteral(":pool"), nonNull(normPool));
    query.bindValue(QStringLiteral(":fraction"), remainingFraction);
    query.bindValue(QStringLiteral(":reset_iso"), nonNull(resetTimeIso));
    query.bindValue(QStringLiteral(":polled_epoch"), static_cast<qlonglong>(polledAtEpoch));

    return query.exec();
}

bool QuotaStore::upsert_antigravity_quota(const QString &accountEmail,
                                         const QString &modelGroup,
                                         double remainingFraction,
                                         const QString &resetTimeIso,
                                         int64_t polledAtEpoch)
{
    const QString windowType = normalize_window(QString(), resetTimeIso, polledAtEpoch);
    const QString poolGroup = classify_pool(modelGroup);
    return upsert_antigravity_quota(accountEmail, modelGroup, windowType, poolGroup, remainingFraction, resetTimeIso, polledAtEpoch);
}

bool QuotaStore::record_cli_usage(const QString &accountEmail,
                                  const QString &model,
                                  int promptTokens,
                                  int outputTokens,
                                  bool hitQuotaWall,
                                  int64_t recordedAtEpoch)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlQuery query(scoped.db);
    query.prepare(QStringLiteral(
        "INSERT INTO gemini_cli_usage (account_email, model, prompt_tokens, output_tokens, hit_quota_wall, recorded_at_epoch) "
        "VALUES (:email, :model, :prompt_tokens, :output_tokens, :hit_wall, :epoch);"
    ));

    query.bindValue(QStringLiteral(":email"), nonNull(accountEmail));
    query.bindValue(QStringLiteral(":model"), nonNull(model));
    query.bindValue(QStringLiteral(":prompt_tokens"), promptTokens);
    query.bindValue(QStringLiteral(":output_tokens"), outputTokens);
    query.bindValue(QStringLiteral(":hit_wall"), hitQuotaWall ? 1 : 0);
    query.bindValue(QStringLiteral(":epoch"), static_cast<qlonglong>(recordedAtEpoch));

    return query.exec();
}

bool QuotaStore::add_profile(const ProfileConfig &profile)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlQuery query(scoped.db);
    query.prepare(QStringLiteral(
        "INSERT INTO profiles "
        "(account_email, label, ag_user_dir, gemini_cli_home, cli_daily_cap, sort_order, sync_state, "
        "account_tier, detected_tier, last_synced_epoch, sync_error, "
        "provider, display_email, provider_account_id, account_structure, workspace_name) "
        "SELECT :email, :label, :ag_dir, :cli_home, :cap, :sort_order, :sync_state, "
        ":account_tier, :detected_tier, :last_synced, :sync_error, "
        ":provider, :display_email, :provider_account_id, :account_structure, :workspace_name "
        "WHERE NOT EXISTS (SELECT 1 FROM profiles WHERE LOWER(account_email) = LOWER(:email));"
    ));

    const QString syncStateVal = !profile.syncState.isEmpty() ? profile.syncState : QStringLiteral("no_data");
    const QString tierVal = !profile.accountTier.isEmpty() ? profile.accountTier : QStringLiteral("auto");
    const QString providerVal = !profile.provider.trimmed().isEmpty() ? profile.provider.trimmed().toLower() : QStringLiteral("gemini");

    query.bindValue(QStringLiteral(":email"), nonNull(profile.accountEmail));
    query.bindValue(QStringLiteral(":label"), nonNull(profile.label));
    query.bindValue(QStringLiteral(":ag_dir"), nonNull(profile.agUserDir));
    query.bindValue(QStringLiteral(":cli_home"), nonNull(profile.geminiCliHome));
    query.bindValue(QStringLiteral(":cap"), profile.cliDailyCap);
    query.bindValue(QStringLiteral(":sort_order"), profile.sortOrder);
    query.bindValue(QStringLiteral(":sync_state"), nonNull(syncStateVal));
    query.bindValue(QStringLiteral(":account_tier"), nonNull(tierVal));
    query.bindValue(QStringLiteral(":detected_tier"), nonNull(profile.detectedTier));
    query.bindValue(QStringLiteral(":last_synced"), static_cast<qlonglong>(profile.lastSyncedEpoch));
    query.bindValue(QStringLiteral(":sync_error"), nonNull(profile.syncError));
    query.bindValue(QStringLiteral(":provider"), nonNull(providerVal));
    query.bindValue(QStringLiteral(":display_email"), nonNull(profile.displayEmail));
    query.bindValue(QStringLiteral(":provider_account_id"), nonNull(profile.providerAccountId));
    query.bindValue(QStringLiteral(":account_structure"), nonNull(profile.accountStructure));
    query.bindValue(QStringLiteral(":workspace_name"), nonNull(profile.workspaceName));

    return query.exec() && query.numRowsAffected() == 1;
}

bool QuotaStore::save_antigravity_signin(const QString &email, const QString &credentialKey, QString &previousKey)
{
    previousKey.clear();
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid() || email.isEmpty() || !credentialKey.startsWith(QStringLiteral("antigravity:")) ||
        !scoped.db.transaction()) {
        return false;
    }
    QSqlQuery query(scoped.db);
    query.prepare(QStringLiteral("SELECT provider_account_id FROM profiles "
                                 "WHERE LOWER(account_email) = LOWER(:email) AND (provider = '' OR LOWER(provider) = 'gemini')"));
    query.bindValue(QStringLiteral(":email"), email);
    if (!query.exec()) {
        scoped.db.rollback();
        return false;
    }
    const bool exists = query.next();
    if (exists) {
        previousKey = query.value(0).toString();
    }
    query.finish();
    if (exists) {
        query.prepare(QStringLiteral("UPDATE profiles SET provider_account_id = :key, provider = 'gemini' "
                                     "WHERE LOWER(account_email) = LOWER(:email) AND (provider = '' OR LOWER(provider) = 'gemini')"));
    } else {
        query.prepare(QStringLiteral("INSERT INTO profiles (account_email, label, display_email, ag_user_dir, "
                                     "gemini_cli_home, cli_daily_cap, sort_order, provider_account_id) "
                                     "VALUES (:email, :email, :email, '', '', 1500, "
                                     "(SELECT COALESCE(MAX(sort_order), 0) + 1 FROM profiles), :key)"));
    }
    query.bindValue(QStringLiteral(":email"), email);
    query.bindValue(QStringLiteral(":key"), credentialKey);
    if (!query.exec() || query.numRowsAffected() != 1 || !scoped.db.commit()) {
        scoped.db.rollback();
        return false;
    }
    return true;
}

bool QuotaStore::update_profile(const QString &originalEmail, const ProfileConfig &updated)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlDatabase &db = scoped.db;
    QString canonicalOriginal = originalEmail;
    {
        QSqlQuery findOrig(db);
        findOrig.prepare(QStringLiteral("SELECT account_email FROM profiles WHERE LOWER(account_email) = LOWER(:orig_email) LIMIT 1;"));
        findOrig.bindValue(QStringLiteral(":orig_email"), nonNull(originalEmail));
        if (findOrig.exec() && findOrig.next()) {
            canonicalOriginal = findOrig.value(0).toString();
        }
    }

    const bool renaming = canonicalOriginal != updated.accountEmail;
    if (renaming && !db.transaction()) {
        return false;
    }

    QSqlQuery profile(db);
    profile.prepare(QStringLiteral(
        "UPDATE profiles SET account_email = :new_email, label = :label, ag_user_dir = :ag_dir, "
        "gemini_cli_home = :cli_home, cli_daily_cap = :cap, sort_order = :sort_order, "
        "account_tier = :account_tier, display_email = :display_email "
        "WHERE account_email = :orig_email AND NOT EXISTS ("
        "SELECT 1 FROM profiles AS other WHERE LOWER(other.account_email) = LOWER(:new_email) "
        "AND other.account_email != :orig_email);"
    ));
    profile.bindValue(QStringLiteral(":new_email"), nonNull(updated.accountEmail));
    profile.bindValue(QStringLiteral(":label"), nonNull(updated.label));
    profile.bindValue(QStringLiteral(":ag_dir"), nonNull(updated.agUserDir));
    profile.bindValue(QStringLiteral(":cli_home"), nonNull(updated.geminiCliHome));
    profile.bindValue(QStringLiteral(":cap"), updated.cliDailyCap);
    profile.bindValue(QStringLiteral(":sort_order"), updated.sortOrder);
    profile.bindValue(QStringLiteral(":account_tier"), updated.accountTier.isEmpty() ? QStringLiteral("auto") : updated.accountTier);
    profile.bindValue(QStringLiteral(":display_email"), nonNull(updated.displayEmail));
    profile.bindValue(QStringLiteral(":orig_email"), nonNull(canonicalOriginal));
    const bool updatedProfile = profile.exec() && profile.numRowsAffected() == 1;
    profile.finish();
    if (!renaming) {
        return updatedProfile;
    }
    if (!updatedProfile) {
        db.rollback();
        return false;
    }

    for (const auto &sql : {
            QStringLiteral("UPDATE antigravity_quotas SET account_email = :new_email WHERE LOWER(account_email) = LOWER(:orig_email);"),
            QStringLiteral("UPDATE gemini_cli_usage SET account_email = :new_email WHERE LOWER(account_email) = LOWER(:orig_email);")}) {
        QSqlQuery update(db);
        update.prepare(sql);
        update.bindValue(QStringLiteral(":new_email"), updated.accountEmail);
        update.bindValue(QStringLiteral(":orig_email"), canonicalOriginal);
        if (!update.exec()) {
            db.rollback();
            return false;
        }
    }
    if (!db.commit()) {
        db.rollback();
        return false;
    }
    return true;
}

bool QuotaStore::update_profile(const QString &accountEmail,
                                const QString &label,
                                const QString &agUserDir,
                                const QString &geminiCliHome,
                                int cliDailyCap)
{
    const auto existing = get_profile(accountEmail);
    ProfileConfig cfg = existing.value_or(ProfileConfig{});
    const QString canonicalEmail = existing ? existing->accountEmail : accountEmail;
    cfg.accountEmail = canonicalEmail;
    cfg.label = label;
    cfg.agUserDir = agUserDir;
    cfg.geminiCliHome = geminiCliHome;
    cfg.cliDailyCap = cliDailyCap;
    return update_profile(canonicalEmail, cfg);
}

bool QuotaStore::delete_profile(const QString &accountEmail)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlDatabase &db = scoped.db;
    if (!db.transaction()) {
        return false;
    }

    QSqlQuery qAntigravity(db);
    qAntigravity.prepare(QStringLiteral("DELETE FROM antigravity_quotas WHERE LOWER(account_email) = LOWER(:email);"));
    qAntigravity.bindValue(QStringLiteral(":email"), nonNull(accountEmail));
    if (!qAntigravity.exec()) {
        db.rollback();
        return false;
    }

    QSqlQuery qCli(db);
    qCli.prepare(QStringLiteral("DELETE FROM gemini_cli_usage WHERE LOWER(account_email) = LOWER(:email);"));
    qCli.bindValue(QStringLiteral(":email"), nonNull(accountEmail));
    if (!qCli.exec()) {
        db.rollback();
        return false;
    }

    QSqlQuery qProfile(db);
    qProfile.prepare(QStringLiteral("DELETE FROM profiles WHERE LOWER(account_email) = LOWER(:email);"));
    qProfile.bindValue(QStringLiteral(":email"), nonNull(accountEmail));
    if (!qProfile.exec()) {
        db.rollback();
        return false;
    }

    return db.commit();
}

bool QuotaStore::set_profile_sync_state(const QString &accountEmail, const QString &syncState)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlQuery query(scoped.db);
    query.prepare(QStringLiteral("UPDATE profiles SET sync_state = :state WHERE LOWER(account_email) = LOWER(:email);"));
    query.bindValue(QStringLiteral(":state"), nonNull(syncState));
    query.bindValue(QStringLiteral(":email"), nonNull(accountEmail));
    return query.exec();
}

bool QuotaStore::set_profile_sync_status(const QString &accountEmail,
                                         const QString &syncState,
                                         int64_t lastSyncedEpoch,
                                         const QString &syncError)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlQuery query(scoped.db);
    query.prepare(QStringLiteral(
        "UPDATE profiles SET "
        "sync_state = :state, "
        "last_synced_epoch = CASE WHEN :epoch > 0 THEN :epoch ELSE last_synced_epoch END, "
        "sync_error = :error "
        "WHERE LOWER(account_email) = LOWER(:email);"
    ));
    query.bindValue(QStringLiteral(":state"), nonNull(syncState));
    query.bindValue(QStringLiteral(":epoch"), static_cast<qlonglong>(lastSyncedEpoch));
    query.bindValue(QStringLiteral(":error"), nonNull(syncError));
    query.bindValue(QStringLiteral(":email"), nonNull(accountEmail));
    return query.exec();
}

bool QuotaStore::set_profile_detected_tier(const QString &accountEmail, const QString &detectedTier)
{
    const QString normTier = normalize_tier(detectedTier);
    if (normTier.isEmpty()) {
        return false;
    }

    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlDatabase &db = scoped.db;
    QSqlQuery checkQuery(db);
    checkQuery.prepare(QStringLiteral("SELECT account_email, account_tier, cli_daily_cap FROM profiles WHERE LOWER(account_email) = LOWER(:email);"));
    checkQuery.bindValue(QStringLiteral(":email"), nonNull(accountEmail));
    if (!checkQuery.exec() || !checkQuery.next()) {
        return false;
    }

    const QString canonicalEmail = checkQuery.value(0).toString();
    const QString accountTier = checkQuery.value(1).toString().trimmed().toLower();
    const int currentCap = checkQuery.value(2).toInt();
    const bool isAutoTier = accountTier.isEmpty() || accountTier == QStringLiteral("auto");
    const bool isDefaultCap = (currentCap == 1000 || currentCap == 1500 || currentCap == 2000);

    QSqlQuery updateQuery(db);
    if (isAutoTier && isDefaultCap) {
        updateQuery.prepare(QStringLiteral(
            "UPDATE profiles SET detected_tier = :tier, cli_daily_cap = :cap WHERE account_email = :email;"
        ));
        updateQuery.bindValue(QStringLiteral(":cap"), default_cli_cap_for_tier(normTier));
    } else {
        updateQuery.prepare(QStringLiteral(
            "UPDATE profiles SET detected_tier = :tier WHERE account_email = :email;"
        ));
    }
    updateQuery.bindValue(QStringLiteral(":tier"), nonNull(normTier));
    updateQuery.bindValue(QStringLiteral(":email"), nonNull(canonicalEmail));
    return updateQuery.exec();
}

bool QuotaStore::upsert_codex_profile(const QString &accountKey,
                                      const QString &label,
                                      const QString &displayEmail,
                                      const QString &providerAccountId,
                                      const QString &accountStructure,
                                      const QString &workspaceName,
                                      const QString &codexProfileDir,
                                      const QString &detectedTier,
                                      bool *outNewlyInserted)
{
    if (outNewlyInserted) {
        *outNewlyInserted = false;
    }
    if (accountKey.trimmed().isEmpty()) {
        return false;
    }

    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlDatabase &db = scoped.db;
    const QString normTier = normalize_tier(detectedTier);
    const QString nativeDir = codexProfileDir.trimmed().isEmpty()
        ? QString()
        : QDir::toNativeSeparators(codexProfileDir.trimmed());

    QSqlQuery existingQuery(db);
    existingQuery.prepare(QStringLiteral(
        "SELECT account_email, label, ag_user_dir, workspace_name FROM profiles "
        "WHERE LOWER(account_email) = LOWER(:key) AND provider = 'codex' "
        "LIMIT 1;"
    ));
    existingQuery.bindValue(QStringLiteral(":key"), accountKey.trimmed());

    if (existingQuery.exec() && existingQuery.next()) {
        const QString existingKey = existingQuery.value(0).toString();
        const QString existingLabel = existingQuery.value(1).toString().trimmed();
        const QString existingDir = existingQuery.value(2).toString().trimmed();
        const QString existingWorkspace = existingQuery.value(3).toString().trimmed();
        const bool upgradeGenericWorkspaceLabel =
            (accountStructure.trimmed().compare(QStringLiteral("workspace"), Qt::CaseInsensitive) == 0) &&
            !workspaceName.trimmed().isEmpty() &&
            (existingLabel.compare(QStringLiteral("Personal"), Qt::CaseInsensitive) == 0 ||
             existingWorkspace.isEmpty());
        const QString nextLabel = (existingLabel.isEmpty() || upgradeGenericWorkspaceLabel)
            ? label.trimmed()
            : existingLabel;
        const QString nextDir = existingDir.isEmpty() ? nativeDir : existingDir;

        QSqlQuery upd(db);
        upd.prepare(QStringLiteral(
            "UPDATE profiles SET "
            "label = CASE WHEN :label != '' THEN :label2 ELSE label END, "
            "ag_user_dir = CASE WHEN :ag_dir != '' THEN :ag_dir2 ELSE ag_user_dir END, "
            "provider = 'codex', "
            "display_email = CASE WHEN :display_email != '' THEN :display_email2 ELSE display_email END, "
            "provider_account_id = CASE WHEN :aid != '' THEN :aid2 ELSE provider_account_id END, "
            "account_structure = CASE WHEN :structure != '' THEN :structure2 ELSE account_structure END, "
            "workspace_name = CASE WHEN :ws_name != '' THEN :ws_name2 ELSE workspace_name END, "
            "detected_tier = CASE WHEN :tier != '' THEN :tier2 ELSE detected_tier END "
            "WHERE account_email = :key;"
        ));
        upd.bindValue(QStringLiteral(":label"), nonNull(nextLabel));
        upd.bindValue(QStringLiteral(":label2"), nonNull(nextLabel));
        upd.bindValue(QStringLiteral(":ag_dir"), nonNull(nextDir));
        upd.bindValue(QStringLiteral(":ag_dir2"), nonNull(nextDir));
        upd.bindValue(QStringLiteral(":display_email"), nonNull(displayEmail.trimmed()));
        upd.bindValue(QStringLiteral(":display_email2"), nonNull(displayEmail.trimmed()));
        upd.bindValue(QStringLiteral(":aid"), nonNull(providerAccountId.trimmed()));
        upd.bindValue(QStringLiteral(":aid2"), nonNull(providerAccountId.trimmed()));
        upd.bindValue(QStringLiteral(":structure"), nonNull(accountStructure.trimmed().toLower()));
        upd.bindValue(QStringLiteral(":structure2"), nonNull(accountStructure.trimmed().toLower()));
        upd.bindValue(QStringLiteral(":ws_name"), nonNull(workspaceName.trimmed()));
        upd.bindValue(QStringLiteral(":ws_name2"), nonNull(workspaceName.trimmed()));
        upd.bindValue(QStringLiteral(":tier"), nonNull(normTier));
        upd.bindValue(QStringLiteral(":tier2"), nonNull(normTier));
        upd.bindValue(QStringLiteral(":key"), existingKey);
        return upd.exec();
    }

    int nextSortOrder = 0;
    QSqlQuery orderQuery(db);
    if (orderQuery.exec(QStringLiteral("SELECT COALESCE(MAX(sort_order), -1) + 1 FROM profiles;")) && orderQuery.next()) {
        nextSortOrder = orderQuery.value(0).toInt();
    }

    QSqlQuery ins(db);
    ins.prepare(QStringLiteral(
        "INSERT INTO profiles "
        "(account_email, label, ag_user_dir, gemini_cli_home, cli_daily_cap, sort_order, sync_state, "
        "account_tier, detected_tier, provider, display_email, provider_account_id, account_structure, workspace_name) "
        "VALUES (:key, :label, :ag_dir, '', 1500, :sort, 'no_data', "
        "'auto', :tier, 'codex', :display_email, :aid, :structure, :ws_name);"
    ));
    ins.bindValue(QStringLiteral(":key"), accountKey.trimmed());
    ins.bindValue(QStringLiteral(":label"), nonNull(label.trimmed().isEmpty() ? displayEmail.trimmed() : label.trimmed()));
    ins.bindValue(QStringLiteral(":ag_dir"), nonNull(nativeDir));
    ins.bindValue(QStringLiteral(":sort"), nextSortOrder);
    ins.bindValue(QStringLiteral(":tier"), nonNull(normTier));
    ins.bindValue(QStringLiteral(":display_email"), nonNull(displayEmail.trimmed()));
    ins.bindValue(QStringLiteral(":aid"), nonNull(providerAccountId.trimmed()));
    ins.bindValue(QStringLiteral(":structure"), nonNull(accountStructure.trimmed().toLower()));
    ins.bindValue(QStringLiteral(":ws_name"), nonNull(workspaceName.trimmed()));
    if (ins.exec()) {
        if (outNewlyInserted) {
            *outNewlyInserted = true;
        }
        return true;
    }
    return false;
}

bool QuotaStore::is_codex_account_dismissed(const QString &accountKey, const QString &providerAccountId) const
{
    QString raw;
    if (!get_setting(QStringLiteral("dismissed_codex_accounts"), raw) || raw.trimmed().isEmpty()) {
        return false;
    }

    const QString keyLower = accountKey.trimmed().toLower();
    const QString aidLower = keyLower.count(QLatin1Char(':')) > 1 ? QString() : providerAccountId.trimmed().toLower();
    QString derivedAid = aidLower;
    if (derivedAid.isEmpty() && keyLower.count(QLatin1Char(':')) == 1 && keyLower.startsWith(QStringLiteral("codex:"))) {
        derivedAid = keyLower.mid(6);
    }
    const QString derivedKey = derivedAid.isEmpty() ? keyLower : QStringLiteral("codex:%1").arg(derivedAid);

    const QStringList tokens = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &tokRaw : tokens) {
        const QString tok = tokRaw.trimmed().toLower();
        if (tok.isEmpty()) {
            continue;
        }
        if ((!keyLower.isEmpty() && tok == keyLower) ||
            (!derivedKey.isEmpty() && tok == derivedKey) ||
            (!derivedAid.isEmpty() && tok == derivedAid)) {
            return true;
        }
    }
    return false;
}

bool QuotaStore::dismiss_codex_account(const QString &accountKey, const QString &providerAccountId)
{
    QString raw;
    get_setting(QStringLiteral("dismissed_codex_accounts"), raw);

    QSet<QString> tokens;
    for (const QString &tokRaw : raw.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QString tok = tokRaw.trimmed().toLower();
        if (!tok.isEmpty()) {
            tokens.insert(tok);
        }
    }

    const QString keyLower = accountKey.trimmed().toLower();
    QString aidLower = keyLower.count(QLatin1Char(':')) > 1 ? QString() : providerAccountId.trimmed().toLower();
    if (aidLower.isEmpty() && keyLower.count(QLatin1Char(':')) == 1 && keyLower.startsWith(QStringLiteral("codex:"))) {
        aidLower = keyLower.mid(6);
    }
    if (!keyLower.isEmpty()) {
        tokens.insert(keyLower);
    }
    if (!aidLower.isEmpty()) {
        tokens.insert(aidLower);
        tokens.insert(QStringLiteral("codex:%1").arg(aidLower));
    }

    QStringList sorted = tokens.values();
    std::sort(sorted.begin(), sorted.end());
    return set_setting(QStringLiteral("dismissed_codex_accounts"), sorted.join(QLatin1Char(',')));
}

bool QuotaStore::undismiss_codex_account(const QString &accountKey, const QString &providerAccountId)
{
    QString raw;
    if (!get_setting(QStringLiteral("dismissed_codex_accounts"), raw) || raw.trimmed().isEmpty()) {
        return true;
    }

    const QString keyLower = accountKey.trimmed().toLower();
    QString aidLower = keyLower.count(QLatin1Char(':')) > 1 ? QString() : providerAccountId.trimmed().toLower();
    if (aidLower.isEmpty() && keyLower.count(QLatin1Char(':')) == 1 && keyLower.startsWith(QStringLiteral("codex:"))) {
        aidLower = keyLower.mid(6);
    }
    const QString derivedKey = aidLower.isEmpty() ? keyLower : QStringLiteral("codex:%1").arg(aidLower);

    QStringList kept;
    for (const QString &tokRaw : raw.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QString tok = tokRaw.trimmed().toLower();
        if (tok.isEmpty()) {
            continue;
        }
        if ((!keyLower.isEmpty() && tok == keyLower) ||
            (!derivedKey.isEmpty() && tok == derivedKey) ||
            (!aidLower.isEmpty() && tok == aidLower)) {
            continue;
        }
        if (!kept.contains(tok)) {
            kept.append(tok);
        }
    }
    return set_setting(QStringLiteral("dismissed_codex_accounts"), kept.join(QLatin1Char(',')));
}

bool QuotaStore::clear_dismissed_codex_accounts()
{
    return set_setting(QStringLiteral("dismissed_codex_accounts"), QString());
}

bool QuotaStore::upsert_claude_profile(const QString &accountKey,
                                       const QString &label,
                                       const QString &displayEmail,
                                       const QString &providerAccountId,
                                       const QString &claudeConfigDir,
                                       const QString &detectedTier,
                                       bool *outNewlyInserted)
{
    if (outNewlyInserted) {
        *outNewlyInserted = false;
    }
    if (accountKey.trimmed().isEmpty()) {
        return false;
    }

    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlDatabase &db = scoped.db;
    const QString normTier = normalize_tier(detectedTier);
    const QString nativeDir = claudeConfigDir.trimmed().isEmpty()
        ? QString()
        : QDir::toNativeSeparators(claudeConfigDir.trimmed());

    QSqlQuery existingQuery(db);
    existingQuery.prepare(QStringLiteral(
        "SELECT account_email, label, ag_user_dir FROM profiles "
        "WHERE LOWER(account_email) = LOWER(:key) AND provider = 'claude' "
        "LIMIT 1;"
    ));
    existingQuery.bindValue(QStringLiteral(":key"), accountKey.trimmed());

    if (existingQuery.exec() && existingQuery.next()) {
        const QString existingKey = existingQuery.value(0).toString();
        const QString existingLabel = existingQuery.value(1).toString().trimmed();
        const QString existingDir = existingQuery.value(2).toString().trimmed();
        const QString nextLabel = !label.trimmed().isEmpty() ? label.trimmed() : existingLabel;
        const QString nextDir = !nativeDir.isEmpty() ? nativeDir : existingDir;

        QSqlQuery upd(db);
        upd.prepare(QStringLiteral(
            "UPDATE profiles SET "
            "label = CASE WHEN :label != '' THEN :label2 ELSE label END, "
            "ag_user_dir = CASE WHEN :ag_dir != '' THEN :ag_dir2 ELSE ag_user_dir END, "
            "provider = 'claude', "
            "display_email = CASE WHEN :display_email != '' THEN :display_email2 ELSE display_email END, "
            "provider_account_id = CASE WHEN :aid != '' THEN :aid2 ELSE provider_account_id END, "
            "detected_tier = CASE WHEN :tier != '' THEN :tier2 ELSE detected_tier END "
            "WHERE account_email = :key;"
        ));
        upd.bindValue(QStringLiteral(":label"), nonNull(nextLabel));
        upd.bindValue(QStringLiteral(":label2"), nonNull(nextLabel));
        upd.bindValue(QStringLiteral(":ag_dir"), nonNull(nextDir));
        upd.bindValue(QStringLiteral(":ag_dir2"), nonNull(nextDir));
        upd.bindValue(QStringLiteral(":display_email"), nonNull(displayEmail.trimmed()));
        upd.bindValue(QStringLiteral(":display_email2"), nonNull(displayEmail.trimmed()));
        upd.bindValue(QStringLiteral(":aid"), nonNull(providerAccountId.trimmed()));
        upd.bindValue(QStringLiteral(":aid2"), nonNull(providerAccountId.trimmed()));
        upd.bindValue(QStringLiteral(":tier"), nonNull(normTier));
        upd.bindValue(QStringLiteral(":tier2"), nonNull(normTier));
        upd.bindValue(QStringLiteral(":key"), existingKey);
        return upd.exec();
    }

    int nextSortOrder = 0;
    QSqlQuery orderQuery(db);
    if (orderQuery.exec(QStringLiteral("SELECT COALESCE(MAX(sort_order), -1) + 1 FROM profiles;")) && orderQuery.next()) {
        nextSortOrder = orderQuery.value(0).toInt();
    }

    QSqlQuery ins(db);
    ins.prepare(QStringLiteral(
        "INSERT INTO profiles "
        "(account_email, label, ag_user_dir, gemini_cli_home, cli_daily_cap, sort_order, sync_state, "
        "account_tier, detected_tier, provider, display_email, provider_account_id) "
        "VALUES (:key, :label, :ag_dir, '', 1500, :sort, 'no_data', "
        "'auto', :tier, 'claude', :display_email, :aid);"
    ));
    const QString effectiveLabel = !label.trimmed().isEmpty()
        ? label.trimmed()
        : (!displayEmail.trimmed().isEmpty() ? displayEmail.trimmed() : QStringLiteral("Claude Code"));
    ins.bindValue(QStringLiteral(":key"), accountKey.trimmed());
    ins.bindValue(QStringLiteral(":label"), nonNull(effectiveLabel));
    ins.bindValue(QStringLiteral(":ag_dir"), nonNull(nativeDir));
    ins.bindValue(QStringLiteral(":sort"), nextSortOrder);
    ins.bindValue(QStringLiteral(":tier"), nonNull(normTier));
    ins.bindValue(QStringLiteral(":display_email"), nonNull(displayEmail.trimmed()));
    ins.bindValue(QStringLiteral(":aid"), nonNull(providerAccountId.trimmed()));
    if (ins.exec()) {
        if (outNewlyInserted) {
            *outNewlyInserted = true;
        }
        return true;
    }
    return false;
}

bool QuotaStore::is_claude_account_dismissed(const QString &configDir) const
{
    const QString norm = QDir::cleanPath(QDir::fromNativeSeparators(configDir.trimmed())).toLower();
    if (norm.isEmpty()) {
        return false;
    }
    QString raw;
    if (!get_setting(QStringLiteral("dismissed_claude_accounts"), raw) || raw.trimmed().isEmpty()) {
        return false;
    }
    const QStringList entries = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &entry : entries) {
        if (QDir::cleanPath(QDir::fromNativeSeparators(entry.trimmed())).toLower() == norm) {
            return true;
        }
    }
    return false;
}

bool QuotaStore::dismiss_claude_account(const QString &configDir)
{
    const QString norm = QDir::cleanPath(QDir::fromNativeSeparators(configDir.trimmed())).toLower();
    if (norm.isEmpty()) {
        return true;
    }
    QString raw;
    get_setting(QStringLiteral("dismissed_claude_accounts"), raw);
    QSet<QString> entries;
    for (const QString &entry : raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(entry.trimmed())).toLower();
        if (!cleaned.isEmpty()) {
            entries.insert(cleaned);
        }
    }
    entries.insert(norm);
    QStringList sorted = entries.values();
    std::sort(sorted.begin(), sorted.end());
    return set_setting(QStringLiteral("dismissed_claude_accounts"), sorted.join(QLatin1Char('\n')));
}

bool QuotaStore::undismiss_claude_account(const QString &configDir)
{
    const QString norm = QDir::cleanPath(QDir::fromNativeSeparators(configDir.trimmed())).toLower();
    if (norm.isEmpty()) {
        return true;
    }
    QString raw;
    if (!get_setting(QStringLiteral("dismissed_claude_accounts"), raw) || raw.trimmed().isEmpty()) {
        return true;
    }
    QStringList kept;
    for (const QString &entry : raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(entry.trimmed())).toLower();
        if (!cleaned.isEmpty() && cleaned != norm && !kept.contains(cleaned)) {
            kept.append(cleaned);
        }
    }
    return set_setting(QStringLiteral("dismissed_claude_accounts"), kept.join(QLatin1Char('\n')));
}

int QuotaStore::auto_discover_profiles(const QString &newlySeenEmail, const QString &agUserDir)
{
    int addedCount = 0;
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return 0;
    }

    QSqlDatabase &db = scoped.db;
    int maxSortOrder = 0;
    QSqlQuery orderQuery(db);
    if (orderQuery.exec(QStringLiteral("SELECT MAX(sort_order) FROM profiles;")) && orderQuery.next()) {
        maxSortOrder = orderQuery.value(0).toInt();
    }

    auto profileExists = [&](const QString &email) -> bool {
        QSqlQuery chk(db);
        chk.prepare(QStringLiteral("SELECT 1 FROM profiles WHERE LOWER(account_email) = LOWER(:email);"));
        chk.bindValue(QStringLiteral(":email"), email);
        return chk.exec() && chk.next();
    };

    auto findByAgDir = [&](const QString &dir) -> QString {
        if (dir.isEmpty()) {
            return QString();
        }
        const QString cleanTarget = QDir::cleanPath(QDir::fromNativeSeparators(dir));
        QSqlQuery q(db);
        if (q.exec(QStringLiteral("SELECT account_email, ag_user_dir FROM profiles WHERE ag_user_dir != '';"))) {
            while (q.next()) {
                const QString existingDir = QDir::cleanPath(QDir::fromNativeSeparators(q.value(1).toString()));
                if (existingDir.compare(cleanTarget, Qt::CaseInsensitive) == 0) {
                    return q.value(0).toString();
                }
            }
        }
        return QString();
    };

    auto findByCliHome = [&](const QString &dir) -> QString {
        if (dir.isEmpty()) {
            return QString();
        }
        const QString cleanTarget = QDir::cleanPath(QDir::fromNativeSeparators(dir));
        QSqlQuery q(db);
        if (q.exec(QStringLiteral("SELECT account_email, gemini_cli_home FROM profiles WHERE gemini_cli_home != '';"))) {
            while (q.next()) {
                const QString existingDir = QDir::cleanPath(QDir::fromNativeSeparators(q.value(1).toString()));
                if (existingDir.compare(cleanTarget, Qt::CaseInsensitive) == 0) {
                    return q.value(0).toString();
                }
            }
        }
        return QString();
    };

    const QString nativeAgDir = agUserDir.isEmpty() ? QStringLiteral("") : QDir::toNativeSeparators(agUserDir);

    if (!newlySeenEmail.isEmpty()) {
        QSqlQuery matchQuery(db);
        matchQuery.prepare(QStringLiteral("SELECT account_email, ag_user_dir FROM profiles WHERE LOWER(account_email) = LOWER(:email);"));
        matchQuery.bindValue(QStringLiteral(":email"), newlySeenEmail);
        if (matchQuery.exec() && matchQuery.next()) {
            const QString existingEmail = matchQuery.value(0).toString();
            const QString existingAgDir = matchQuery.value(1).toString();
            if (existingAgDir.isEmpty() && !nativeAgDir.isEmpty()) {
                QSqlQuery upd(db);
                upd.prepare(QStringLiteral("UPDATE profiles SET ag_user_dir = :ag_dir WHERE account_email = :email;"));
                upd.bindValue(QStringLiteral(":ag_dir"), nativeAgDir);
                upd.bindValue(QStringLiteral(":email"), existingEmail);
                upd.exec();
            }
            return 0;
        }

        const QString placeholderEmail = findByAgDir(nativeAgDir);
        if (!placeholderEmail.isEmpty() && placeholderEmail.endsWith(QStringLiteral("@local"), Qt::CaseInsensitive)) {
            if (db.transaction()) {
                QSqlQuery q1(db);
                q1.prepare(QStringLiteral("UPDATE antigravity_quotas SET account_email = :new_email WHERE account_email = :old_email;"));
                q1.bindValue(QStringLiteral(":new_email"), newlySeenEmail);
                q1.bindValue(QStringLiteral(":old_email"), placeholderEmail);

                QSqlQuery q2(db);
                q2.prepare(QStringLiteral("UPDATE gemini_cli_usage SET account_email = :new_email WHERE account_email = :old_email;"));
                q2.bindValue(QStringLiteral(":new_email"), newlySeenEmail);
                q2.bindValue(QStringLiteral(":old_email"), placeholderEmail);

                QSqlQuery q3(db);
                q3.prepare(QStringLiteral("UPDATE profiles SET account_email = :new_email WHERE account_email = :old_email;"));
                q3.bindValue(QStringLiteral(":new_email"), newlySeenEmail);
                q3.bindValue(QStringLiteral(":old_email"), placeholderEmail);

                if (q1.exec() && q2.exec() && q3.exec() && db.commit()) {
                    return 1;
                }
                db.rollback();
            }
        }

        maxSortOrder++;
        QSqlQuery ins(db);
        ins.prepare(QStringLiteral(
            "INSERT INTO profiles (account_email, label, ag_user_dir, gemini_cli_home, cli_daily_cap, sort_order, sync_state, account_tier) "
            "VALUES (:email, :label, :ag_dir, :cli_home, 1500, :sort, 'no_data', 'auto');"
        ));
        ins.bindValue(QStringLiteral(":email"), newlySeenEmail);
        QString label = newlySeenEmail.section(QLatin1Char('@'), 0, 0);
        if (label.isEmpty()) {
            label = QStringLiteral("Account %1").arg(maxSortOrder);
        }
        ins.bindValue(QStringLiteral(":label"), label);
        ins.bindValue(QStringLiteral(":ag_dir"), nativeAgDir);
        ins.bindValue(QStringLiteral(":cli_home"), QStringLiteral(""));
        ins.bindValue(QStringLiteral(":sort"), maxSortOrder);
        if (ins.exec()) {
            addedCount++;
        }
        return addedCount;
    }

    const QString homeDir = QDir::homePath();

    if (newlySeenEmail.isEmpty()) {
        struct PrimaryCandidate {
            QString label;
            QString emailPrefix;
            QString dirPath;
        };
        std::vector<PrimaryCandidate> primaryCandidates;
        auto hasVsCodeAntigravityExt = [&]() -> bool {
            const QStringList extRoots = {
                homeDir + QStringLiteral("/.vscode/extensions"),
                homeDir + QStringLiteral("/.vscode-insiders/extensions")
            };
            for (const QString &extRoot : extRoots) {
                const QDir dir(extRoot);
                if (!dir.exists()) {
                    continue;
                }
                const QStringList entries = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
                for (const QString &entry : entries) {
                    if (entry.startsWith(QStringLiteral("google.google-antigravity"), Qt::CaseInsensitive)) {
                        return true;
                    }
                }
            }
            return false;
        };

#ifdef Q_OS_WIN
        const QString idePath = homeDir + QStringLiteral("/AppData/Roaming/Antigravity IDE");
        if (QDir(idePath + QStringLiteral("/User/globalStorage")).exists()) {
            primaryCandidates.push_back({QStringLiteral("Antigravity IDE"), QStringLiteral("antigravity-ide"), QDir::toNativeSeparators(idePath)});
        }
        const QString agAppPath = homeDir + QStringLiteral("/AppData/Roaming/Antigravity");
        if (QDir(agAppPath + QStringLiteral("/User/globalStorage")).exists()) {
            primaryCandidates.push_back({QStringLiteral("Antigravity"), QStringLiteral("antigravity"), QDir::toNativeSeparators(agAppPath)});
        }
        if (hasVsCodeAntigravityExt()) {
            const QString vsCodePath = homeDir + QStringLiteral("/AppData/Roaming/Code");
            if (QFile::exists(vsCodePath + QStringLiteral("/User/globalStorage/state.vscdb"))) {
                primaryCandidates.push_back({QStringLiteral("VS Code"), QStringLiteral("vscode"), QDir::toNativeSeparators(vsCodePath)});
            } else {
                const QString vsInsidersPath = homeDir + QStringLiteral("/AppData/Roaming/Code - Insiders");
                if (QFile::exists(vsInsidersPath + QStringLiteral("/User/globalStorage/state.vscdb"))) {
                    primaryCandidates.push_back({QStringLiteral("VS Code"), QStringLiteral("vscode"), QDir::toNativeSeparators(vsInsidersPath)});
                }
            }
        }
#else
        const QString idePath = homeDir + QStringLiteral("/.config/Antigravity IDE");
        if (QDir(idePath + QStringLiteral("/User/globalStorage")).exists()) {
            primaryCandidates.push_back({QStringLiteral("Antigravity IDE"), QStringLiteral("antigravity-ide"), QDir::toNativeSeparators(idePath)});
        }
        const QString agAppPath = homeDir + QStringLiteral("/.config/Antigravity");
        if (QDir(agAppPath + QStringLiteral("/User/globalStorage")).exists()) {
            primaryCandidates.push_back({QStringLiteral("Antigravity"), QStringLiteral("antigravity"), QDir::toNativeSeparators(agAppPath)});
        }
        if (hasVsCodeAntigravityExt()) {
            const QString vsCodePath = homeDir + QStringLiteral("/.config/Code");
            if (QFile::exists(vsCodePath + QStringLiteral("/User/globalStorage/state.vscdb"))) {
                primaryCandidates.push_back({QStringLiteral("VS Code"), QStringLiteral("vscode"), QDir::toNativeSeparators(vsCodePath)});
            } else {
                const QString vsInsidersPath = homeDir + QStringLiteral("/.config/Code - Insiders");
                if (QFile::exists(vsInsidersPath + QStringLiteral("/User/globalStorage/state.vscdb"))) {
                    primaryCandidates.push_back({QStringLiteral("VS Code"), QStringLiteral("vscode"), QDir::toNativeSeparators(vsInsidersPath)});
                }
            }
        }
#endif
        for (const auto &cand : primaryCandidates) {
            if (!findByAgDir(cand.dirPath).isEmpty()) {
                continue;
            }

            QSqlQuery unconfiguredQuery(db);
            if (unconfiguredQuery.exec(QStringLiteral(
                    "SELECT account_email FROM profiles WHERE (provider = '' OR provider = 'gemini') AND (ag_user_dir = '' OR ag_user_dir = 'profile_1') ORDER BY sort_order ASC LIMIT 1;")) &&
                unconfiguredQuery.next()) {
                const QString targetEmail = unconfiguredQuery.value(0).toString();
                QSqlQuery upd(db);
                upd.prepare(QStringLiteral("UPDATE profiles SET ag_user_dir = :ag_dir WHERE account_email = :email;"));
                upd.bindValue(QStringLiteral(":ag_dir"), nonNull(cand.dirPath));
                upd.bindValue(QStringLiteral(":email"), nonNull(targetEmail));
                if (upd.exec()) {
                    addedCount++;
                }
                continue;
            }

            QString email = QStringLiteral("%1@local").arg(cand.emailPrefix);
            int suffix = 1;
            while (profileExists(email)) {
                email = QStringLiteral("%1_%2@local").arg(cand.emailPrefix).arg(suffix++);
            }

            maxSortOrder++;
            QSqlQuery ins(db);
            ins.prepare(QStringLiteral(
                "INSERT INTO profiles (account_email, label, ag_user_dir, gemini_cli_home, cli_daily_cap, sort_order, sync_state, account_tier) "
                "VALUES (:email, :label, :ag_dir, :cli_home, 1500, :sort, 'no_data', 'auto');"
            ));
            ins.bindValue(QStringLiteral(":email"), nonNull(email));
            ins.bindValue(QStringLiteral(":label"), nonNull(cand.label));
            ins.bindValue(QStringLiteral(":ag_dir"), nonNull(cand.dirPath));
            ins.bindValue(QStringLiteral(":cli_home"), QStringLiteral(""));
            ins.bindValue(QStringLiteral(":sort"), maxSortOrder);
            if (ins.exec()) {
                addedCount++;
            }
        }
    }

    const QDir agBase(homeDir + QStringLiteral("/.ag-profiles"));
    const QDir cliBase(homeDir + QStringLiteral("/.gemini-profiles"));

    QMap<QString, std::pair<QString, QString>> discoveredFolders;
    if (agBase.exists()) {
        const auto entries = agBase.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const auto &entry : entries) {
            discoveredFolders[entry].first = QDir::toNativeSeparators(agBase.filePath(entry));
        }
    }
    if (cliBase.exists()) {
        const auto entries = cliBase.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const auto &entry : entries) {
            discoveredFolders[entry].second = QDir::toNativeSeparators(cliBase.filePath(entry));
        }
    }

    for (auto it = discoveredFolders.begin(); it != discoveredFolders.end(); ++it) {
        const QString &entry = it.key();
        const QString &agPath = it.value().first;
        const QString &cliPath = it.value().second;

        const QString existingAgOwner = findByAgDir(agPath);
        const QString existingCliOwner = findByCliHome(cliPath);

        if (!existingAgOwner.isEmpty() || !existingCliOwner.isEmpty()) {
            if (!existingAgOwner.isEmpty() && !cliPath.isEmpty() && existingCliOwner.isEmpty()) {
                QSqlQuery upd(db);
                upd.prepare(QStringLiteral("UPDATE profiles SET gemini_cli_home = :cli_home WHERE account_email = :email AND gemini_cli_home = '';"));
                upd.bindValue(QStringLiteral(":cli_home"), cliPath);
                upd.bindValue(QStringLiteral(":email"), existingAgOwner);
                upd.exec();
            } else if (!existingCliOwner.isEmpty() && !agPath.isEmpty() && existingAgOwner.isEmpty()) {
                QSqlQuery upd(db);
                upd.prepare(QStringLiteral("UPDATE profiles SET ag_user_dir = :ag_dir WHERE account_email = :email AND ag_user_dir = '';"));
                upd.bindValue(QStringLiteral(":ag_dir"), agPath);
                upd.bindValue(QStringLiteral(":email"), existingCliOwner);
                upd.exec();
            }
            continue;
        }

        QString email = QStringLiteral("%1@local").arg(entry.toLower());
        int suffix = 1;
        while (profileExists(email)) {
            email = QStringLiteral("%1_%2@local").arg(entry.toLower()).arg(suffix++);
        }

        maxSortOrder++;
        QSqlQuery ins(db);
        ins.prepare(QStringLiteral(
            "INSERT INTO profiles (account_email, label, ag_user_dir, gemini_cli_home, cli_daily_cap, sort_order, sync_state, account_tier) "
            "VALUES (:email, :label, :ag_dir, :cli_home, 1500, :sort, 'no_data', 'auto');"
        ));
        ins.bindValue(QStringLiteral(":email"), nonNull(email));
        ins.bindValue(QStringLiteral(":label"), nonNull(entry));
        ins.bindValue(QStringLiteral(":ag_dir"), nonNull(agPath));
        ins.bindValue(QStringLiteral(":cli_home"), nonNull(cliPath));
        ins.bindValue(QStringLiteral(":sort"), maxSortOrder);
        if (ins.exec()) {
            addedCount++;
        }
    }

    return addedCount;
}

std::optional<ProfileRecord> QuotaStore::get_profile(const QString &accountEmail) const
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return std::nullopt;
    }

    QSqlQuery query(scoped.db);
    query.prepare(QStringLiteral(
        "SELECT account_email, label, ag_user_dir, gemini_cli_home, cli_daily_cap, sort_order, "
        "sync_state, account_tier, detected_tier, last_synced_epoch, sync_error, "
        "provider, display_email, provider_account_id, account_structure, workspace_name "
        "FROM profiles WHERE LOWER(account_email) = LOWER(:email);"
    ));
    query.bindValue(QStringLiteral(":email"), nonNull(accountEmail));

    if (!query.exec() || !query.next()) {
        return std::nullopt;
    }

    ProfileRecord profile;
    profile.accountEmail = query.value(0).toString();
    profile.label = query.value(1).toString();
    profile.agUserDir = query.value(2).toString();
    profile.geminiCliHome = query.value(3).toString();
    profile.cliDailyCap = query.value(4).toInt();
    profile.sortOrder = query.value(5).toInt();
    profile.syncState = query.value(6).toString();
    if (profile.syncState.isEmpty()) {
        profile.syncState = QStringLiteral("no_data");
    }
    profile.accountTier = query.value(7).toString();
    if (profile.accountTier.isEmpty()) {
        profile.accountTier = QStringLiteral("auto");
    }
    profile.detectedTier = query.value(8).toString();
    profile.lastSyncedEpoch = query.value(9).toLongLong();
    profile.syncError = query.value(10).toString();
    profile.provider = query.value(11).toString().trimmed().toLower();
    if (profile.provider.isEmpty()) {
        profile.provider = QStringLiteral("gemini");
    }
    profile.displayEmail = query.value(12).toString();
    profile.providerAccountId = query.value(13).toString();
    profile.accountStructure = query.value(14).toString();
    profile.workspaceName = query.value(15).toString();
    return profile;
}

bool QuotaStore::get_setting(const QString &key, QString &value) const
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlQuery query(scoped.db);
    query.prepare(QStringLiteral("SELECT value FROM settings WHERE key = :key;"));
    query.bindValue(QStringLiteral(":key"), nonNull(key));
    if (query.exec() && query.next()) {
        value = query.value(0).toString();
        return true;
    }
    return false;
}

bool QuotaStore::set_setting(const QString &key, const QString &value)
{
    return set_settings({{key, value}});
}

bool QuotaStore::set_settings(const QMap<QString, QString> &values)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    ScopedDb scoped(m_connectionName, m_dbPath, m_creatorThreadId, m_initialized);
    if (!scoped.isValid()) {
        return false;
    }

    QSqlQuery query(scoped.db);
    query.prepare(QStringLiteral(
        "INSERT INTO settings (key, value) VALUES (:key, :value) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value;"
    ));
    const bool grouped = values.size() > 1;
    if (grouped && !scoped.db.transaction()) {
        return false;
    }
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        query.bindValue(QStringLiteral(":key"), nonNull(it.key()));
        query.bindValue(QStringLiteral(":value"), nonNull(it.value()));
        if (!query.exec()) {
            if (grouped) {
                scoped.db.rollback();
            }
            return false;
        }
    }
    if (grouped && !scoped.db.commit()) {
        scoped.db.rollback();
        return false;
    }
    return true;
}
