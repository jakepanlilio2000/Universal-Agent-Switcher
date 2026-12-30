#include "ui/settings/ProfileSettingsDialog.hpp"
#include "ui/dashboard/ThemePalette.hpp"
#include "ui/accounts/ClaudeAccountsWidget.hpp"
#include "collectors/codex/CodexUsageClient.hpp"
#include "collectors/gemini/AntigravityPoller.hpp"
#include "collectors/gemini/AntigravitySwitcher.hpp"
#include "core/AutostartManager.hpp"
#include "core/IdeLauncher.hpp"
#include "core/QuotaPreferences.hpp"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QFileDialog>
#include <QFrame>
#include <QEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QMessageBox>
#include <QPainter>
#include <QDialogButtonBox>
#include <QListWidget>
#include <QLocale>
#include <QSet>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QHeaderView>
#include <QTreeWidget>
#include <QTabWidget>
#include <QToolButton>
#include <QUrl>
#include <algorithm>

namespace {

class WheelIgnoreFilter : public QObject {
public:
    explicit WheelIgnoreFilter(QObject *parent = nullptr) : QObject(parent) {}

protected:
    bool eventFilter(QObject *obj, QEvent *event) override
    {
        if (event->type() == QEvent::Wheel) {
            if (auto *w = qobject_cast<QWidget *>(obj)) {
                if (!w->hasFocus()) {
                    event->ignore();
                    return true;
                }
            }
        }
        return QObject::eventFilter(obj, event);
    }
};

void disableScrollWheelUnlessFocused(QWidget *widget, QObject *filterOwner)
{
    if (!widget) {
        return;
    }
    widget->setFocusPolicy(Qt::StrongFocus);
    widget->installEventFilter(new WheelIgnoreFilter(filterOwner));
}

}

ProfileSettingsDialog::ProfileSettingsDialog(std::shared_ptr<QuotaStore> store, QWidget *parent)
    : QDialog(parent)
    , m_store(std::move(store))
{
    setWindowTitle(QStringLiteral("Settings"));
    setMinimumSize(580, 400);
    resize(720, 600);
    setWindowModality(Qt::WindowModal);
    setStyleSheet(QStringLiteral(
        "QDialog { background: #111827; color: #E2E8F0; }"
        "QLabel, QCheckBox { color: #E2E8F0; }"
        "QLabel#SettingsHeading { color: white; font-size: 23px; font-weight: 700; }"
        "QLabel#SettingsDescription { color: #B1BED0; padding-bottom: 8px; }"
        "QLabel#SettingsGroup { color: white; font-size: 15px; font-weight: 650; }"
        "QListWidget#SettingsNavigation { background: #0C1423; color: #CBD5E1;"
        " border: 1px solid #29364A; border-radius: 9px; padding: 5px; outline: 0; }"
        "QListWidget#SettingsNavigation::item { padding: 0 10px; border: 1px solid transparent; border-radius: 6px; }"
        "QListWidget#SettingsNavigation::item:hover { background: #1E293B; }"
        "QListWidget#SettingsNavigation::item:selected { background: #214384; color: white; }"
        "QListWidget#SettingsNavigation::item:focus { border-color: #93C5FD; }"
        "QTreeWidget#RemoteSshStatus { background: #0C1423; color: #E2E8F0; border: 1px solid #3C4A60; }"
        "QTreeWidget#RemoteSshStatus QHeaderView::section { background: #233149; color: #F1F5F9; padding: 4px; }"
        "QScrollArea { background: transparent; border: 0; }"
        "QScrollArea QWidget#SettingsPage { background: #111827; }"
        "QFrame#SettingsSection, QFrame#ProfileRowCard { background: #172235;"
        " border: 1px solid #2C3A50; border-radius: 9px; }"
        "QComboBox, QSpinBox, QLineEdit { background: #0C1423; color: #F1F5F9;"
        " min-height: 24px; padding: 3px 8px; border: 1px solid #3C4A60; border-radius: 5px; }"
        "QComboBox QAbstractItemView { background: #172235; color: #F1F5F9; selection-background-color: #214384; }"
        "QPushButton { background: #233149; color: #F1F5F9; padding: 6px 12px;"
        " border: 1px solid #3C4A60; border-radius: 6px; }"
        "QPushButton:hover { background: #2D405D; }"
        "QPushButton:focus, QComboBox:focus, QSpinBox:focus, QLineEdit:focus, QCheckBox:focus {"
        " border: 1px solid #93C5FD; }"
        "QComboBox:disabled, QSpinBox:disabled, QLineEdit:disabled, QCheckBox:disabled { color: #94A3B8; }"
    ));

    setupUi();
    reloadFromStore();
}

void ProfileSettingsDialog::setupUi()
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(18, 18, 18, 14);
    outer->setSpacing(14);

    auto *body = new QHBoxLayout;
    body->setSpacing(18);
    auto *navigation = new QListWidget(this);
    navigation->setObjectName(QStringLiteral("SettingsNavigation"));
    navigation->setAccessibleName(QStringLiteral("Settings sections"));
    navigation->setFixedWidth(143);
    navigation->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *pages = new QStackedWidget(this);
    body->addWidget(navigation);
    body->addWidget(pages, 1);
    outer->addLayout(body, 1);
    connect(navigation, &QListWidget::currentRowChanged, pages, &QStackedWidget::setCurrentIndex);
    connect(navigation, &QListWidget::itemSelectionChanged, this, [navigation]() {
        const auto selected = navigation->selectedItems();
        if (!selected.isEmpty() && navigation->currentItem() != selected.front()) {
            navigation->setCurrentItem(selected.front());
        }
    });

    auto addPage = [&](const QString &name, const QString &description) {
        auto *scroll = new QScrollArea(pages);
        scroll->setWidgetResizable(true);
        auto *page = new QWidget(scroll);
        page->setObjectName(QStringLiteral("SettingsPage"));
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(2, 0, 9, 6);
        layout->setSpacing(12);
        auto *heading = new QLabel(name, page);
        heading->setObjectName(QStringLiteral("SettingsHeading"));
        auto *descriptionLabel = new QLabel(description, page);
        descriptionLabel->setObjectName(QStringLiteral("SettingsDescription"));
        descriptionLabel->setWordWrap(true);
        layout->addWidget(heading);
        layout->addWidget(descriptionLabel);
        scroll->setWidget(page);
        pages->addWidget(scroll);
        auto *entry = new QListWidgetItem(name, navigation);
        entry->setSizeHint(QSize(0, navigation->fontMetrics().height() + 20));
        return layout;
    };
    auto addSection = [](QVBoxLayout *page, const QString &title) {
        auto *section = new QFrame(page->parentWidget());
        section->setObjectName(QStringLiteral("SettingsSection"));
        auto *layout = new QVBoxLayout(section);
        layout->setContentsMargins(14, 12, 14, 12);
        layout->setSpacing(10);
        auto *heading = new QLabel(title, section);
        heading->setObjectName(QStringLiteral("SettingsGroup"));
        layout->addWidget(heading);
        page->addWidget(section);
        return layout;
    };
    auto addForm = [](QVBoxLayout *section) {
        auto *form = new QFormLayout;
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setSpacing(9);
        section->addLayout(form);
        return form;
    };

    auto *general = addPage(QStringLiteral("General"), QStringLiteral("Choose when to refresh quotas and where to open agents."));
    auto *quota = addSection(general, QStringLiteral("Quotas and switching"));
    auto *quotaForm = addForm(quota);
    m_refreshSeconds = new QSpinBox;
    m_refreshSeconds->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_refreshSeconds->setRange(QuotaPreferences::minRefreshSeconds, QuotaPreferences::maxRefreshSeconds);
    m_refreshSeconds->setSingleStep(15);
    m_refreshSeconds->setSuffix(QStringLiteral(" seconds"));
    disableScrollWheelUnlessFocused(m_refreshSeconds, this);
    quotaForm->addRow(QStringLiteral("Background refresh"), m_refreshSeconds);
    m_autoSwitchCodex = new QCheckBox(QStringLiteral("Automatically switch Codex accounts"));
    quotaForm->addRow(m_autoSwitchCodex);
    const auto thresholdBox = [this](QCheckBox *toggle) {
        auto *box = new QSpinBox;
        box->setButtonSymbols(QAbstractSpinBox::NoButtons);
        box->setRange(0, QuotaPreferences::maxSwitchPercent);
        box->setSuffix(QStringLiteral("%"));
        disableScrollWheelUnlessFocused(box, this);
        connect(toggle, &QCheckBox::toggled, box, &QWidget::setEnabled);
        return box;
    };
    m_switchPercent = thresholdBox(m_autoSwitchCodex);
    quotaForm->addRow(QStringLiteral("Switch when 5-hour quota falls to"), m_switchPercent);
    auto *quotaHint = new QLabel(QStringLiteral("At or below this percentage, or when the 7-day quota runs out, "
                                               "new sessions use the saved account with the most 5-hour quota above the threshold."));
    quotaHint->setWordWrap(true);
    quota->addWidget(quotaHint);
    m_restartOnAutoSwitch = new QCheckBox(QStringLiteral("Restart Codex desktop on automatic switches"), this);
    m_restartOnAutoSwitch->setToolTip(QStringLiteral("Asks Codex to quit normally. If it stays open, the switch is cancelled."));
    connect(m_autoSwitchCodex, &QCheckBox::toggled, m_restartOnAutoSwitch, &QWidget::setEnabled);
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    quota->addWidget(m_restartOnAutoSwitch);
#else
    m_restartOnAutoSwitch->hide();
#endif
    m_autoResetCodex = new QCheckBox(QStringLiteral("Automatically redeem a free Codex reset"));
    quota->addWidget(m_autoResetCodex);
    auto *resetHint = new QLabel(QStringLiteral("Uses one reset granted today when both the 5-hour and 7-day quotas "
                                               "are spent on the active eligible account. Requires a recent Codex CLI."));
    resetHint->setWordWrap(true);
    quota->addWidget(resetHint);
    m_restartCodexDesktop = new QCheckBox(QStringLiteral("Restart Codex desktop on manual switches"), this);
    m_restartCodexDesktop->setToolTip(QStringLiteral("A manual switch asks the running desktop app to quit, then reopens it with the selected sign-in."));
    m_forceRestartCodexDesktop = new QCheckBox(QStringLiteral("Force quit Codex if it stays open on a manual switch"), this);
    m_forceRestartCodexDesktop->setToolTip(QStringLiteral("A force quit can interrupt active work and discard unsaved changes."));
    auto *forceRestartHint = new QLabel(QStringLiteral("A force quit can interrupt active work and discard unsaved changes."));
    forceRestartHint->setWordWrap(true);
    forceRestartHint->hide();
    const auto updateForceRestartHint = [this, forceRestartHint] {
        forceRestartHint->setVisible(m_restartCodexDesktop->isChecked() && m_forceRestartCodexDesktop->isChecked());
    };
    connect(m_restartCodexDesktop, &QCheckBox::toggled, this, updateForceRestartHint);
    connect(m_forceRestartCodexDesktop, &QCheckBox::toggled, this, updateForceRestartHint);
    connect(m_restartCodexDesktop, &QCheckBox::toggled, m_forceRestartCodexDesktop, &QCheckBox::setEnabled);
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    quota->addWidget(m_restartCodexDesktop);
    quota->addWidget(m_forceRestartCodexDesktop);
    quota->addWidget(forceRestartHint);
#else
    m_restartCodexDesktop->hide();
    m_forceRestartCodexDesktop->hide();
#endif

#ifdef Q_OS_WIN
    auto *antigravity = addSection(general, QStringLiteral("Antigravity switching"));
    m_refreshSavedAntigravity = new QCheckBox(QStringLiteral("Refresh all saved Antigravity quotas in the background"));
    antigravity->addWidget(m_refreshSavedAntigravity);
    auto *refreshHint = new QLabel(QStringLiteral(
        "Use saved sign-ins to check quota with Google at the background refresh interval. "
        "Google may renew access for inactive accounts. Checking quota leaves your open apps and active account unchanged."));
    refreshHint->setWordWrap(true);
    antigravity->addWidget(refreshHint);
    m_savedSignInSummary = new QLabel;
    m_savedSignInSummary->setWordWrap(true);
    antigravity->addWidget(m_savedSignInSummary);
    m_autoSwitchAntigravity = new QCheckBox(QStringLiteral("Automatically switch saved Antigravity accounts"));
    antigravity->addWidget(m_autoSwitchAntigravity);
    m_antigravitySwitchPercent = thresholdBox(m_autoSwitchAntigravity);
    addForm(antigravity)->addRow(QStringLiteral("Switch when 5-hour quota falls to"), m_antigravitySwitchPercent);
    auto *switchHint = new QLabel(QStringLiteral(
        "When the live Gemini balance reaches this percentage or the 7-day quota runs out, "
        "use the saved account with the most 5-hour quota above the threshold. "
        "This can restart Antigravity App and IDE 2.6+ and update the shared agy sign-in."));
    switchHint->setWordWrap(true);
    antigravity->addWidget(switchHint);
#endif

    auto *startup = addSection(general, QStringLiteral("Launch"));
    auto *launchForm = addForm(startup);
    m_preferredSurfaceCombo = new QComboBox;
    disableScrollWheelUnlessFocused(m_preferredSurfaceCombo, this);
    for (const auto surface : {AntigravitySurface::App, AntigravitySurface::Ide, AntigravitySurface::VsCode}) {
        m_preferredSurfaceCombo->addItem(IdeLauncher::surfaceDisplayName(surface), IdeLauncher::surfaceToSetting(surface));
    }
    launchForm->addRow(QStringLiteral("Default Gemini app"), m_preferredSurfaceCombo);
    m_startCodexCheckBox = new QCheckBox(QStringLiteral("Open Codex when Universal Agent Switcher starts"));
    launchForm->addRow(m_startCodexCheckBox);
    m_startClaudeCheckBox = new QCheckBox(QStringLiteral("Open Claude Code when Universal Agent Switcher starts"));
    launchForm->addRow(m_startClaudeCheckBox);
    m_startHiddenCheckBox = new QCheckBox(QStringLiteral("Hide the dashboard on launch"));
    m_startHiddenCheckBox->setToolTip(QStringLiteral("Requires a system tray."));
    launchForm->addRow(m_startHiddenCheckBox);
#ifdef Q_OS_WIN
    m_autostartCheckBox = new QCheckBox(QStringLiteral("Start automatically with Windows"));
    launchForm->addRow(m_autostartCheckBox);
#endif
    general->addStretch();

    auto *dashboard = addPage(QStringLiteral("Dashboard"), QStringLiteral("Choose what the dashboard shows and where it sits."));
    auto *appearance = addForm(addSection(dashboard, QStringLiteral("Display")));
    m_themeCombo = new QComboBox;
    disableScrollWheelUnlessFocused(m_themeCombo, this);
    for (const auto &theme : WidgetThemes::allThemes()) {
        QPixmap swatch(24, 16);
        swatch.fill(theme.windowBg);
        QPainter painter(&swatch);
        painter.fillRect(4, 4, 16, 8, QColor(theme.cardLiveBg));
        painter.setPen(theme.chromaStops.empty() ? theme.windowStaticBorder : theme.chromaStops.front());
        painter.drawRect(0, 0, 23, 15);
        painter.end();
        m_themeCombo->addItem(QIcon(swatch), theme.displayName, theme.id);
    }
    appearance->addRow(QStringLiteral("Dashboard theme"), m_themeCombo);
    m_dashboardViewCombo = new QComboBox;
    disableScrollWheelUnlessFocused(m_dashboardViewCombo, this);
    m_dashboardViewCombo->addItem(QStringLiteral("Overview"), QStringLiteral("all"));
    m_dashboardViewCombo->addItem(QStringLiteral("Gemini"), QStringLiteral("gemini"));
    m_dashboardViewCombo->addItem(QStringLiteral("Codex"), QStringLiteral("codex"));
    m_dashboardViewCombo->addItem(QStringLiteral("Claude Code"), QStringLiteral("claude"));
    appearance->addRow(QStringLiteral("Dashboard view"), m_dashboardViewCombo);
    m_unfocusedOpacitySlider = new QSlider(Qt::Horizontal);
    m_unfocusedOpacitySlider->setAccessibleName(QStringLiteral("Unfocused opacity"));
    m_unfocusedOpacitySlider->setRange(25, 100);
    m_unfocusedOpacitySlider->setSingleStep(5);
    m_unfocusedOpacityValueLabel = new QLabel;
    m_unfocusedOpacityValueLabel->setMinimumWidth(40);
    auto *opacityRow = new QHBoxLayout;
    opacityRow->addWidget(m_unfocusedOpacitySlider, 1);
    opacityRow->addWidget(m_unfocusedOpacityValueLabel);
    connect(m_unfocusedOpacitySlider, &QSlider::valueChanged, this, [this](int value) {
        m_unfocusedOpacityValueLabel->setText(QStringLiteral("%1%").arg(value));
    });
    appearance->addRow(QStringLiteral("Unfocused opacity"), opacityRow);

    auto *placement = addForm(addSection(dashboard, QStringLiteral("Window")));
    m_positionCombo = new QComboBox;
    disableScrollWheelUnlessFocused(m_positionCombo, this);
    m_positionCombo->addItem(QStringLiteral("Keep current position"));
    m_positionCombo->addItem(QStringLiteral("Reset to default"));
    m_positionCombo->addItem(QStringLiteral("Top left"), static_cast<int>(Qt::TopLeftCorner));
    m_positionCombo->addItem(QStringLiteral("Top right"), static_cast<int>(Qt::TopRightCorner));
    m_positionCombo->addItem(QStringLiteral("Bottom left"), static_cast<int>(Qt::BottomLeftCorner));
    m_positionCombo->addItem(QStringLiteral("Bottom right"), static_cast<int>(Qt::BottomRightCorner));
    placement->addRow(QStringLiteral("Screen position"), m_positionCombo);
    m_pinnedCheckBox = new QCheckBox(QStringLiteral("Keep visible when unfocused"));
    m_compactCheckBox = new QCheckBox(QStringLiteral("Use the compact dashboard"));
    m_edgeSnapCheckBox = new QCheckBox(QStringLiteral("Snap to screen edges"));
    placement->addRow(m_pinnedCheckBox);
    placement->addRow(m_compactCheckBox);
    placement->addRow(m_edgeSnapCheckBox);
    dashboard->addStretch();

    auto *accounts = addPage(QStringLiteral("Accounts"), QStringLiteral("Choose an agent to connect an account or edit its saved profile."));
    auto *providers = new QTabWidget;
    providers->setAccessibleName(QStringLiteral("Account providers"));
    providers->setDocumentMode(true);
    providers->setStyleSheet(QStringLiteral(
        "QTabBar::tab { background: #1B2230; color: #C4D0E3; padding: 9px 15px; border-bottom: 2px solid #334155; }"
        "QTabBar::tab:selected { background: #243653; color: white; border-color: #60A5FA; }"
        "QTabBar::tab:focus { border-color: #93C5FD; }"
        "QToolButton { background: #253247; color: #E2E8F0; border: 1px solid #465670;"
        " border-radius: 5px; padding: 5px 9px; }"
        "QToolButton:hover, QToolButton:focus { border-color: #93C5FD; }"
        "QToolButton:checked { background: #243C65; }"
        "QPushButton#AccountConnect { background: #2563EB; color: white; border-color: #60A5FA; }"
        "QPushButton#AccountConnect:hover { background: #1D4ED8; }"));
    accounts->addWidget(providers);
    accounts->addStretch();

    const auto agentPage = [providers](const QString &label) {
        auto *page = new QWidget;
        providers->addTab(page, label);
        return new QVBoxLayout(page);
    };
    auto *gemini = agentPage(QStringLiteral("Gemini"));
    auto *codex = agentPage(QStringLiteral("Codex"));
    auto *claude = agentPage(QStringLiteral("Claude Code"));
    const auto actions = [this](QVBoxLayout *page, const QString &label, auto onSignIn) {
        auto *bar = new QHBoxLayout;
        auto *signIn = new QPushButton(label);
        signIn->setObjectName(QStringLiteral("AccountConnect"));
        connect(signIn, &QPushButton::clicked, this, onSignIn);
        bar->addWidget(signIn);
        bar->addStretch();
        page->addLayout(bar);
        auto *secondary = new QHBoxLayout;
        page->addLayout(secondary);
        return secondary;
    };
    auto *geminiActions = actions(gemini, QStringLiteral("Sign in to Gemini"), &ProfileSettingsDialog::signInNewAccountRequested);
#ifdef Q_OS_WIN
    auto *saveSignIn = new QPushButton(QStringLiteral("Save current Antigravity sign-in…"));
    connect(saveSignIn, &QPushButton::clicked, this, &ProfileSettingsDialog::saveAntigravityRequested);
    geminiActions->addWidget(saveSignIn);
#endif
    auto *scan = new QPushButton(QStringLiteral("Scan saved folders"));
    connect(scan, &QPushButton::clicked, this, &ProfileSettingsDialog::scanFolders);
    geminiActions->addWidget(scan);
    auto *add = new QPushButton(QStringLiteral("Add manually"));
    connect(add, &QPushButton::clicked, this, [this] {
        addAccountRow();
        m_rows.back()->emailEdit->setFocus();
    });
    geminiActions->addWidget(add);
    geminiActions->addStretch();
    m_scanStatusLabel = new QLabel;
    m_scanStatusLabel->setWordWrap(true);
    m_scanStatusLabel->hide();
    gemini->addWidget(m_scanStatusLabel);

    auto *codexActions = actions(codex, QStringLiteral("Sign in to Codex"), &ProfileSettingsDialog::codexSignInRequested);
    auto *import = new QPushButton(QStringLiteral("Import sign-in file…"));
    connect(import, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("Import Codex sign-in"),
            DefaultPaths::defaultCodexHome(), QStringLiteral("Codex sign-in (*.json)"));
        if (!path.isEmpty()) {
            emit codexImportRequested(path);
        }
    });
    codexActions->addWidget(import);
    auto *currentCodex = new QPushButton(QStringLiteral("Use current sign-in"));
    connect(currentCodex, &QPushButton::clicked, this, [this] {
        emit codexImportRequested(QDir(DefaultPaths::defaultCodexHome()).filePath(QStringLiteral("auth.json")));
    });
    codexActions->addWidget(currentCodex);
    codexActions->addStretch();
    m_claudeAccounts = new ClaudeAccountsWidget(m_store, claude->parentWidget());
    claude->addWidget(m_claudeAccounts);

    const auto addFolder = [this, &addForm, &addSection](QVBoxLayout *page, const QString &label, const QString &path) {
        auto *form = addForm(addSection(page, QStringLiteral("Default account folder")));
        auto *row = new QHBoxLayout;
        auto *directory = new QLineEdit(path);
        directory->setReadOnly(true);
        directory->setAccessibleName(label);
        directory->setToolTip(path);
        auto *open = new QPushButton(QStringLiteral("Open folder"));
        open->setAccessibleName(QStringLiteral("Open %1 folder").arg(label));
        connect(open, &QPushButton::clicked, this, [this, path]() {
            if (!QDir().mkpath(path) || !QDesktopServices::openUrl(QUrl::fromLocalFile(path))) {
                QMessageBox::warning(this, QStringLiteral("Account folders"), QStringLiteral("Could not open %1.").arg(path));
            }
        });
        row->addWidget(directory, 1);
        row->addWidget(open);
        form->addRow(label, row);
    };

    const std::array pagesByProvider{gemini, codex};
    for (size_t i = 0; i < pagesByProvider.size(); ++i) {
        auto *profiles = addSection(pagesByProvider[i], QStringLiteral("Saved accounts"));
        m_rowsLayouts[i] = profiles;
        m_emptyAccountLabels[i] = new QLabel(i == 0
            ? QStringLiteral("Sign in through Antigravity, then scan for saved accounts.")
            : QStringLiteral("Sign in with ChatGPT or import an existing Codex sign-in file."));
        m_emptyAccountLabels[i]->setWordWrap(true);
        profiles->addWidget(m_emptyAccountLabels[i]);
    }
    addFolder(codex, QStringLiteral("Codex profiles"), DefaultPaths::codexProfilesRootDir());
    addFolder(claude, QStringLiteral("Claude Code profiles"), DefaultPaths::claudeProfilesRootDir());
    for (auto *page : {gemini, codex, claude}) {
        page->addStretch();
    }

    auto *trackers = addPage(QStringLiteral("Reset trackers"),
                             QStringLiteral("Show public reset announcements on the dashboard. These are separate from your account quota countdowns."));
    m_resetTrackersEntry = navigation->item(navigation->count() - 1);
    for (size_t i = 0; i < ResetTrackers::sources.size(); ++i) {
        const auto &source = ResetTrackers::sources[i];
        auto *form = addForm(addSection(trackers, source.label));
        auto *enabled = new QCheckBox(QStringLiteral("Show %1 reset tracker").arg(source.label));
        auto *url = new QLineEdit;
        url->setAccessibleName(QStringLiteral("%1 custom API URL").arg(source.label));
        url->setPlaceholderText(source.endpoint.toString());
        url->setClearButtonEnabled(true);
        url->setEnabled(false);
        connect(enabled, &QCheckBox::toggled, url, &QWidget::setEnabled);
        m_resetTrackerEnabled[i] = enabled;
        m_resetTrackerUrl[i] = url;
        form->addRow(enabled);
        form->addRow(QStringLiteral("Custom API URL"), url);
    }
    auto *trackerHint = new QLabel(QStringLiteral("Leave the URL blank to use the built-in tracker. A custom API must return JSON with lastResetAt or nextResetAt in ISO 8601 format, including a time zone."));
    trackerHint->setWordWrap(true);
    trackers->addWidget(trackerHint);
    trackers->addStretch();

    auto *remote = addPage(QStringLiteral("Remote SSH"),
                           QStringLiteral("Check Antigravity quota in VS Code Remote SSH workspaces using your existing SSH keys."));
    auto *ssh = addSection(remote, QStringLiteral("VS Code Remote SSH"));
    auto *sshForm = addForm(ssh);
    m_remoteSshAutoCheckBox = new QCheckBox(QStringLiteral("Detect active Remote SSH sessions"));
    sshForm->addRow(m_remoteSshAutoCheckBox);
    m_remoteSshHostsEdit = new QLineEdit;
    m_remoteSshHostsEdit->setPlaceholderText(QStringLiteral("user@server, other-host"));
    m_remoteSshHostsEdit->setToolTip(QStringLiteral("Enter comma-separated SSH hosts or aliases. Save before checking newly added hosts."));
    sshForm->addRow(QStringLiteral("Additional hosts"), m_remoteSshHostsEdit);
    auto *checkSsh = new QPushButton(QStringLiteral("Check saved connections"));
    connect(checkSsh, &QPushButton::clicked, this, &ProfileSettingsDialog::checkRemoteSshRequested);
    ssh->addWidget(checkSsh, 0, Qt::AlignLeft);
    m_remoteSshStatusLabel = new QLabel(QStringLiteral("No SSH connections checked yet."));
    m_remoteSshStatusLabel->setWordWrap(true);
    ssh->addWidget(m_remoteSshStatusLabel);
    m_remoteSshStatusTree = new QTreeWidget;
    m_remoteSshStatusTree->setObjectName(QStringLiteral("RemoteSshStatus"));
    m_remoteSshStatusTree->setAccessibleName(QStringLiteral("Remote SSH connection results"));
    m_remoteSshStatusTree->setHeaderLabels({QStringLiteral("Host"), QStringLiteral("Status"), QStringLiteral("Last checked")});
    m_remoteSshStatusTree->setRootIsDecorated(false);
    m_remoteSshStatusTree->setMinimumHeight(115);
    m_remoteSshStatusTree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_remoteSshStatusTree->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_remoteSshStatusTree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_remoteSshStatusTree->hide();
    ssh->addWidget(m_remoteSshStatusTree);
    remote->addStretch();

    auto *about = addPage(QStringLiteral("About"),
                         QStringLiteral("Switch accounts and check usage limits for Codex, Gemini, and Claude Code from your system tray."));
    auto *project = addSection(about, QStringLiteral("Project"));
    project->addWidget(new QLabel(QStringLiteral("Universal Agent Switcher %1").arg(QStringLiteral(UNIVERSAL_AGENT_VERSION))));
    const QString repository = QStringLiteral(UNIVERSAL_AGENT_REPOSITORY);
    for (const auto &[name, path] : {
            std::pair{QStringLiteral("GitHub repository"), QString()},
            std::pair{QStringLiteral("Star on GitHub"), QStringLiteral("/stargazers")},
            std::pair{QStringLiteral("Report an issue"), QStringLiteral("/issues/new")},
            std::pair{QStringLiteral("MIT license"), QStringLiteral("/blob/main/LICENSE")}}) {
        auto *link = new QPushButton(name);
        connect(link, &QPushButton::clicked, this, [url = QUrl(repository + path)]() { QDesktopServices::openUrl(url); });
        project->addWidget(link, 0, Qt::AlignLeft);
    }
    about->addStretch();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    auto *save = buttons->button(QDialogButtonBox::Save);
    save->setStyleSheet(QStringLiteral(
        "QPushButton { background: #2563EB; border-color: #60A5FA; font-weight: 650; }"
        "QPushButton:hover { background: #1D4ED8; }"
    ));
    save->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, this, &ProfileSettingsDialog::saveAndClose);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    outer->addWidget(buttons);
    navigation->setCurrentRow(0);
}

void ProfileSettingsDialog::addAccountRow(const ProfileSnapshot *snapshot)
{
    const bool isCodex = snapshot && snapshot->isCodex();
    const size_t providerIndex = isCodex ? 1 : 0;
    auto *layout = m_rowsLayouts[providerIndex];
    auto *rowCard = new QFrame(layout->parentWidget());
    rowCard->setObjectName(QStringLiteral("ProfileRowCard"));
    rowCard->setStyleSheet(QStringLiteral(
        "QFrame#ProfileRowCard { background: #1B2230; border: 1px solid #334155; border-radius: 8px; }"
        "QFrame#ProfileRowCard QLabel { border: none; background: transparent; }"));
    auto *cardLayout = new QVBoxLayout(rowCard);
    cardLayout->setContentsMargins(12, 10, 12, 10);
    cardLayout->setSpacing(8);

    auto item = std::make_unique<ProfileRowItem>();
    item->containerWidget = rowCard;
    if (snapshot) {
        item->originalEmail = snapshot->accountEmail;
        item->provider = isCodex ? QStringLiteral("codex") : QStringLiteral("gemini");
        item->providerAccountId = snapshot->providerAccountId;
    }
    const auto initialLabel = snapshot ? snapshot->label : QStringLiteral("New Gemini account");
    auto *header = new QHBoxLayout;
    auto *identity = new QVBoxLayout;
    identity->setSpacing(3);
    auto *cardTitle = new QLabel(initialLabel, rowCard);
    cardTitle->setTextFormat(Qt::PlainText);
    cardTitle->setWordWrap(true);
    cardTitle->setStyleSheet(QStringLiteral("font-weight: 700; font-size: 14px;"));
    identity->addWidget(cardTitle);
    auto *cardEmail = new QLabel(rowCard);
    cardEmail->setTextFormat(Qt::PlainText);
    cardEmail->setWordWrap(true);
    cardEmail->setStyleSheet(QStringLiteral("color: #A6B3C8; font-size: 11px;"));
    identity->addWidget(cardEmail);
#ifdef Q_OS_WIN
    if (!isCodex) {
        item->signInStatus = new QLabel(rowCard);
        item->signInStatus->setWordWrap(true);
        identity->addWidget(item->signInStatus);
    }
#endif
    header->addLayout(identity, 1);
    auto *details = new QToolButton(rowCard);
    details->setText(QStringLiteral("Edit"));
    details->setCheckable(true);
    header->addWidget(details);
    cardLayout->addLayout(header);

    auto *form = new QWidget(rowCard);
    auto *formLayout = new QFormLayout(form);
    formLayout->setContentsMargins(0, 4, 0, 0);
    formLayout->setRowWrapPolicy(QFormLayout::WrapLongRows);
    formLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    formLayout->setSpacing(8);
    cardLayout->addWidget(form);
    connect(details, &QToolButton::toggled, form, &QWidget::setVisible);
    connect(details, &QToolButton::toggled, details, [details](bool expanded) {
        details->setText(expanded ? QStringLiteral("Done editing") : QStringLiteral("Edit"));
    });
    details->setChecked(!snapshot);
    form->setVisible(!snapshot);

    item->labelEdit = new QLineEdit(rowCard);
    item->labelEdit->setText(initialLabel);
    connect(item->labelEdit, &QLineEdit::textChanged, cardTitle, &QLabel::setText);
    formLayout->addRow(QStringLiteral("Profile label:"), item->labelEdit);

    item->emailEdit = new QLineEdit(rowCard);
    if (snapshot) {
        item->emailEdit->setReadOnly(snapshot->hasAntigravitySignIn());
        item->emailEdit->setText(snapshot->hasAntigravitySignIn() ? snapshot->accountEmail :
                                 (isCodex ? snapshot->displayEmail : snapshot->visibleEmail()));
    }
    const auto updateEmail = [cardEmail, cardTitle, isCodex](const QString &email) {
        cardEmail->setText(email);
        cardEmail->setVisible(!email.isEmpty() && email != cardTitle->text());
        if (email.isEmpty() && isCodex) {
            cardEmail->setText(QStringLiteral("Email unavailable"));
            cardEmail->show();
        }
    };
    connect(item->emailEdit, &QLineEdit::textChanged, cardEmail, updateEmail);
    connect(item->labelEdit, &QLineEdit::textChanged, cardEmail, [edit = item->emailEdit, updateEmail] {
        updateEmail(edit->text());
    });
    updateEmail(item->emailEdit->text());
    formLayout->addRow(QStringLiteral("Account email:"), item->emailEdit);

    item->tierCombo = new QComboBox(rowCard);
    disableScrollWheelUnlessFocused(item->tierCombo, rowCard);
    item->tierCombo->addItem(QStringLiteral("Auto-detect"), QStringLiteral("auto"));
    item->tierCombo->addItem(QStringLiteral("Free"), QStringLiteral("free"));
    item->tierCombo->addItem(QStringLiteral("Plus"), QStringLiteral("plus"));
    item->tierCombo->addItem(QStringLiteral("Pro"), QStringLiteral("pro"));
    item->tierCombo->addItem(QStringLiteral("Max"), QStringLiteral("max"));
    item->tierCombo->addItem(QStringLiteral("Team"), QStringLiteral("team"));
    item->tierCombo->addItem(QStringLiteral("Business"), QStringLiteral("business"));
    item->tierCombo->addItem(QStringLiteral("Enterprise"), QStringLiteral("enterprise"));
    item->tierCombo->addItem(QStringLiteral("K12"), QStringLiteral("k12"));
    item->tierCombo->addItem(QStringLiteral("Ultra"), QStringLiteral("ultra"));
    if (snapshot) {
        const int tierIdx = item->tierCombo->findData(snapshot->accountTier.trimmed().toLower());
        item->tierCombo->setCurrentIndex(tierIdx >= 0 ? tierIdx : 0);
    }
    formLayout->addRow(QStringLiteral("Account plan:"), item->tierCombo);

    auto *agLayout = new QHBoxLayout();
    item->agDirEdit = new QLineEdit(rowCard);
    if (snapshot) {
        item->agDirEdit->setText(snapshot->agUserDir);
    }
    auto *browse = new QPushButton(QStringLiteral("Browse…"), rowCard);
    connect(browse, &QPushButton::clicked, this, [this, edit = item->agDirEdit]() { browseAgDir(edit); });
    agLayout->addWidget(item->agDirEdit, 1);
    agLayout->addWidget(browse);
    formLayout->addRow(isCodex ? QStringLiteral("Saved sign-in folder") : QStringLiteral("Antigravity profile folder"), agLayout);

    if (!isCodex) {
        auto *cliLayout = new QHBoxLayout();
        item->cliHomeEdit = new QLineEdit(rowCard);
        if (snapshot) {
            item->cliHomeEdit->setText(snapshot->geminiCliHome);
        }
        auto *cliBrowseBtn = new QPushButton(QStringLiteral("Browse..."), rowCard);
        cliBrowseBtn->setStyleSheet(QStringLiteral("background-color: #334155; padding: 5px 10px; font-size: 11px;"));
        connect(cliBrowseBtn, &QPushButton::clicked, this, [this, edit = item->cliHomeEdit]() { browseCliHome(edit); });
        cliLayout->addWidget(item->cliHomeEdit);
        cliLayout->addWidget(cliBrowseBtn);
        formLayout->addRow(QStringLiteral("Gemini CLI home"), cliLayout);

        item->capSpinBox = new QSpinBox(rowCard);
        disableScrollWheelUnlessFocused(item->capSpinBox, rowCard);
        item->capSpinBox->setRange(100, 50000);
        item->capSpinBox->setSingleStep(100);
        item->capSpinBox->setValue(snapshot ? snapshot->cliDailyCap : 1500);
        formLayout->addRow(QStringLiteral("Gemini CLI daily request limit"), item->capSpinBox);

        QComboBox *tierBoxPtr = item->tierCombo;
        QSpinBox *capSpinPtr = item->capSpinBox;
        connect(tierBoxPtr, &QComboBox::currentIndexChanged, this, [tierBoxPtr, capSpinPtr]() {
            const QString selectedTier = tierBoxPtr->currentData().toString();
            if (selectedTier == QStringLiteral("auto")) {
                return;
            }
            const int currentCap = capSpinPtr->value();
            if (currentCap == 1000 || currentCap == 1500 || currentCap == 2000) {
                capSpinPtr->setValue(QuotaStore::default_cli_cap_for_tier(selectedTier));
            }
        });
    }

    auto *editActions = new QHBoxLayout;
    auto *useDefaults = new QPushButton(QStringLiteral("Use default folders"), form);
    auto *remove = new QPushButton(QStringLiteral("Remove account"), form);
    editActions->addWidget(useDefaults);
    editActions->addStretch();
    editActions->addWidget(remove);
    formLayout->addRow(editActions);

    ProfileRowItem *rawItem = item.get();
    const auto markEdited = [rawItem]() { rawItem->edited = true; };
    for (auto *edit : {item->labelEdit, item->emailEdit, item->agDirEdit, item->cliHomeEdit}) {
        if (edit) {
            connect(edit, &QLineEdit::textChanged, rowCard, markEdited);
        }
    }
    connect(item->tierCombo, &QComboBox::currentIndexChanged, rowCard, markEdited);
    if (item->capSpinBox) {
        connect(item->capSpinBox, &QSpinBox::valueChanged, rowCard, markEdited);
    }
    connect(useDefaults, &QPushButton::clicked, this, [this, rawItem] { useDefaultPaths(rawItem); });
    connect(remove, &QPushButton::clicked, this, [this, rawItem] { removeRow(rawItem); });
    m_rows.push_back(std::move(item));
    layout->addWidget(rowCard);
    updateAccountPlaceholders();
}

void ProfileSettingsDialog::useDefaultPaths(ProfileRowItem *row)
{
    if (row->provider == QStringLiteral("codex")) {
        row->agDirEdit->setText(row->agDirEdit->placeholderText());
    } else {
        int index = 0;
        for (const auto &candidate : m_rows) {
            if (candidate.get() == row) {
                break;
            }
            if (candidate->provider == QStringLiteral("gemini")) {
                ++index;
            }
        }
        row->agDirEdit->setText(DefaultPaths::defaultAgDir(index));
        row->cliHomeEdit->setText(DefaultPaths::defaultCliHome(index));
    }
}

void ProfileSettingsDialog::updateAccountPlaceholders()
{
    std::array<int, 2> count{};
    int saved = 0;
    for (const auto &row : m_rows) {
        if (row->signInStatus) {
            const bool linked = row->providerAccountId.startsWith(QStringLiteral("antigravity:"));
            saved += linked;
            row->signInStatus->setText(linked ? QStringLiteral("Antigravity sign-in saved")
                                              : QStringLiteral("No saved Antigravity sign-in"));
        }
        const bool codex = row->provider == QStringLiteral("codex");
        const auto index = count[codex]++;
        row->agDirEdit->setPlaceholderText(codex
            ? (row->providerAccountId.isEmpty() ? DefaultPaths::defaultCodexDir(index)
                                               : CodexParser::profileDirectory(row->originalEmail))
            : DefaultPaths::placeholderAgDir(index));
        if (row->cliHomeEdit) {
            row->cliHomeEdit->setPlaceholderText(DefaultPaths::placeholderCliHome(index));
        }
    }
    if (m_savedSignInSummary) {
        auto summary = count[0] ? QStringLiteral("Gemini profiles with a saved sign-in · %1 of %2").arg(saved).arg(count[0])
                                : QStringLiteral("No Antigravity sign-ins saved yet.");
        if (!saved || saved < count[0]) {
            summary += QStringLiteral("\nUnder Accounts → Gemini, choose Save current Antigravity sign-in for each account.");
        }
        m_savedSignInSummary->setText(summary);
    }
    for (size_t i = 0; i < count.size(); ++i) {
        m_emptyAccountLabels[i]->setVisible(count[i] == 0);
    }
}

void ProfileSettingsDialog::removeRow(ProfileRowItem *target)
{
    const auto it = std::find_if(m_rows.begin(), m_rows.end(), [target](const auto &row) { return row.get() == target; });
    if (it == m_rows.end()) {
        return;
    }
    if (!target->originalEmail.isEmpty()) {
        if (QMessageBox::question(this, QStringLiteral("Remove account"),
            QStringLiteral("Remove %1 when you save these settings?").arg(target->labelEdit->text())) != QMessageBox::Yes) {
            return;
        }
        m_deletedProfiles.push_back({target->originalEmail, target->provider, target->providerAccountId});
    }
    auto *card = target->containerWidget;
    for (auto *child : card->findChildren<QWidget *>()) {
        child->disconnect();
    }
    card->hide();
    card->deleteLater();
    m_rows.erase(it);
    updateAccountPlaceholders();
}

void ProfileSettingsDialog::scanFolders()
{
    if (!m_store) {
        return;
    }
    const int added = m_store->auto_discover_profiles();

    syncAccountRows();
    if (added > 0) {
        emit accountsDiscovered();
    }
    if (m_scanStatusLabel) {
        if (added > 0) {
            m_scanStatusLabel->setText(
                QStringLiteral("Added %1 saved profile(s).").arg(added)
            );
            m_scanStatusLabel->setStyleSheet(QStringLiteral("font-size: 11px; padding: 2px 4px; color: #34D399; font-weight: 600;"));
        } else {
            m_scanStatusLabel->setText(
                QStringLiteral("No new saved profile folders found.")
            );
            m_scanStatusLabel->setStyleSheet(QStringLiteral("font-size: 11px; padding: 2px 4px; color: #F59E0B;"));
        }
        m_scanStatusLabel->show();
    }
}

void ProfileSettingsDialog::reloadFromStore()
{
    loadProfiles();
    m_claudeAccounts->reloadAccounts();
    loadPreferences();
}

void ProfileSettingsDialog::setRemoteSshStatuses(const std::vector<RemoteSshHostStatus> &statuses)
{
    m_remoteSshStatusTree->clear();
    const QLocale locale;
    for (const auto &host : statuses) {
        const auto checked = QDateTime::fromSecsSinceEpoch(host.updatedEpoch, Qt::UTC).toLocalTime();
        const auto message = host.message.isEmpty() ? QStringLiteral("Unknown") : host.message;
        auto *row = new QTreeWidgetItem(m_remoteSshStatusTree,
            {host.host, message, locale.toString(checked, QLocale::ShortFormat)});
        row->setToolTip(1, message);
    }
    m_remoteSshStatusLabel->setVisible(statuses.empty());
    m_remoteSshStatusTree->setVisible(!statuses.empty());
}

bool ProfileSettingsDialog::remoteSshAutoDetectChecked() const
{
    return m_remoteSshAutoCheckBox ? m_remoteSshAutoCheckBox->isChecked() : true;
}

QString ProfileSettingsDialog::remoteSshHostsText() const
{
    return m_remoteSshHostsEdit ? m_remoteSshHostsEdit->text().trimmed() : QString();
}

void ProfileSettingsDialog::setRemoteSshSettings(bool autoDetect, const QString &hosts)
{
    if (m_remoteSshAutoCheckBox) {
        m_remoteSshAutoCheckBox->setChecked(autoDetect);
    }
    if (m_remoteSshHostsEdit) {
        m_remoteSshHostsEdit->setText(hosts);
    }
}

bool ProfileSettingsDialog::chromaThemeChecked() const
{
    return WidgetThemes::paletteForId(selectedThemeId()).animatedBorder;
}

QString ProfileSettingsDialog::selectedThemeId() const
{
    if (m_themeCombo) {
        return WidgetThemes::normalizeId(m_themeCombo->currentData().toString());
    }
    return WidgetThemes::defaultThemeId();
}

void ProfileSettingsDialog::setSelectedThemeId(const QString &themeId)
{
    if (!m_themeCombo) {
        return;
    }
    const QString norm = WidgetThemes::normalizeId(themeId);
    const int idx = m_themeCombo->findData(norm);
    if (idx >= 0) {
        m_themeCombo->setCurrentIndex(idx);
    }
}

bool ProfileSettingsDialog::edgeSnapChecked() const
{
    return m_edgeSnapCheckBox ? m_edgeSnapCheckBox->isChecked() : true;
}

int ProfileSettingsDialog::unfocusedOpacityValue() const
{
    return m_unfocusedOpacitySlider ? m_unfocusedOpacitySlider->value() : 55;
}

void ProfileSettingsDialog::setAppearanceSettings(bool chromaEnabled, bool edgeSnapEnabled, int unfocusedOpacityPercent)
{
    setAppearanceSettings(
        chromaEnabled ? QStringLiteral("chroma") : QStringLiteral("slate"),
        edgeSnapEnabled,
        unfocusedOpacityPercent
    );
}

void ProfileSettingsDialog::setAppearanceSettings(const QString &themeId, bool edgeSnapEnabled, int unfocusedOpacityPercent)
{
    setSelectedThemeId(themeId);
    if (m_edgeSnapCheckBox) {
        m_edgeSnapCheckBox->setChecked(edgeSnapEnabled);
    }
    if (m_unfocusedOpacitySlider) {
        m_unfocusedOpacitySlider->setValue(std::clamp(unfocusedOpacityPercent, 25, 100));
    }
}

void ProfileSettingsDialog::loadProfiles()
{
    for (auto &row : m_rows) {
        delete row->containerWidget;
    }
    m_rows.clear();
    m_deletedProfiles.clear();
    syncAccountRows();
}

void ProfileSettingsDialog::syncAccountRows()
{
    if (m_store) {
        const auto snapshots = m_store->load_snapshots();
        std::erase_if(m_rows, [&snapshots](const auto &row) {
            if (row->originalEmail.isEmpty() || std::any_of(snapshots.begin(), snapshots.end(), [&](const auto &snapshot) {
                    return !snapshot.isClaude() &&
                           row->originalEmail.compare(snapshot.accountEmail, Qt::CaseInsensitive) == 0;
                })) {
                return false;
            }
            delete row->containerWidget;
            return true;
        });
        for (const auto &snapshot : snapshots) {
            if (snapshot.isClaude()) {
                continue;
            }
            const auto matches = [&snapshot](const QString &key) {
                return key.compare(snapshot.accountEmail, Qt::CaseInsensitive) == 0;
            };
            const bool alreadyListed = std::any_of(m_rows.begin(), m_rows.end(), [&](const auto &row) {
                if (!matches(row->originalEmail)) {
                    return false;
                }
                row->providerAccountId = snapshot.providerAccountId;
                if (snapshot.hasAntigravitySignIn()) {
                    const QSignalBlocker blocker(row->emailEdit);
                    row->emailEdit->setText(snapshot.accountEmail);
                    row->emailEdit->setReadOnly(true);
                }
                return true;
            });
            const bool pendingRemoval = std::any_of(m_deletedProfiles.begin(), m_deletedProfiles.end(), [&](const auto &row) {
                return matches(row.key);
            });
            if (!alreadyListed && !pendingRemoval) {
                addAccountRow(&snapshot);
            }
        }
    }
    if (m_claudeAccounts) {
        m_claudeAccounts->reloadAccounts();
    }
    updateAccountPlaceholders();
}

void ProfileSettingsDialog::loadPreferences()
{
    if (!m_store) {
        return;
    }
    const auto preferences = QuotaPreferences::load(*m_store);
    m_autoSwitchCodex->setChecked(preferences.autoSwitchCodex);
    m_restartOnAutoSwitch->setEnabled(preferences.autoSwitchCodex);
    m_restartOnAutoSwitch->setChecked(preferences.restartOnAutoSwitch);
    m_autoResetCodex->setChecked(preferences.autoResetCodex);
    m_restartCodexDesktop->setChecked(preferences.restartCodexDesktop);
    m_forceRestartCodexDesktop->setEnabled(preferences.restartCodexDesktop);
    m_forceRestartCodexDesktop->setChecked(preferences.forceRestartCodexDesktop);
    m_switchPercent->setEnabled(preferences.autoSwitchCodex);
    m_switchPercent->setValue(preferences.switchPercent);
#ifdef Q_OS_WIN
    m_refreshSavedAntigravity->setChecked(preferences.refreshSavedAntigravity);
    m_autoSwitchAntigravity->setChecked(preferences.autoSwitchAntigravity);
    m_antigravitySwitchPercent->setEnabled(preferences.autoSwitchAntigravity);
    m_antigravitySwitchPercent->setValue(preferences.antigravitySwitchPercent);
#endif
    m_refreshSeconds->setValue(preferences.refreshSeconds);
    const auto resetPreferences = ResetTrackers::load(*m_store);
    for (size_t i = 0; i < resetPreferences.size(); ++i) {
        m_resetTrackerEnabled[i]->setChecked(resetPreferences[i].enabled);
        m_resetTrackerUrl[i]->setText(resetPreferences[i].customUrl);
    }
    QString preferredSurface;
    m_store->get_setting(QStringLiteral("preferred_surface"), preferredSurface);
    const auto defaultSurface = IdeLauncher::defaultPreferredSurface();
    const auto parsedSurface = IdeLauncher::surfaceFromSetting(preferredSurface, defaultSurface);
    const auto surface = !IdeLauncher::findExecutableForSurface(parsedSurface).isEmpty()
        ? parsedSurface
        : defaultSurface;
    m_preferredSurfaceCombo->setCurrentIndex(m_preferredSurfaceCombo->findData(IdeLauncher::surfaceToSetting(surface)));

    QString value;
    const auto codex = IdeLauncher::installedCodexStartupSurface();
    m_startCodexCheckBox->setVisible(codex.has_value());
    if (codex) {
        m_startCodexCheckBox->setToolTip(IdeLauncher::codexSurfaceDisplayName(*codex));
    }
    m_startCodexCheckBox->setChecked(m_store->get_setting(IdeLauncher::codexStartupKey, value) && value == QStringLiteral("1"));
    m_startClaudeCheckBox->setVisible(!IdeLauncher::findClaudeCliExecutable().isEmpty());
    m_startClaudeCheckBox->setChecked(m_store->get_setting(IdeLauncher::claudeStartupKey, value) && value == QStringLiteral("1"));
    m_pinnedCheckBox->setChecked(!m_store->get_setting(QStringLiteral("widget_pinned"), value) || value == QStringLiteral("1"));
    m_compactCheckBox->setChecked(m_store->get_setting(QStringLiteral("widget_collapsed"), value) && value == QStringLiteral("1"));
    m_startHiddenCheckBox->setChecked(m_store->get_setting(QStringLiteral("widget_start_hidden"), value) && value == QStringLiteral("1"));
    const int view = m_store->get_setting(QStringLiteral("widget_provider_filter"), value)
        ? m_dashboardViewCombo->findData(value.trimmed().toLower()) : -1;
    m_dashboardViewCombo->setCurrentIndex(std::max(0, view));
    m_positionCombo->setCurrentIndex(0);

    if (m_themeCombo) {
        QString themeVal;
        const bool hasTheme = m_store->get_setting(QStringLiteral("widget_theme"), themeVal);
        setSelectedThemeId(hasTheme ? themeVal : WidgetThemes::defaultThemeId());
    }

    if (m_edgeSnapCheckBox) {
        QString snapVal;
        const bool hasSnap = m_store->get_setting(QStringLiteral("widget_edge_snap"), snapVal);
        m_edgeSnapCheckBox->setChecked(!hasSnap || snapVal != QStringLiteral("0"));
    }

    if (m_unfocusedOpacitySlider) {
        QString opVal;
        int pct = 55;
        if (m_store->get_setting(QStringLiteral("widget_unfocused_opacity"), opVal)) {
            bool ok = false;
            const int parsed = opVal.toInt(&ok);
            if (ok) {
                pct = std::clamp(parsed, 25, 100);
            }
        }
        m_unfocusedOpacitySlider->setValue(pct);
        if (m_unfocusedOpacityValueLabel) {
            m_unfocusedOpacityValueLabel->setText(QStringLiteral("%1%").arg(pct));
        }
    }

    QString autoSshVal;
    if (m_remoteSshAutoCheckBox) {
        const bool hasVal = m_store->get_setting(QStringLiteral("remote_ssh_auto_detect"), autoSshVal);
        m_remoteSshAutoCheckBox->setChecked(!hasVal || autoSshVal != QStringLiteral("0"));
    }

    QString sshHostsVal;
    if (m_remoteSshHostsEdit) {
        m_store->get_setting(QStringLiteral("remote_ssh_hosts"), sshHostsVal);
        m_remoteSshHostsEdit->setText(sshHostsVal);
    }

    if (m_autostartCheckBox) {
        m_autostartCheckBox->setChecked(AutostartManager::is_enabled());
    }
}

void ProfileSettingsDialog::saveAndClose()
{
    ResetTrackers::Preferences resetPreferences;
    for (size_t i = 0; i < resetPreferences.size(); ++i) {
        auto &preference = resetPreferences[i];
        preference = {m_resetTrackerEnabled[i]->isChecked(), m_resetTrackerUrl[i]->text().trimmed()};
        if (preference.enabled && !preference.customUrl.isEmpty()
            && ResetTrackers::parseEndpoint(preference.customUrl).isEmpty()) {
            m_resetTrackersEntry->listWidget()->setCurrentItem(m_resetTrackersEntry);
            QMessageBox::warning(this, QStringLiteral("Reset trackers"),
                                 QStringLiteral("Enter a valid HTTP or HTTPS URL for %1 without a username, password, or fragment.")
                                     .arg(ResetTrackers::sources[i].label));
            m_resetTrackerUrl[i]->setFocus();
            return;
        }
    }

    std::vector<std::pair<ProfileRowItem *, ProfileConfig>> edits;
    QSet<QString> accountKeys;
    for (const auto &row : m_rows) {
        if (!row->edited && !row->originalEmail.isEmpty()) {
            accountKeys.insert(row->originalEmail.toLower());
        }
    }
    for (size_t i = 0; i < m_rows.size(); ++i) {
        const auto &row = m_rows[i];
        if (!row->edited) {
            continue;
        }

        ProfileConfig profile;
        profile.displayEmail = row->emailEdit->text().trimmed();
        profile.label = row->labelEdit->text().trimmed();
        const bool isCodex = row->provider == QStringLiteral("codex");
        if (profile.label.isEmpty() || (!isCodex && profile.displayEmail.isEmpty())) {
            QMessageBox::warning(this, QStringLiteral("Settings"), QStringLiteral("Enter an email and label for each edited account."));
            return;
        }
        profile.provider = row->provider;
        profile.accountEmail = isCodex ? row->originalEmail : profile.displayEmail;
        const auto foldedKey = profile.accountEmail.toLower();
        if (accountKeys.contains(foldedKey)) {
            QMessageBox::warning(this, QStringLiteral("Settings"), QStringLiteral("That account is already listed."));
            return;
        }
        accountKeys.insert(foldedKey);
        profile.agUserDir = row->agDirEdit->text().trimmed();
        if (!isCodex) {
            profile.geminiCliHome = row->cliHomeEdit->text().trimmed();
            profile.cliDailyCap = row->capSpinBox->value();
        }
        profile.sortOrder = static_cast<int>(i);
        profile.accountTier = row->tierCombo->currentData().toString();
        edits.emplace_back(row.get(), std::move(profile));
    }

    const bool wasAutoStart = m_autostartCheckBox && AutostartManager::is_enabled();
    const bool changeAutoStart = m_autostartCheckBox && m_autostartCheckBox->isChecked() != wasAutoStart;
    if (changeAutoStart && !AutostartManager::set_enabled(m_autostartCheckBox->isChecked())) {
        QMessageBox::warning(this, QStringLiteral("Settings"), QStringLiteral("Could not update Windows startup."));
        return;
    }

    if (m_store) {
        auto quota = QuotaPreferences::load(*m_store);
        quota.autoSwitchCodex = m_autoSwitchCodex->isChecked();
        quota.switchPercent = m_switchPercent->value();
        quota.refreshSeconds = m_refreshSeconds->value();
        quota.autoResetCodex = m_autoResetCodex->isChecked();
        quota.restartCodexDesktop = m_restartCodexDesktop->isChecked();
        quota.forceRestartCodexDesktop = m_forceRestartCodexDesktop->isChecked();
        quota.restartOnAutoSwitch = m_restartOnAutoSwitch->isChecked();
#ifdef Q_OS_WIN
        quota.refreshSavedAntigravity = m_refreshSavedAntigravity->isChecked();
        quota.autoSwitchAntigravity = m_autoSwitchAntigravity->isChecked();
        quota.antigravitySwitchPercent = m_antigravitySwitchPercent->value();
#endif
        const auto flag = [](const QCheckBox *checkbox) {
            return checkbox->isChecked() ? QStringLiteral("1") : QStringLiteral("0");
        };
        if (!m_store->set_settings({
                {QStringLiteral("quota_preferences"), quota.serialized()},
                {ResetTrackers::settingsKey, ResetTrackers::serialize(resetPreferences)},
                {QStringLiteral("preferred_surface"), m_preferredSurfaceCombo->currentData().toString()},
                {IdeLauncher::codexStartupKey, flag(m_startCodexCheckBox)},
                {IdeLauncher::claudeStartupKey, flag(m_startClaudeCheckBox)},
                {QStringLiteral("widget_pinned"), flag(m_pinnedCheckBox)},
                {QStringLiteral("widget_collapsed"), flag(m_compactCheckBox)},
                {QStringLiteral("widget_start_hidden"), flag(m_startHiddenCheckBox)},
                {QStringLiteral("widget_provider_filter"), m_dashboardViewCombo->currentData().toString()},
                {QStringLiteral("widget_theme"), selectedThemeId()},
                {QStringLiteral("widget_edge_snap"), flag(m_edgeSnapCheckBox)},
                {QStringLiteral("widget_unfocused_opacity"), QString::number(m_unfocusedOpacitySlider->value())},
                {QStringLiteral("remote_ssh_auto_detect"), flag(m_remoteSshAutoCheckBox)},
                {QStringLiteral("remote_ssh_hosts"), m_remoteSshHostsEdit->text().trimmed()}
            })) {
            if (changeAutoStart) {
                AutostartManager::set_enabled(wasAutoStart);
            }
            QMessageBox::warning(this, QStringLiteral("Settings"), QStringLiteral("Could not save your settings."));
            return;
        }

        while (!m_deletedProfiles.empty()) {
            const auto &deleted = m_deletedProfiles.back();
            const bool isCodex = deleted.provider == QStringLiteral("codex") ||
                                 deleted.key.startsWith(QStringLiteral("codex:"), Qt::CaseInsensitive);
            const bool removed = isCodex
                ? m_store->dismiss_codex_account(deleted.key, deleted.providerAccountId) && m_store->delete_profile(deleted.key)
                : AntigravitySwitcher::removeProfile(*m_store, deleted.key);
            if (!removed) {
                QMessageBox::warning(this, QStringLiteral("Settings"), QStringLiteral("Could not remove the account. Try saving again."));
                return;
            }
            if (isCodex) {
                CodexUsageClient::removeCachedProfileDir(deleted.key);
            }
            m_deletedProfiles.pop_back();
        }

        for (auto &[row, profile] : edits) {
            const bool saved = row->originalEmail.isEmpty() ? m_store->add_profile(profile)
                : m_store->update_profile(row->originalEmail, profile);
            if (!saved) {
                QMessageBox::warning(this, QStringLiteral("Settings"),
                                     QStringLiteral("Could not save %1. Check for a duplicate account and try again.").arg(profile.label));
                return;
            }
            row->originalEmail = profile.accountEmail;
            row->edited = false;
        }
    }

    emit profilesUpdated();
    if (m_positionCombo->currentIndex() == 1) {
        emit resetDashboardPositionRequested();
    } else if (m_positionCombo->currentData().isValid()) {
        emit dashboardPositionRequested(static_cast<Qt::Corner>(m_positionCombo->currentData().toInt()));
    }
    accept();
}

void ProfileSettingsDialog::browseAgDir(QLineEdit *targetEdit)
{
    if (targetEdit) {
        const QString dir = QFileDialog::getExistingDirectory(
            this,
            QStringLiteral("Select User Data Folder"),
            targetEdit->text()
        );
        if (!dir.isEmpty()) {
            targetEdit->setText(dir);
        }
    }
}

void ProfileSettingsDialog::browseCliHome(QLineEdit *targetEdit)
{
    if (targetEdit) {
        const QString dir = QFileDialog::getExistingDirectory(
            this,
            QStringLiteral("Select CLI Home Folder"),
            targetEdit->text()
        );
        if (!dir.isEmpty()) {
            targetEdit->setText(dir);
        }
    }
}
