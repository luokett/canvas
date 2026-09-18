#pragma once

#include "UpdateChecker.h"
#include <QDialog>

class QLabel;
class QTextBrowser;
class QPushButton;

class UpdateDialog : public QDialog {
    Q_OBJECT
public:
    explicit UpdateDialog(QWidget *parent = nullptr);
    void setInfo(const UpdateInfo &info);

signals:
    void downloadRequested(const QString &url);

private:
    QLabel *m_titleLabel;
    QLabel *m_versionLabel;
    QTextBrowser *m_changelog;
    QPushButton *m_downloadBtn;
    QPushButton *m_skipBtn;
    QPushButton *m_openBtn;
    QString m_downloadUrl;
    QString m_releaseUrl;
};
