#include "ui/settings/ProfileSettingsDialog.hpp"
#include "ui/dashboard/ThemePalette.hpp"
#include "collectors/codex/CodexUsageClient.hpp"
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
#include <QDesktopServices>
#include <QMessageBox>
#include <QTabWidget>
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
    setMinimumWidth(560);
    resize(600, 680);
    setStyleSheet(QStringLiteral(
        "QDialog { background-color: #1A1B26; color: #E2E8F0; }"
        "QScrollArea { background: transparent; border: none; }"
        "QScrollBar:vertical {"
        "  width: 6px;"
        "  background: transparent;"
        "  margin: 0px;"
        "}"
        "QScrollBar::handle:vertical {"
        "  background: #334155;"
        "  border-radius: 3px;"
        "  min-height: 20px;"
        "}"
        "QScrollBar::handle:vertical:hover { background: #475569; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
        "QLineEdit, QSpinBox, QComboBox {"
        "  background-color: #171822;"
        "  border: 1px solid #334155;"
        "  border-radius: 4px;"
        "  padding: 6px;"
        "  color: #FFFFFF;"
        "}"
        "QLineEdit:focus, QSpinBox:focus, QComboBox:focus { border: 1px solid #3B82F6; }"
        "QComboBox QAbstractItemView {"
        "  background-color: #171822;"
        "  color: #FFFFFF;"
        "  selection-background-color: #2563EB;"
        "}"
        "QPushButton {"
        "  background-color: #2563EB;"
        "  color: #FFFFFF;"
        "  border: none;"
        "  border-radius: 4px;"
        "  padding: 6px 14px;"
        "  font-weight: bold;"
        "}"
        "QPushButton:hover { background-color: #1D4ED8; }"
        "QLabel { color: #E2E8F0; }"
    ));

    setupUi();
    loadProfiles();
}

void ProfileSettingsDialog::setupUi()
{
    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(16, 16, 16, 16);
    mainLayout->setSpacing(12);

    auto *tabs = new QTabWidget(this);
    tabs->setStyleSheet(QStringLiteral(
        "QTabWidget::pane { border: 1px solid #334155; border-radius: 5px; }"
        "QTabBar::tab { background: #212330; color: #CBD5E1; padding: 8px 16px; }"
        "QTabBar::tab:selected { background: #2563EB; color: white; }"
    ));
    auto *generalScroll = new QScrollArea(tabs);
    generalScroll->setWidgetResizable(true);
    auto *generalPage = new QWidget(generalScroll);
    generalPage->setStyleSheet(QStringLiteral("QWidget#GeneralSettings { background: #1A1B26; }"));
    generalPage->setObjectName(QStringLiteral("GeneralSettings"));
    auto *generalLayout = new QVBoxLayout(generalPage);
    generalScroll->setWidget(generalPage);
    tabs->addTab(generalScroll, QStringLiteral("General"));
    auto *accountsPage = new QWidget(tabs);
    auto *accountsLayout = new QVBoxLayout(accountsPage);
    tabs->addTab(accountsPage, QStringLiteral("Accounts"));
    mainLayout->addWidget(tabs, 1);

    auto *bannerFrame = new QFrame(this);
    bannerFrame->setStyleSheet(QStringLiteral(
        "QFrame {"
        "  background-color: #1E293B;"
        "  border: 1px solid #334155;"
        "  border-radius: 6px;"
        "}"
    ));
    auto *bannerLayout = new QHBoxLayout(bannerFrame);
    bannerLayout->setContentsMargins(10, 8, 10, 8);
    bannerLayout->setSpacing(8);

    auto *bannerIcon = new QLabel(QStringLiteral("i"), bannerFrame);
    bannerIcon->setStyleSheet(QStringLiteral(
        "QLabel {"
        "  background-color: #0284C7;"
        "  color: #FFFFFF;"
        "  font-weight: bold;"
        "  font-size: 11px;"
        "  border-radius: 9px;"
        "  min-width: 18px;"
        "  max-width: 18px;"
        "  min-height: 18px;"
        "  max-height: 18px;"
        "  qproperty-alignment: 'AlignCenter';"
        "}"
    ));

    auto *bannerLabel = new QLabel(DefaultPaths::helperBannerText(), bannerFrame);
    bannerLabel->setWordWrap(true);
    bannerLabel->setStyleSheet(QStringLiteral("color: #94A3B8; font-size: 11px; border: none; background: transparent;"));

    bannerLayout->addWidget(bannerIcon, 0, Qt::AlignVCenter);
    bannerLayout->addWidget(bannerLabel, 1, Qt::AlignVCenter);

    accountsLayout->addWidget(bannerFrame);

    auto *toolbarLayout = new QHBoxLayout();
    auto *signInBtn = new QPushButton(QStringLiteral("+ Sign In Account"), this);
    signInBtn->setStyleSheet(QStringLiteral(
        "QPushButton {"
        "  background-color: #10B981;"
        "  color: #FFFFFF;"
        "  border: none;"
        "  border-radius: 4px;"
        "  padding: 6px 12px;"
        "  font-weight: bold;"
        "  font-size: 11px;"
        "}"
        "QPushButton:hover { background-color: #059669; }"
    ));
    connect(signInBtn, &QPushButton::clicked, this, &ProfileSettingsDialog::signInNewAccountRequested);

    auto *addBtn = new QPushButton(QStringLiteral("+ Add Account"), this);
    addBtn->setStyleSheet(QStringLiteral(
        "QPushButton {"
        "  background-color: #2563EB;"
        "  color: #FFFFFF;"
        "  border: none;"
        "  border-radius: 4px;"
        "  padding: 6px 12px;"
        "  font-weight: bold;"
        "  font-size: 11px;"
        "}"
        "QPushButton:hover { background-color: #1D4ED8; }"
    ));
    connect(addBtn, &QPushButton::clicked, this, [this]() { addAccountRow(nullptr); });

    auto *scanBtn = new QPushButton(QStringLiteral("Scan Folders"), this);
    scanBtn->setStyleSheet(QStringLiteral(
        "QPushButton {"
        "  background-color: #334155;"
        "  color: #E2E8F0;"
        "  border: 1px solid #475569;"
        "  border-radius: 4px;"
        "  padding: 6px 12px;"
        "  font-weight: bold;"
        "  font-size: 11px;"
        "}"
        "QPushButton:hover { background-color: #475569; }"
    ));
    connect(scanBtn, &QPushButton::clicked, this, &ProfileSettingsDialog::scanFolders);

    auto *defaultsAllBtn = new QPushButton(QStringLiteral("Use Defaults"), this);
    defaultsAllBtn->setStyleSheet(QStringLiteral(
        "QPushButton {"
        "  background-color: #334155;"
        "  color: #E2E8F0;"
        "  border: 1px solid #475569;"
        "  border-radius: 4px;"
        "  padding: 6px 12px;"
        "  font-weight: bold;"
        "  font-size: 11px;"
        "}"
        "QPushButton:hover { background-color: #475569; }"
    ));
    connect(defaultsAllBtn, &QPushButton::clicked, this, &ProfileSettingsDialog::useAllDefaultPaths);

    toolbarLayout->addWidget(signInBtn);
    toolbarLayout->addWidget(addBtn);
    toolbarLayout->addWidget(scanBtn);
    toolbarLayout->addWidget(defaultsAllBtn);
    toolbarLayout->addStretch();

    accountsLayout->addLayout(toolbarLayout);

    m_scanStatusLabel = new QLabel(this);
    m_scanStatusLabel->setWordWrap(true);
    m_scanStatusLabel->setStyleSheet(QStringLiteral("font-size: 11px; padding: 2px 4px; color: #94A3B8;"));
    m_scanStatusLabel->hide();
    accountsLayout->addWidget(m_scanStatusLabel);

    auto *scrollArea = new QScrollArea(this);
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setWidgetResizable(true);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    m_rowsContainer = new QWidget();
    m_rowsContainer->setStyleSheet(QStringLiteral("background: transparent;"));

    m_rowsLayout = new QVBoxLayout(m_rowsContainer);
    m_rowsLayout->setContentsMargins(0, 0, 0, 0);
    m_rowsLayout->setSpacing(10);

    scrollArea->setWidget(m_rowsContainer);
    accountsLayout->addWidget(scrollArea, 1);

    auto *quotaTitle = new QLabel(QStringLiteral("Quota and switching"), generalPage);
    quotaTitle->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 14px;"));
    generalLayout->addWidget(quotaTitle);
    m_autoSwitchCodex = new QCheckBox(QStringLiteral("Automatically switch Codex accounts"), generalPage);
    m_autoSwitchCodex->setStyleSheet(QStringLiteral("color: #E2E8F0;"));
    generalLayout->addWidget(m_autoSwitchCodex);
    auto *quotaForm = new QFormLayout;
    m_switchPercent = new QSpinBox(generalPage);
    m_switchPercent->setRange(0, QuotaPreferences::maxSwitchPercent);
    m_switchPercent->setSuffix(QStringLiteral("%"));
    disableScrollWheelUnlessFocused(m_switchPercent, this);
    connect(m_autoSwitchCodex, &QCheckBox::toggled, m_switchPercent, &QWidget::setEnabled);
    quotaForm->addRow(QStringLiteral("Switch at or below this quota remaining"), m_switchPercent);
    m_refreshSeconds = new QSpinBox(generalPage);
    m_refreshSeconds->setRange(QuotaPreferences::minRefreshSeconds, QuotaPreferences::maxRefreshSeconds);
    m_refreshSeconds->setSingleStep(15);
    m_refreshSeconds->setSuffix(QStringLiteral(" seconds"));
    disableScrollWheelUnlessFocused(m_refreshSeconds, this);
    quotaForm->addRow(QStringLiteral("Background quota refresh"), m_refreshSeconds);
    m_preferredSurfaceCombo = new QComboBox(generalPage);
    disableScrollWheelUnlessFocused(m_preferredSurfaceCombo, this);
    for (const auto surface : {AntigravitySurface::App, AntigravitySurface::Ide, AntigravitySurface::VsCode}) {
        m_preferredSurfaceCombo->addItem(IdeLauncher::surfaceDisplayName(surface), IdeLauncher::surfaceToSetting(surface));
    }
    quotaForm->addRow(QStringLiteral("Default Gemini app"), m_preferredSurfaceCombo);
    generalLayout->addLayout(quotaForm);
    auto *quotaHint = new QLabel(QStringLiteral(
        "Automatic switching uses recent quota readings and changes the account for new Codex sessions."), generalPage);
    quotaHint->setWordWrap(true);
    generalLayout->addWidget(quotaHint);

    auto *appearanceCard = new QFrame(this);
    appearanceCard->setObjectName(QStringLiteral("AppearanceCard"));
    appearanceCard->setStyleSheet(QStringLiteral(
        "QFrame#AppearanceCard {"
        "  background-color: #212330;"
        "  border: 1px solid #334155;"
        "  border-radius: 6px;"
        "}"
        "QFrame#AppearanceCard QLabel {"
        "  border: none;"
        "  background: transparent;"
        "}"
    ));
    auto *appearanceLayout = new QVBoxLayout(appearanceCard);
    appearanceLayout->setContentsMargins(10, 8, 10, 8);
    appearanceLayout->setSpacing(6);

    auto *appearanceTitle = new QLabel(QStringLiteral("Floating Window & Theme"), appearanceCard);
    appearanceTitle->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 12px; color: #FFFFFF;"));

    auto *togglesRow = new QHBoxLayout();
    togglesRow->setSpacing(12);
    auto *themeLbl = new QLabel(QStringLiteral("Theme:"), appearanceCard);
    themeLbl->setStyleSheet(QStringLiteral("color: #CBD5E1; font-size: 11px;"));
    m_themeCombo = new QComboBox(appearanceCard);
    disableScrollWheelUnlessFocused(m_themeCombo, this);
    m_themeCombo->setMinimumWidth(160);
    for (const auto &theme : WidgetThemes::allThemes()) {
        m_themeCombo->addItem(theme.displayName, theme.id);
    }
    m_edgeSnapCheckBox = new QCheckBox(QStringLiteral("Snap to screen edges"), appearanceCard);
    m_edgeSnapCheckBox->setStyleSheet(QStringLiteral("color: #E2E8F0; font-size: 11px;"));
    togglesRow->addWidget(themeLbl);
    togglesRow->addWidget(m_themeCombo);
    togglesRow->addSpacing(8);
    togglesRow->addWidget(m_edgeSnapCheckBox);
    togglesRow->addStretch();

    auto *opacityRow = new QHBoxLayout();
    opacityRow->setSpacing(8);
    auto *opacityLbl = new QLabel(QStringLiteral("Unfocused opacity:"), appearanceCard);
    opacityLbl->setStyleSheet(QStringLiteral("color: #CBD5E1; font-size: 11px;"));
    m_unfocusedOpacitySlider = new QSlider(Qt::Horizontal, appearanceCard);
    m_unfocusedOpacitySlider->setRange(25, 100);
    m_unfocusedOpacitySlider->setSingleStep(5);
    m_unfocusedOpacitySlider->setPageStep(10);
    m_unfocusedOpacitySlider->setValue(55);
    m_unfocusedOpacityValueLabel = new QLabel(QStringLiteral("55%"), appearanceCard);
    m_unfocusedOpacityValueLabel->setFixedWidth(36);
    m_unfocusedOpacityValueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_unfocusedOpacityValueLabel->setStyleSheet(QStringLiteral("color: #E2E8F0; font-size: 11px; font-weight: 600;"));
    connect(m_unfocusedOpacitySlider, &QSlider::valueChanged, this, [this](int val) {
        if (m_unfocusedOpacityValueLabel) {
            m_unfocusedOpacityValueLabel->setText(QStringLiteral("%1%").arg(val));
        }
    });
    opacityRow->addWidget(opacityLbl);
    opacityRow->addWidget(m_unfocusedOpacitySlider, 1);
    opacityRow->addWidget(m_unfocusedOpacityValueLabel);

    appearanceLayout->addWidget(appearanceTitle);
    appearanceLayout->addLayout(togglesRow);
    appearanceLayout->addLayout(opacityRow);
    generalLayout->addWidget(appearanceCard);

    auto *remoteSshCard = new QFrame(this);
    remoteSshCard->setObjectName(QStringLiteral("RemoteSshCard"));
    remoteSshCard->setStyleSheet(QStringLiteral(
        "QFrame#RemoteSshCard {"
        "  background-color: #212330;"
        "  border: 1px solid #334155;"
        "  border-radius: 6px;"
        "}"
        "QFrame#RemoteSshCard QLabel {"
        "  border: none;"
        "  background: transparent;"
        "}"
    ));
    auto *sshLayout = new QVBoxLayout(remoteSshCard);
    sshLayout->setContentsMargins(10, 8, 10, 8);
    sshLayout->setSpacing(6);

    auto *sshTitle = new QLabel(QStringLiteral("VS Code Remote-SSH"), remoteSshCard);
    sshTitle->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 12px; color: #FFFFFF;"));

    m_remoteSshAutoCheckBox = new QCheckBox(QStringLiteral("Auto-detect active VS Code Remote-SSH sessions"), remoteSshCard);
    m_remoteSshAutoCheckBox->setStyleSheet(QStringLiteral("color: #E2E8F0; font-size: 11px;"));

    auto *sshHostsRow = new QHBoxLayout();
    sshHostsRow->setSpacing(8);
    auto *sshHostsLbl = new QLabel(QStringLiteral("Additional SSH hosts:"), remoteSshCard);
    sshHostsLbl->setStyleSheet(QStringLiteral("color: #CBD5E1; font-size: 11px;"));
    m_remoteSshHostsEdit = new QLineEdit(remoteSshCard);
    m_remoteSshHostsEdit->setPlaceholderText(QStringLiteral("e.g. 192.168.50.2, user@server (uses your SSH keys)"));
    sshHostsRow->addWidget(sshHostsLbl);
    sshHostsRow->addWidget(m_remoteSshHostsEdit, 1);

    m_remoteSshStatusLabel = new QLabel(
        QStringLiteral("Tracks active VS Code Remote-SSH workspaces automatically using your SSH keys."),
        remoteSshCard
    );
    m_remoteSshStatusLabel->setWordWrap(true);
    m_remoteSshStatusLabel->setStyleSheet(QStringLiteral("color: #94A3B8; font-size: 11px;"));

    sshLayout->addWidget(sshTitle);
    sshLayout->addWidget(m_remoteSshAutoCheckBox);
    sshLayout->addLayout(sshHostsRow);
    sshLayout->addWidget(m_remoteSshStatusLabel);
    generalLayout->addWidget(remoteSshCard);

    m_autostartCheckBox = new QCheckBox(QStringLiteral("Start automatically with Windows"), this);
    m_autostartCheckBox->setStyleSheet(QStringLiteral("color: #E2E8F0; font-size: 12px; margin-top: 4px;"));
    generalLayout->addWidget(m_autostartCheckBox);
#ifndef Q_OS_WIN
    m_autostartCheckBox->hide();
#endif

    auto *projectLinks = new QHBoxLayout;
    const QString repository = QStringLiteral(UNIVERSAL_AGENT_REPOSITORY);
    const auto addLink = [&](const QString &text, const QString &path) {
        auto *button = new QPushButton(text, generalPage);
        connect(button, &QPushButton::clicked, this, [url = QUrl(repository + path)]() {
            QDesktopServices::openUrl(url);
        });
        projectLinks->addWidget(button);
    };
    addLink(QStringLiteral("GitHub repository"), QString());
    addLink(QStringLiteral("Star on GitHub"), QStringLiteral("/stargazers"));
    addLink(QStringLiteral("Report an issue"), QStringLiteral("/issues/new"));
    projectLinks->addStretch();
    projectLinks->addWidget(new QLabel(QStringLiteral(UNIVERSAL_AGENT_VERSION), generalPage));
    generalLayout->addLayout(projectLinks);
    generalLayout->addStretch();

    auto *buttonLayout = new QHBoxLayout();
    buttonLayout->addStretch();

    auto *cancelBtn = new QPushButton(QStringLiteral("Cancel"), this);
    cancelBtn->setStyleSheet(QStringLiteral("background-color: #334155;"));
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);

    auto *saveBtn = new QPushButton(QStringLiteral("Save Changes"), this);
    connect(saveBtn, &QPushButton::clicked, this, &ProfileSettingsDialog::saveAndClose);

    buttonLayout->addWidget(cancelBtn);
    buttonLayout->addWidget(saveBtn);

    mainLayout->addLayout(buttonLayout);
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
        item->accountStructure = snapshot->accountStructure;
        item->workspaceName = snapshot->workspaceName;
        item->syncState = snapshot->syncState;
        item->detectedTier = snapshot->detectedTier;
        item->lastSyncedEpoch = snapshot->lastSyncedEpoch;
        item->syncError = snapshot->syncError;
    }

    item->providerCombo = new QComboBox(rowCard);
    disableScrollWheelUnlessFocused(item->providerCombo, rowCard);
    item->providerCombo->addItem(QStringLiteral("Gemini / Antigravity"), QStringLiteral("gemini"));
    item->providerCombo->addItem(QStringLiteral("ChatGPT / Codex"), QStringLiteral("codex"));
    if (snapshot && snapshot->isCodex()) {
        item->providerCombo->setCurrentIndex(1);
    }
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
    item->agDirEdit->setPlaceholderText(initialCodex ? DefaultPaths::placeholderCodexDir(rowIndex) : DefaultPaths::placeholderAgDir(rowIndex));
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
            isCodex ? DefaultPaths::placeholderCodexDir(rowIndex) : DefaultPaths::placeholderAgDir(rowIndex)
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
            m_rows[rowIndex]->agDirEdit->setText(DefaultPaths::defaultCodexDir(rowIndex));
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
            m_rows[i]->agDirEdit->setPlaceholderText(isCodex ? DefaultPaths::placeholderCodexDir(idx) : DefaultPaths::placeholderAgDir(idx));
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
}

void ProfileSettingsDialog::setRemoteSshStatusSummary(const QString &text, bool isWarning, bool isSuccess)
{
    if (!m_remoteSshStatusLabel) {
        return;
    }
    const QString effectiveText = text.trimmed().isEmpty()
        ? QStringLiteral("Tracks active VS Code Remote-SSH workspaces automatically using your SSH keys.")
        : text.trimmed();
    m_remoteSshStatusLabel->setText(effectiveText);
    if (isWarning) {
        m_remoteSshStatusLabel->setStyleSheet(QStringLiteral("color: #F59E0B; font-size: 11px; font-weight: 600;"));
    } else if (isSuccess) {
        m_remoteSshStatusLabel->setStyleSheet(QStringLiteral("color: #34D399; font-size: 11px; font-weight: 600;"));
    } else {
        m_remoteSshStatusLabel->setStyleSheet(QStringLiteral("color: #94A3B8; font-size: 11px;"));
    }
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

    const auto preferences = QuotaPreferences::load(*m_store);
    m_autoSwitchCodex->setChecked(preferences.autoSwitchCodex);
    m_switchPercent->setEnabled(preferences.autoSwitchCodex);
    m_switchPercent->setValue(preferences.switchPercent);
    m_refreshSeconds->setValue(preferences.refreshSeconds);
    QString preferredSurface;
    m_store->get_setting(QStringLiteral("preferred_surface"), preferredSurface);
    const auto surface = IdeLauncher::surfaceFromSetting(preferredSurface, IdeLauncher::defaultPreferredSurface());
    m_preferredSurfaceCombo->setCurrentIndex(m_preferredSurfaceCombo->findData(IdeLauncher::surfaceToSetting(surface)));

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
    if (m_store && (!QuotaPreferences{m_autoSwitchCodex->isChecked(), m_switchPercent->value(),
                                      m_refreshSeconds->value()}.save(*m_store) ||
                    !m_store->set_setting(QStringLiteral("preferred_surface"),
                                          m_preferredSurfaceCombo->currentData().toString()))) {
        QMessageBox::warning(this, QStringLiteral("Settings"), QStringLiteral("Could not save your settings."));
        return;
    }
    if (m_autostartCheckBox && m_autostartCheckBox->isChecked() != AutostartManager::is_enabled()) {
        if (!AutostartManager::set_enabled(m_autostartCheckBox->isChecked())) {
            QMessageBox::warning(this, QStringLiteral("Settings"), QStringLiteral("Could not update Windows startup."));
            return;
        }
    }

    if (m_store) {
        if (m_themeCombo) {
            m_store->set_setting(
                QStringLiteral("widget_theme"),
                selectedThemeId()
            );
        }
        if (m_edgeSnapCheckBox) {
            m_store->set_setting(
                QStringLiteral("widget_edge_snap"),
                m_edgeSnapCheckBox->isChecked() ? QStringLiteral("1") : QStringLiteral("0")
            );
        }
        if (m_unfocusedOpacitySlider) {
            m_store->set_setting(
                QStringLiteral("widget_unfocused_opacity"),
                QString::number(std::clamp(m_unfocusedOpacitySlider->value(), 25, 100))
            );
        }
        if (m_remoteSshAutoCheckBox) {
            m_store->set_setting(
                QStringLiteral("remote_ssh_auto_detect"),
                m_remoteSshAutoCheckBox->isChecked() ? QStringLiteral("1") : QStringLiteral("0")
            );
        }
        if (m_remoteSshHostsEdit) {
            m_store->set_setting(
                QStringLiteral("remote_ssh_hosts"),
                m_remoteSshHostsEdit->text().trimmed()
            );
        }

        for (const auto &deleted : m_deletedProfiles) {
            const bool isCodex = (deleted.provider == QStringLiteral("codex")) ||
                                 deleted.key.startsWith(QStringLiteral("codex:"), Qt::CaseInsensitive);
            if (isCodex) {
                m_store->dismiss_codex_account(deleted.key, deleted.providerAccountId);
                CodexUsageClient::removeCachedProfileDir(deleted.providerAccountId);
            }
            m_store->delete_profile(deleted.key);
        }
        m_deletedProfiles.clear();

        for (size_t i = 0; i < m_rows.size(); ++i) {
            const auto &row = m_rows[i];
            const QString enteredEmail = row->emailEdit->text().trimmed();
            const QString label = row->labelEdit->text().trimmed();
            const QString agDir = row->agDirEdit->text().trimmed();
            const QString cliHome = row->cliHomeEdit->text().trimmed();
            const int cap = row->capSpinBox->value();
            const int sortOrder = static_cast<int>(i);
            const QString provider = row->providerCombo
                ? row->providerCombo->currentData().toString().trimmed().toLower()
                : row->provider;
            const bool isCodex = (provider == QStringLiteral("codex"));

            QString accountKey = enteredEmail;
            if (isCodex) {
                if (!row->originalEmail.isEmpty() && row->originalEmail.startsWith(QStringLiteral("codex:"), Qt::CaseInsensitive)) {
                    accountKey = row->originalEmail;
                } else if (!row->providerAccountId.trimmed().isEmpty()) {
                    accountKey = QStringLiteral("codex:%1").arg(row->providerAccountId.trimmed().toLower());
                } else if (!enteredEmail.isEmpty()) {
                    accountKey = enteredEmail.startsWith(QStringLiteral("codex:"), Qt::CaseInsensitive)
                        ? enteredEmail
                        : QStringLiteral("codex:%1:%2").arg(enteredEmail, QString::number(i + 1));
                }
            }

            if (!accountKey.isEmpty() && !label.isEmpty()) {
                ProfileConfig cfg;
                cfg.accountEmail = accountKey;
                cfg.label = label;
                cfg.agUserDir = agDir;
                cfg.geminiCliHome = cliHome;
                cfg.cliDailyCap = cap;
                cfg.sortOrder = sortOrder;
                cfg.accountTier = row->tierCombo ? row->tierCombo->currentData().toString() : QStringLiteral("auto");
                cfg.syncState = row->syncState.isEmpty() ? QStringLiteral("no_data") : row->syncState;
                cfg.detectedTier = row->detectedTier;
                cfg.lastSyncedEpoch = row->lastSyncedEpoch;
                cfg.syncError = row->syncError;
                cfg.provider = isCodex ? QStringLiteral("codex") : QStringLiteral("gemini");
                cfg.displayEmail = enteredEmail;
                cfg.providerAccountId = row->providerAccountId;
                cfg.accountStructure = row->accountStructure;
                cfg.workspaceName = row->workspaceName;

                if (row->originalEmail.isEmpty()) {
                    m_store->add_profile(cfg);
                    row->originalEmail = accountKey;
                } else {
                    m_store->update_profile(row->originalEmail, cfg);
                    row->originalEmail = accountKey;
                }
            }
        }
    }

    emit profilesUpdated();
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
