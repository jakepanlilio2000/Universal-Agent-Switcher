#include "ui/accounts/ClaudeAccountsWidget.hpp"
#include "collectors/claude/ClaudeUsageClient.hpp"
#include "core/DefaultPaths.hpp"
#include "core/IdeLauncher.hpp"
#include "core/QuotaStore.hpp"
#include "core/timezone_reset.h"
#include "ui/dashboard/ThemePalette.hpp"

#include <QDateTime>
#include <QDir>
#include <QHash>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {
const QString accountsSetting = QStringLiteral("claude_accounts");
const QString configVariable = QStringLiteral("CLAUDE_CONFIG_DIR");
}

ClaudeAccountsWidget::ClaudeAccountsWidget(std::shared_ptr<QuotaStore> store, QWidget *parent)
    : QWidget(parent), m_store(std::move(store))
{
    setObjectName(QStringLiteral("ClaudeAccounts"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(9);
    m_title = new QLabel(QStringLiteral("Claude Code accounts"), this);
    layout->addWidget(m_title);

    auto *add = new QPushButton(QStringLiteral("Sign in to another account"), this);
    add->setObjectName(QStringLiteral("PrimaryAction"));
    m_useCurrent = new QPushButton(QStringLiteral("Use current sign-in"), this);
    m_useCurrent->setObjectName(QStringLiteral("HeaderAction"));
    auto *addActions = new QHBoxLayout;
    addActions->addWidget(add);
    addActions->addWidget(m_useCurrent);
    layout->addLayout(addActions);

    m_list = new QTreeWidget(this);
    m_list->setAccessibleName(QStringLiteral("Saved Claude Code accounts"));
    m_list->setHeaderLabels({QStringLiteral("Account"), QStringLiteral("5h Quota"), QStringLiteral("7d Quota"), QStringLiteral("Selection")});
    m_list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_list->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_list->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_list->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_list->setRootIsDecorated(false);
    m_list->setUniformRowHeights(true);
    m_list->setMinimumHeight(108);
    layout->addWidget(m_list);

    m_open = new QPushButton(QStringLiteral("Open Claude Code"), this);
    m_open->setObjectName(QStringLiteral("PrimaryAction"));
    m_signIn = new QPushButton(QStringLiteral("Sign in again"), this);
    m_signIn->setObjectName(QStringLiteral("HeaderAction"));
    m_remove = new QPushButton(QStringLiteral("Remove"), this);
    m_remove->setObjectName(QStringLiteral("HeaderAction"));
    auto *actions = new QHBoxLayout;
    actions->addWidget(m_open);
    actions->addWidget(m_signIn);
    actions->addWidget(m_remove);
    layout->addLayout(actions);

    m_message = new QLabel(this);
    m_message->setTextFormat(Qt::PlainText);
    m_message->setWordWrap(true);
    layout->addWidget(m_message);

    connect(add, &QPushButton::clicked, this, &ClaudeAccountsWidget::addAccount);
    connect(m_useCurrent, &QPushButton::clicked, this, &ClaudeAccountsWidget::useCurrentLogin);
    connect(m_open, &QPushButton::clicked, this, [this]() { launchSelected(false); });
    connect(m_signIn, &QPushButton::clicked, this, [this]() { launchSelected(true); });
    connect(m_remove, &QPushButton::clicked, this, &ClaudeAccountsWidget::removeSelected);
    connect(m_list, &QTreeWidget::itemDoubleClicked, this, [this]() { launchSelected(false); });
    connect(m_list, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
        m_open->setEnabled(item);
        m_signIn->setEnabled(item);
        m_remove->setEnabled(item);
    });

    setTheme(QStringLiteral("slate"));
    reloadAccounts();
    m_message->setText(m_list->topLevelItemCount() == 0
        ? QStringLiteral("Add your first account to open Claude Code from here.")
        : QStringLiteral("Choose an account to open a new Claude Code session."));
}

void ClaudeAccountsWidget::setTheme(const QString &themeId)
{
    const auto &theme = WidgetThemes::paletteForId(themeId);
    setStyleSheet(QStringLiteral(
        "QWidget#ClaudeAccounts { background: %1; border: 1px solid %2; border-radius: 9px; }"
        "QLabel { color: %3; }"
        "QTreeWidget { background: %1; color: %3; border: 1px solid %2; border-radius: 6px; padding: 5px; }"
        "QTreeWidget::item { height: 32px; }"
        "QTreeWidget::item:selected { background: #214384; color: #FFFFFF; }"
        "QHeaderView::section { color: %3; background: %4; border: 0; padding: 6px; }")
        .arg(theme.cardBg, theme.cardBorder, theme.text(), theme.cardLiveBg));
    m_title->setStyleSheet(QStringLiteral("font-size: 15px; font-weight: 700;"));
}

void ClaudeAccountsWidget::reloadAccounts()
{
    QString saved;
    m_store->get_setting(accountsSetting, saved);
    m_accounts = QJsonDocument::fromJson(saved.toUtf8()).object();
    refreshList();
}

QString ClaudeAccountsWidget::selectedId() const
{
    const auto *item = m_list->currentItem();
    return item ? item->data(0, Qt::UserRole).toString() : QString();
}

void ClaudeAccountsWidget::refreshList()
{
    QHash<QString, ProfileSnapshot> snapshotsByKey;
    if (m_store) {
        for (const auto &snap : m_store->load_snapshots()) {
            if (snap.isClaude()) {
                snapshotsByKey.insert(snap.accountEmail.toLower(), snap);
            }
        }
    }

    const int64_t nowSec = QDateTime::currentSecsSinceEpoch();
    auto formatWindow = [nowSec](const QuotaWindowSnapshot &win) -> QString {
        if (!win.hasData) {
            return QStringLiteral("--");
        }
        const int pct = std::clamp(static_cast<int>(std::lround(win.remainingFraction * 100.0)), 0, 100);
        QString text = QStringLiteral("%1%").arg(pct);
        if (!win.resetTimeIso.isEmpty()) {
            const QDateTime resetDt = QDateTime::fromString(win.resetTimeIso, Qt::ISODate);
            if (resetDt.isValid()) {
                const int64_t secsLeft = resetDt.toUTC().toSecsSinceEpoch() - nowSec;
                if (secsLeft > 0) {
                    text += QStringLiteral(" (%1)").arg(TimezoneReset::formatCompactRemaining(secsLeft));
                }
            }
        }
        return text;
    };

    const QString selected = m_accounts.value(QStringLiteral("selected")).toString();
    m_list->clear();
    for (const auto &value : m_accounts.value(QStringLiteral("profiles")).toArray()) {
        const auto profile = value.toObject();
        const QString id = profile.value(QStringLiteral("id")).toString();
        const QString label = profile.value(QStringLiteral("label")).toString();
        const QString keyLower = ClaudeParser::buildProfileKey(id).toLower();
        const auto snapIt = snapshotsByKey.constFind(keyLower);
        const QString fiveHourText = snapIt != snapshotsByKey.constEnd()
            ? formatWindow(snapIt->geminiFiveHour) : QStringLiteral("--");
        const QString sevenDayText = snapIt != snapshotsByKey.constEnd()
            ? formatWindow(snapIt->geminiWeekly) : QStringLiteral("--");
        const bool isSelected = !id.isEmpty() && id == selected;
        auto *item = new QTreeWidgetItem(m_list, {label, fiveHourText, sevenDayText,
                                                  isSelected ? QStringLiteral("Last opened") : QString()});
        item->setData(0, Qt::UserRole, id);
        item->setToolTip(0, QDir::toNativeSeparators(profile.value(QStringLiteral("dir")).toString()));
        if (isSelected) {
            m_list->setCurrentItem(item);
        }
    }
    if (!m_list->currentItem()) {
        m_list->setCurrentItem(m_list->topLevelItem(0));
    }
    const bool hasSelection = m_list->currentItem();
    m_open->setEnabled(hasSelection);
    m_signIn->setEnabled(hasSelection);
    m_remove->setEnabled(hasSelection);
}

bool ClaudeAccountsWidget::save(const QJsonObject &accounts)
{
    if (!m_store->set_setting(accountsSetting, QString::fromUtf8(QJsonDocument(accounts).toJson(QJsonDocument::Compact)))) {
        m_message->setText(QStringLiteral("Could not update the saved Claude Code accounts."));
        return false;
    }
    m_accounts = accounts;
    refreshList();
    emit accountsChanged();
    return true;
}

void ClaudeAccountsWidget::addAccount()
{
    const QString executable = IdeLauncher::findClaudeCliExecutable();
    if (executable.isEmpty()) {
        const QString msg = QStringLiteral("Install Claude Code to add an account.");
        m_message->setText(msg);
        emit statusMessage(msg, true);
        return;
    }
    bool accepted = false;
    const QString label = QInputDialog::getText(this, QStringLiteral("Add Claude Code account"),
        QStringLiteral("Account name"), QLineEdit::Normal, QString(), &accepted).trimmed();
    if (!accepted || label.isEmpty()) {
        return;
    }
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString dir = DefaultPaths::claudeProfileDirForAccount(id);
    if (!QDir().mkpath(dir)) {
        const QString msg = QStringLiteral("Could not create the Claude Code account folder.");
        m_message->setText(msg);
        emit statusMessage(msg, true);
        return;
    }
    auto accounts = m_accounts;
    auto profiles = accounts.value(QStringLiteral("profiles")).toArray();
    profiles.append(QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("label"), label},
                                {QStringLiteral("dir"), dir}});
    accounts.insert(QStringLiteral("profiles"), profiles);
    if (m_store) {
        m_store->undismiss_claude_account(dir);
        m_store->upsert_claude_profile(ClaudeParser::buildProfileKey(id), label, QString(), id, dir, QString());
    }
    if (save(accounts)) {
        m_list->setCurrentItem(m_list->topLevelItem(m_list->topLevelItemCount() - 1));
        launchSelected(true);
    }
}

void ClaudeAccountsWidget::useCurrentLogin()
{
    const QString dir = DefaultPaths::defaultClaudeHome();
    bool defaultIdTaken = false;
    for (const auto &value : m_accounts.value(QStringLiteral("profiles")).toArray()) {
        const auto obj = value.toObject();
        if (obj.value(QStringLiteral("id")).toString().compare(QStringLiteral("default"), Qt::CaseInsensitive) == 0) {
            defaultIdTaken = true;
        }
        if (QDir::fromNativeSeparators(obj.value(QStringLiteral("dir")).toString())
                .compare(QDir::fromNativeSeparators(dir), Qt::CaseInsensitive) == 0) {
            const QString msg = QStringLiteral("Your current Claude Code account is already listed.");
            m_message->setText(msg);
            emit statusMessage(msg, false);
            return;
        }
    }

    auto commitImported = [this, dir, defaultIdTaken](const QString &email, const QString &detectedTier) {
        const QString label = email.isEmpty() ? QStringLiteral("Current Claude Code account") : email;
        const QString id = defaultIdTaken
            ? QUuid::createUuid().toString(QUuid::WithoutBraces)
            : QStringLiteral("default");
        auto accounts = m_accounts;
        auto profiles = accounts.value(QStringLiteral("profiles")).toArray();
        profiles.append(QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("label"), label},
                                    {QStringLiteral("dir"), dir}});
        accounts.insert(QStringLiteral("profiles"), profiles);
        if (accounts.value(QStringLiteral("selected")).toString().isEmpty()) {
            accounts.insert(QStringLiteral("selected"), id);
        }
        if (m_store) {
            m_store->undismiss_claude_account(dir);
            m_store->upsert_claude_profile(ClaudeParser::buildProfileKey(id), label, email, id, dir, detectedTier);
        }
        if (save(accounts)) {
            m_list->setCurrentItem(m_list->topLevelItem(m_list->topLevelItemCount() - 1));
            const QString msg = QStringLiteral("Added your current Claude Code account.");
            m_message->setText(msg);
            emit statusMessage(msg, false);
        }
    };

    const ClaudeAuthSnapshot localAuth = ClaudeUsageClient::readAuthForDir(dir);
    if (localAuth.valid) {
        commitImported(localAuth.email, ClaudeParser::normalizeTier(localAuth.subscriptionType, localAuth.rateLimitTier));
        return;
    }

    const QString executable = IdeLauncher::findClaudeCliExecutable();
    if (executable.isEmpty()) {
        const QString msg = QStringLiteral("Install Claude Code to add an account.");
        m_message->setText(msg);
        emit statusMessage(msg, true);
        return;
    }

    m_useCurrent->setEnabled(false);
    m_message->setText(QStringLiteral("Checking your current Claude Code sign-in…"));
    auto *process = new QProcess(this);
    process->setWorkingDirectory(QDir::homePath());
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            m_useCurrent->setEnabled(true);
            const QString msg = QStringLiteral("Could not check your Claude Code sign-in.");
            m_message->setText(msg);
            emit statusMessage(msg, true);
            process->deleteLater();
        }
    });
    connect(process, &QProcess::finished, this, [this, process, commitImported](int code, QProcess::ExitStatus status) {
        m_useCurrent->setEnabled(true);
        const auto result = QJsonDocument::fromJson(process->readAllStandardOutput()).object();
        process->deleteLater();
        if (status != QProcess::NormalExit || code != 0 || !result.value(QStringLiteral("loggedIn")).toBool()) {
            const QString msg = QStringLiteral("Could not find a current sign-in. Sign in to add an account.");
            m_message->setText(msg);
            emit statusMessage(msg, true);
            return;
        }
        const QString email = result.value(QStringLiteral("email")).toString();
        const QString sub = result.value(QStringLiteral("subscriptionType")).toString();
        commitImported(email, ClaudeParser::normalizeTier(sub, QString()));
    });
    QTimer::singleShot(10000, process, [process]() { process->kill(); });
#ifdef Q_OS_WIN
    if (executable.endsWith(QStringLiteral(".cmd"), Qt::CaseInsensitive) ||
        executable.endsWith(QStringLiteral(".bat"), Qt::CaseInsensitive)) {
        process->start(QStringLiteral("cmd.exe"),
                       {QStringLiteral("/c"), executable, QStringLiteral("auth"), QStringLiteral("status"), QStringLiteral("--json")});
    } else
#endif
    {
        process->start(executable, {QStringLiteral("auth"), QStringLiteral("status"), QStringLiteral("--json")});
    }
}

void ClaudeAccountsWidget::launchSelected(bool signIn)
{
    const QString id = selectedId();
    for (const auto &value : m_accounts.value(QStringLiteral("profiles")).toArray()) {
        const auto profile = value.toObject();
        if (id.isEmpty() || profile.value(QStringLiteral("id")).toString() != id) {
            continue;
        }
        const QString dir = profile.value(QStringLiteral("dir")).toString();
        const QString executable = IdeLauncher::findClaudeCliExecutable();
        const QStringList args = signIn ? QStringList{QStringLiteral("auth"), QStringLiteral("login")} : QStringList{};
        if (dir.isEmpty() || !IdeLauncher::launchAgentTerminal(executable, args, configVariable, dir)) {
            const QString msg = QStringLiteral("Could not open Claude Code. Check that Claude Code and a terminal are installed.");
            m_message->setText(msg);
            emit statusMessage(msg, true);
            return;
        }
        if (signIn) {
            const QString msg = QStringLiteral("Finish signing in through Claude Code, then choose Open Claude Code.");
            m_message->setText(msg);
            emit statusMessage(msg, false);
        } else {
            auto accounts = m_accounts;
            accounts.insert(QStringLiteral("selected"), id);
            if (save(accounts)) {
                const QString msg = QStringLiteral("Opened a new Claude Code session for %1.")
                    .arg(profile.value(QStringLiteral("label")).toString());
                m_message->setText(msg);
                emit statusMessage(msg, false);
            }
        }
        return;
    }
}

void ClaudeAccountsWidget::removeSelected()
{
    const QString id = selectedId();
    if (id.isEmpty() || QMessageBox::question(this, QStringLiteral("Remove Claude Code account"),
        QStringLiteral("Remove this account from the list? Claude Code keeps its saved sign-in and sessions."))
        != QMessageBox::Yes) {
        return;
    }
    if (m_store && ClaudeUsageClient::removeAccount(*m_store, id)) {
        reloadAccounts();
        emit accountsChanged();
        m_message->setText(QStringLiteral("Account removed from the list."));
    } else {
        m_message->setText(QStringLiteral("Could not update the saved Claude Code accounts."));
    }
}
