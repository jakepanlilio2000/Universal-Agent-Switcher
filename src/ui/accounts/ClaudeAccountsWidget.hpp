#pragma once

#include <QJsonObject>
#include <QWidget>
#include <memory>

class QLabel;
class QPushButton;
class QTreeWidget;
class QuotaStore;

class ClaudeAccountsWidget : public QWidget {
    Q_OBJECT
public:
    explicit ClaudeAccountsWidget(std::shared_ptr<QuotaStore> store, QWidget *parent = nullptr);
    void addAccount();
    void useCurrentLogin();
    void reloadAccounts();
    void setTheme(const QString &themeId);

signals:
    void accountsChanged();
    void statusMessage(const QString &message, bool warning);

private:
    void refreshList();
    bool save(const QJsonObject &accounts);
    void launchSelected(bool signIn);
    void removeSelected();
    QString selectedId() const;

    std::shared_ptr<QuotaStore> m_store;
    QJsonObject m_accounts;
    QTreeWidget *m_list;
    QLabel *m_title;
    QLabel *m_message;
    QPushButton *m_open;
    QPushButton *m_signIn;
    QPushButton *m_remove;
    QPushButton *m_useCurrent;
};
