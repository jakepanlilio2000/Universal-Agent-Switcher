#include "ui/settings/ProfileSettingsDialog.hpp"
#include "ui/dashboard/ThemePalette.hpp"
#include "collectors/codex/CodexUsageClient.hpp"
#include "collectors/gemini/AntigravityPoller.hpp"
#include "core/AutostartManager.hpp"
#include "core/IdeLauncher.hpp"
#include "core/QuotaPreferences.hpp"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QFileDialog>
#include <QFrame>
#include <QEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QMessageBox>
#include <QDialogButtonBox>
#include <QListWidget>
#include <QLocale>
#include <QSet>
#include <QStackedWidget>
#include <QHeaderView>
#include <QTreeWidget>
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
    m_switchPercent = new QSpinBox;
    m_switchPercent->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_switchPercent->setRange(0, QuotaPreferences::maxSwitchPercent);
    m_switchPercent->setSuffix(QStringLiteral("%"));
    disableScrollWheelUnlessFocused(m_switchPercent, this);
    connect(m_autoSwitchCodex, &QCheckBox::toggled, m_switchPercent, &QWidget::setEnabled);
    quotaForm->addRow(QStringLiteral("Switch at or below this quota remaining"), m_switchPercent);
    auto *quotaHint = new QLabel(QStringLiteral("A switch changes the account used by new Codex sessions."));
    quotaHint->setWordWrap(true);
    quota->addWidget(quotaHint);
    m_autoResetCodex = new QCheckBox(QStringLiteral("Automatically redeem a free Codex reset"));
    quota->addWidget(m_autoResetCodex);
    auto *resetHint = new QLabel(QStringLiteral("Uses one reset granted today when both the 5-hour and weekly quotas "
                                               "are spent on the active eligible account. Requires a recent Codex CLI."));
    resetHint->setWordWrap(true);
    quota->addWidget(resetHint);
    m_restartCodexDesktop = new QCheckBox(QStringLiteral("Restart Codex desktop when I switch accounts"), this);
    m_restartCodexDesktop->setToolTip(QStringLiteral("A manual switch asks the running desktop app to quit, then reopens it with the selected sign-in."));
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    quota->addWidget(m_restartCodexDesktop);
#else
    m_restartCodexDesktop->hide();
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
        m_themeCombo->addItem(theme.displayName, theme.id);
    }
    appearance->addRow(QStringLiteral("Theme"), m_themeCombo);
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

    auto *accounts = addPage(QStringLiteral("Accounts"), QStringLiteral("Manage Gemini and Codex profile details. Claude Code profiles are managed from the Claude Code dashboard."));
    auto *accountActions = new QGridLayout;
    auto *signIn = new QPushButton(QStringLiteral("Sign in to Gemini"));
    auto *codexSignIn = new QPushButton(QStringLiteral("Sign in to Codex"));
    auto *add = new QPushButton(QStringLiteral("Add manually"));
    auto *scan = new QPushButton(QStringLiteral("Scan folders"));
    connect(signIn, &QPushButton::clicked, this, &ProfileSettingsDialog::signInNewAccountRequested);
    connect(codexSignIn, &QPushButton::clicked, this, &ProfileSettingsDialog::codexSignInRequested);
    connect(add, &QPushButton::clicked, this, [this]() { addAccountRow(); });
    connect(scan, &QPushButton::clicked, this, &ProfileSettingsDialog::scanFolders);
    accountActions->addWidget(signIn, 0, 0);
    accountActions->addWidget(codexSignIn, 0, 1);
    accountActions->addWidget(add, 1, 0);
    accountActions->addWidget(scan, 1, 1);
    accounts->addLayout(accountActions);
    auto *folders = addForm(addSection(accounts, QStringLiteral("Default account folders")));
    const auto addFolder = [this, folders](const QString &label, const QString &path) {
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
        folders->addRow(label, row);
    };
    addFolder(QStringLiteral("Codex profiles"), DefaultPaths::codexProfilesRootDir());
    addFolder(QStringLiteral("Claude Code profiles"), DefaultPaths::claudeProfilesRootDir());
    m_scanStatusLabel = new QLabel;
    m_scanStatusLabel->setWordWrap(true);
    m_scanStatusLabel->hide();
    accounts->addWidget(m_scanStatusLabel);
    m_rowsContainer = new QWidget;
    m_rowsLayout = new QVBoxLayout(m_rowsContainer);
    m_rowsLayout->setContentsMargins(0, 0, 0, 0);
    m_rowsLayout->setSpacing(10);
    accounts->addWidget(m_rowsContainer);
    auto *defaults = new QPushButton(QStringLiteral("Use default folders for all accounts"));
    connect(defaults, &QPushButton::clicked, this, &ProfileSettingsDialog::useAllDefaultPaths);
    accounts->addWidget(defaults, 0, Qt::AlignLeft);
    accounts->addStretch();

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
    const int rowIndex = static_cast<int>(m_rows.size());

    auto *rowCard = new QFrame(m_rowsContainer);
    rowCard->setObjectName(QStringLiteral("ProfileRowCard"));
    rowCard->setStyleSheet(QStringLiteral(
        "QFrame#ProfileRowCard {"
        "  background-color: #212330;"
        "  border: 1px solid #334155;"
        "  border-radius: 8px;"
        "}"
        "QFrame#ProfileRowCard QLabel {"
        "  border: none;"
        "  background: transparent;"
        "}"
    ));
    auto *cardLayout = new QVBoxLayout(rowCard);
    cardLayout->setContentsMargins(12, 12, 12, 12);
    cardLayout->setSpacing(8);

    auto *cardHeader = new QHBoxLayout();
    const QString initialLabel = snapshot ? snapshot->label : QStringLiteral("Account %1").arg(rowIndex + 1);
    auto *cardTitle = new QLabel(initialLabel, rowCard);
    cardTitle->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 13px; color: #FFFFFF; border: none; background: transparent;"));

    auto *useDefaultsBtn = new QPushButton(QStringLiteral("Use Defaults"), rowCard);
    useDefaultsBtn->setStyleSheet(QStringLiteral(
        "QPushButton {"
        "  background-color: #334155;"
        "  color: #E2E8F0;"
        "  border: 1px solid #475569;"
        "  border-radius: 4px;"
        "  padding: 3px 10px;"
        "  font-size: 11px;"
        "  font-weight: bold;"
        "}"
        "QPushButton:hover { background-color: #475569; }"
    ));
    connect(useDefaultsBtn, &QPushButton::clicked, this, [this, rowIndex]() { useDefaultPaths(rowIndex); });

    auto *removeBtn = new QPushButton(QStringLiteral("Remove"), rowCard);
    removeBtn->setStyleSheet(QStringLiteral(
        "QPushButton {"
        "  background-color: #7F1D1D;"
        "  color: #FEE2E2;"
        "  border: 1px solid #991B1B;"
        "  border-radius: 4px;"
        "  padding: 3px 10px;"
        "  font-size: 11px;"
        "  font-weight: bold;"
        "}"
        "QPushButton:hover { background-color: #991B1B; }"
    ));

    cardHeader->addWidget(cardTitle);
    cardHeader->addStretch();
    cardHeader->addWidget(useDefaultsBtn);
    cardHeader->addWidget(removeBtn);
    cardLayout->addLayout(cardHeader);

    auto *formLayout = new QFormLayout();
    formLayout->setContentsMargins(0, 4, 0, 0);
    formLayout->setSpacing(8);

    auto item = std::make_unique<ProfileRowItem>();
    item->containerWidget = rowCard;
    item->useDefaultsBtn = useDefaultsBtn;
    if (snapshot) {
        item->originalEmail = snapshot->accountEmail;
        item->provider = snapshot->isCodex() ? QStringLiteral("codex") : QStringLiteral("gemini");
        item->providerAccountId = snapshot->providerAccountId;
    }

    item->providerCombo = new QComboBox(rowCard);
    disableScrollWheelUnlessFocused(item->providerCombo, rowCard);
    item->providerCombo->addItem(QStringLiteral("Gemini / Antigravity"), QStringLiteral("gemini"));
    item->providerCombo->addItem(QStringLiteral("ChatGPT / Codex"), QStringLiteral("codex"));
    if (snapshot && snapshot->isCodex()) {
        item->providerCombo->setCurrentIndex(1);
    }
    item->providerCombo->setEnabled(!snapshot);
    formLayout->addRow(QStringLiteral("Provider:"), item->providerCombo);

    item->labelEdit = new QLineEdit(rowCard);
    item->labelEdit->setText(initialLabel);
    connect(item->labelEdit, &QLineEdit::textChanged, cardTitle, &QLabel::setText);
    formLayout->addRow(QStringLiteral("Profile label:"), item->labelEdit);

    item->emailEdit = new QLineEdit(rowCard);
    if (snapshot) {
        item->emailEdit->setText(snapshot->visibleEmail());
    }
    formLayout->addRow(QStringLiteral("Account email:"), item->emailEdit);

    item->tierCombo = new QComboBox(rowCard);
    disableScrollWheelUnlessFocused(item->tierCombo, rowCard);
    item->tierCombo->addItem(QStringLiteral("Auto-detect"), QStringLiteral("auto"));
    item->tierCombo->addItem(QStringLiteral("Free"), QStringLiteral("free"));
    item->tierCombo->addItem(QStringLiteral("Plus"), QStringLiteral("plus"));
    item->tierCombo->addItem(QStringLiteral("Pro"), QStringLiteral("pro"));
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
    const bool initialCodex = (snapshot && snapshot->isCodex());
    item->agDirEdit->setPlaceholderText(initialCodex
        ? DefaultPaths::defaultCodexDir(rowIndex, snapshot->providerAccountId) : DefaultPaths::placeholderAgDir(rowIndex));
    if (snapshot) {
        item->agDirEdit->setText(snapshot->agUserDir);
    }
    auto *agBrowseBtn = new QPushButton(QStringLiteral("Browse..."), rowCard);
    agBrowseBtn->setStyleSheet(QStringLiteral("background-color: #334155; padding: 5px 10px; font-size: 11px;"));
    connect(agBrowseBtn, &QPushButton::clicked, this, [this, edit = item->agDirEdit]() { browseAgDir(edit); });
    agLayout->addWidget(item->agDirEdit);
    agLayout->addWidget(agBrowseBtn);
    formLayout->addRow(QStringLiteral("Profile folder:"), agLayout);

    ProfileRowItem *rawPtrForProvider = item.get();
    connect(item->providerCombo, &QComboBox::currentIndexChanged, this, [rawPtrForProvider, rowIndex]() {
        const bool isCodex = rawPtrForProvider->providerCombo->currentData().toString() == QStringLiteral("codex");
        rawPtrForProvider->provider = isCodex ? QStringLiteral("codex") : QStringLiteral("gemini");
        rawPtrForProvider->agDirEdit->setPlaceholderText(
            isCodex ? DefaultPaths::defaultCodexDir(rowIndex, rawPtrForProvider->providerAccountId) : DefaultPaths::placeholderAgDir(rowIndex)
        );
    });

    auto *cliLayout = new QHBoxLayout();
    item->cliHomeEdit = new QLineEdit(rowCard);
    item->cliHomeEdit->setPlaceholderText(DefaultPaths::placeholderCliHome(rowIndex));
    if (snapshot) {
        item->cliHomeEdit->setText(snapshot->geminiCliHome);
    }
    auto *cliBrowseBtn = new QPushButton(QStringLiteral("Browse..."), rowCard);
    cliBrowseBtn->setStyleSheet(QStringLiteral("background-color: #334155; padding: 5px 10px; font-size: 11px;"));
    connect(cliBrowseBtn, &QPushButton::clicked, this, [this, edit = item->cliHomeEdit]() { browseCliHome(edit); });
    cliLayout->addWidget(item->cliHomeEdit);
    cliLayout->addWidget(cliBrowseBtn);
    formLayout->addRow(QStringLiteral("CLI home folder:"), cliLayout);

    item->capSpinBox = new QSpinBox(rowCard);
    disableScrollWheelUnlessFocused(item->capSpinBox, rowCard);
    item->capSpinBox->setRange(100, 50000);
    item->capSpinBox->setSingleStep(100);
    item->capSpinBox->setValue(snapshot ? snapshot->cliDailyCap : 1500);
    formLayout->addRow(QStringLiteral("Daily request limit:"), item->capSpinBox);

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

    cardLayout->addLayout(formLayout);

    ProfileRowItem *rawItem = item.get();
    const auto markEdited = [rawItem]() { rawItem->edited = true; };
    for (auto *edit : {item->labelEdit, item->emailEdit, item->agDirEdit, item->cliHomeEdit}) {
        connect(edit, &QLineEdit::textChanged, rowCard, markEdited);
    }
    connect(item->providerCombo, &QComboBox::currentIndexChanged, rowCard, markEdited);
    connect(item->tierCombo, &QComboBox::currentIndexChanged, rowCard, markEdited);
    connect(item->capSpinBox, &QSpinBox::valueChanged, rowCard, markEdited);
    connect(removeBtn, &QPushButton::clicked, this, [this, rawItem]() { removeRow(rawItem); });

    m_rows.push_back(std::move(item));
    m_rowsLayout->addWidget(rowCard);
}

void ProfileSettingsDialog::useDefaultPaths(int rowIndex)
{
    if (rowIndex >= 0 && rowIndex < static_cast<int>(m_rows.size())) {
        const bool isCodex = m_rows[rowIndex]->providerCombo &&
                             m_rows[rowIndex]->providerCombo->currentData().toString() == QStringLiteral("codex");
        if (isCodex) {
            m_rows[rowIndex]->agDirEdit->setText(DefaultPaths::defaultCodexDir(rowIndex, m_rows[rowIndex]->providerAccountId));
            m_rows[rowIndex]->cliHomeEdit->clear();
        } else {
            m_rows[rowIndex]->agDirEdit->setText(DefaultPaths::defaultAgDir(rowIndex));
            m_rows[rowIndex]->cliHomeEdit->setText(DefaultPaths::defaultCliHome(rowIndex));
        }
    }
}

void ProfileSettingsDialog::useAllDefaultPaths()
{
    for (size_t i = 0; i < m_rows.size(); ++i) {
        useDefaultPaths(static_cast<int>(i));
    }
}

int ProfileSettingsDialog::rowCount() const
{
    return static_cast<int>(m_rows.size());
}

ProfileRowItem *ProfileSettingsDialog::rowItem(int index) const
{
    if (index >= 0 && index < static_cast<int>(m_rows.size())) {
        return m_rows[index].get();
    }
    return nullptr;
}

void ProfileSettingsDialog::triggerUseDefaults(int rowIndex)
{
    useDefaultPaths(rowIndex);
}

void ProfileSettingsDialog::triggerUseAllDefaults()
{
    useAllDefaultPaths();
}

void ProfileSettingsDialog::removeRow(ProfileRowItem *targetItem)
{
    if (!targetItem) {
        return;
    }

    if (!targetItem->originalEmail.isEmpty()) {
        m_deletedProfiles.push_back({
            targetItem->originalEmail,
            targetItem->providerCombo ? targetItem->providerCombo->currentData().toString().trimmed().toLower() : targetItem->provider,
            targetItem->providerAccountId,
            targetItem->agDirEdit ? targetItem->agDirEdit->text().trimmed() : QString()
        });
    }

    auto it = std::find_if(m_rows.begin(), m_rows.end(), [targetItem](const std::unique_ptr<ProfileRowItem> &item) {
        return item.get() == targetItem;
    });

    if (it != m_rows.end()) {
        if (targetItem->containerWidget) {
            m_rowsLayout->removeWidget(targetItem->containerWidget);
            targetItem->containerWidget->deleteLater();
        }
        m_rows.erase(it);

        for (size_t i = 0; i < m_rows.size(); ++i) {
            const int idx = static_cast<int>(i);
            const bool isCodex = m_rows[i]->providerCombo &&
                                 m_rows[i]->providerCombo->currentData().toString() == QStringLiteral("codex");
            m_rows[i]->agDirEdit->setPlaceholderText(isCodex
                ? DefaultPaths::defaultCodexDir(idx, m_rows[i]->providerAccountId) : DefaultPaths::placeholderAgDir(idx));
            m_rows[i]->cliHomeEdit->setPlaceholderText(DefaultPaths::placeholderCliHome(idx));
            if (m_rows[i]->useDefaultsBtn) {
                m_rows[i]->useDefaultsBtn->disconnect();
                connect(m_rows[i]->useDefaultsBtn, &QPushButton::clicked, this, [this, idx]() {
                    useDefaultPaths(idx);
                });
            }
        }
    }
}

void ProfileSettingsDialog::scanFolders()
{
    if (!m_store) {
        return;
    }
    m_store->clear_dismissed_codex_accounts();
    int added = m_store->auto_discover_profiles();

    const auto existingSnaps = m_store->load_snapshots();
    const auto codexAuths = CodexUsageClient::collectAllAuthSnapshots(existingSnaps, m_store.get());
    for (const auto &auth : codexAuths) {
        const QString key = CodexParser::buildProfileKey(auth.accountId);
        const QString structure = (auth.planType == QStringLiteral("team") ||
                                   auth.planType == QStringLiteral("enterprise") ||
                                   auth.planType == QStringLiteral("business") ||
                                   (!auth.defaultOrgTitle.isEmpty() && auth.defaultOrgTitle.compare(QStringLiteral("Personal"), Qt::CaseInsensitive) != 0))
            ? QStringLiteral("workspace")
            : QStringLiteral("personal");
        const QString wsName = (structure == QStringLiteral("workspace") && !auth.defaultOrgTitle.isEmpty())
            ? auth.defaultOrgTitle
            : QString();
        const QString label = CodexParser::buildDisplayLabel(structure, wsName, auth.email);
        const QString savedDir = DefaultPaths::codexProfileDirForAccount(auth.accountId);
        bool inserted = false;
        if (m_store->upsert_codex_profile(key, label, auth.email, auth.accountId, structure, wsName, savedDir, auth.planType, &inserted) && inserted) {
            added++;
        }
    }

    loadProfiles();
    if (m_scanStatusLabel) {
        if (added > 0) {
            m_scanStatusLabel->setText(
                QStringLiteral("Found %1 new profile(s). Review details and click Save Changes.").arg(added)
            );
            m_scanStatusLabel->setStyleSheet(QStringLiteral("font-size: 11px; padding: 2px 4px; color: #34D399; font-weight: 600;"));
        } else {
            m_scanStatusLabel->setText(
                QStringLiteral("No new profile folders found in Antigravity App, Antigravity IDE, VS Code, .ag-profiles, .gemini-profiles, or .codex.")
            );
            m_scanStatusLabel->setStyleSheet(QStringLiteral("font-size: 11px; padding: 2px 4px; color: #F59E0B;"));
        }
        m_scanStatusLabel->show();
    }
}

QString ProfileSettingsDialog::scanStatusText() const
{
    return m_scanStatusLabel ? m_scanStatusLabel->text() : QString();
}

void ProfileSettingsDialog::reloadFromStore()
{
    loadProfiles();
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
        if (row->containerWidget) {
            m_rowsLayout->removeWidget(row->containerWidget);
            delete row->containerWidget;
        }
    }
    m_rows.clear();
    m_deletedProfiles.clear();

    if (!m_store) {
        return;
    }

    const auto snapshots = m_store->load_snapshots();
    for (const auto &snap : snapshots) {
        addAccountRow(&snap);
    }
}

void ProfileSettingsDialog::loadPreferences()
{
    if (!m_store) {
        return;
    }
    const auto preferences = QuotaPreferences::load(*m_store);
    m_autoSwitchCodex->setChecked(preferences.autoSwitchCodex);
    m_autoResetCodex->setChecked(preferences.autoResetCodex);
    m_restartCodexDesktop->setChecked(preferences.restartCodexDesktop);
    m_switchPercent->setEnabled(preferences.autoSwitchCodex);
    m_switchPercent->setValue(preferences.switchPercent);
    m_refreshSeconds->setValue(preferences.refreshSeconds);
    const auto resetPreferences = ResetTrackers::load(*m_store);
    for (size_t i = 0; i < resetPreferences.size(); ++i) {
        m_resetTrackerEnabled[i]->setChecked(resetPreferences[i].enabled);
        m_resetTrackerUrl[i]->setText(resetPreferences[i].customUrl);
    }
    QString preferredSurface;
    m_store->get_setting(QStringLiteral("preferred_surface"), preferredSurface);
    const auto surface = IdeLauncher::surfaceFromSetting(preferredSurface, IdeLauncher::defaultPreferredSurface());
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
        if (profile.displayEmail.isEmpty() || profile.label.isEmpty()) {
            QMessageBox::warning(this, QStringLiteral("Settings"), QStringLiteral("Enter an email and label for each edited account."));
            return;
        }
        profile.provider = row->provider;
        profile.accountEmail = profile.displayEmail;
        if (profile.provider == QStringLiteral("codex")) {
            if (!row->originalEmail.isEmpty()) {
                profile.accountEmail = row->originalEmail;
            } else if (!profile.accountEmail.startsWith(QStringLiteral("codex:"), Qt::CaseInsensitive)) {
                profile.accountEmail = QStringLiteral("codex:%1:%2").arg(profile.accountEmail, QString::number(i + 1));
            }
        }
        const auto foldedKey = profile.accountEmail.toLower();
        if (accountKeys.contains(foldedKey)) {
            QMessageBox::warning(this, QStringLiteral("Settings"), QStringLiteral("That account is already listed."));
            return;
        }
        accountKeys.insert(foldedKey);
        profile.agUserDir = row->agDirEdit->text().trimmed();
        profile.geminiCliHome = row->cliHomeEdit->text().trimmed();
        profile.cliDailyCap = row->capSpinBox->value();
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
        const QuotaPreferences quota{m_autoSwitchCodex->isChecked(), m_switchPercent->value(),
                                     m_refreshSeconds->value(), m_autoResetCodex->isChecked(),
                                     m_restartCodexDesktop->isChecked()};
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
            if ((isCodex && !m_store->dismiss_codex_account(deleted.key, deleted.providerAccountId)) ||
                !m_store->delete_profile(deleted.key)) {
                QMessageBox::warning(this, QStringLiteral("Settings"), QStringLiteral("Could not remove the account. Try saving again."));
                return;
            }
            if (isCodex) {
                CodexUsageClient::removeCachedProfileDir(deleted.providerAccountId);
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
            row->providerCombo->setEnabled(false);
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
