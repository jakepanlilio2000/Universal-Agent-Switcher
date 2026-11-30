#pragma once

#include <QJsonObject>
#include <QWidget>
#include <memory>

class QLabel;
class QPushButton;
class QTreeWidget;
class QuotaStore;

class ClaudeAccountsWidget : public QWidget {
public:
    explicit ClaudeAccountsWidget(std::shared_ptr<QuotaStore> store, QWidget *parent = nullptr);
    void addAccount();

private:
    void refreshList();
    bool save(const QJsonObject &accounts);
    void useCurrentLogin();
    void launchSelected(bool signIn);
    void removeSelected();
    QString selectedId() const;

    std::shared_ptr<QuotaStore> m_store;
    QJsonObject m_accounts;
    QTreeWidget *m_list;
    QLabel *m_message;
    QPushButton *m_open;
    QPushButton *m_signIn;
    QPushButton *m_remove;
    QPushButton *m_useCurrent;
};
