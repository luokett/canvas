#pragma once

#include "UpdateChecker.h"
#include <QDialog>

class AppUpdater;
class QLabel;
class QProgressBar;
class QTextBrowser;
class QPushButton;

class UpdateDialog : public QDialog {
    Q_OBJECT
public:
    explicit UpdateDialog(QWidget *parent = nullptr);
    void setInfo(const UpdateInfo &info);

signals:
    // 应用内下载完成、替换脚本已脱离启动：调用方应退出应用，脚本会覆盖旧版并重启。
    void installReady();

private:
    void startDownload();
    // 附件能否直接下载安装（.exe / .zip 直链）。发布页地址只能手动打开。
    bool canAutoInstall() const;

    QLabel *m_titleLabel;
    QLabel *m_versionLabel;
    QTextBrowser *m_changelog;
    QProgressBar *m_progress;
    QLabel *m_status;
    QPushButton *m_downloadBtn;
    QPushButton *m_skipBtn;
    QPushButton *m_openBtn;
    QString m_downloadUrl;
    QString m_releaseUrl;
    AppUpdater *m_updater = nullptr;
};
