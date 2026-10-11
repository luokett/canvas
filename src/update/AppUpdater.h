#pragma once

#include <QObject>
#include <QString>

class QFile;
class QNetworkAccessManager;
class QNetworkReply;

// 自动更新：下载 Release 附件到临时目录，然后写一个替换脚本，退出本进程后由脚本
// 覆盖安装目录并重启。之所以要脚本，是因为 Windows 不允许覆盖正在运行的 exe。
class AppUpdater : public QObject {
    Q_OBJECT
public:
    explicit AppUpdater(QObject *parent = nullptr);

    // 开始下载 info.downloadUrl。附件必须是 .zip（整包）或 .exe。
    void start(const QString &downloadUrl);
    bool isRunning() const { return m_reply != nullptr; }

signals:
    void progress(qint64 received, qint64 total);
    void failed(const QString &message);
    // 替换脚本已就绪（已脱离启动）。调用方应当退出应用，脚本会完成替换并重启。
    void readyToRestart();

private:
    void handleFinished();
    bool writeUpdaterScript(const QString &payloadPath, QString *scriptPath);

    QNetworkAccessManager *m_network = nullptr;
    QNetworkReply *m_reply = nullptr;
    QFile *m_file = nullptr;
    QString m_filePath;
};
