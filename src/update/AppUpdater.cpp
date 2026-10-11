#include "AppUpdater.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QStandardPaths>
#include <QUrl>

namespace {
constexpr qint64 kMaximumBytes = 4LL * 1024LL * 1024LL * 1024LL;
}

AppUpdater::AppUpdater(QObject *parent)
    : QObject(parent), m_network(new QNetworkAccessManager(this)) {}

void AppUpdater::start(const QString &downloadUrl)
{
    if (m_reply) {
        emit failed(QStringLiteral("已有更新下载正在进行。"));
        return;
    }
    const QUrl url(downloadUrl.trimmed());
    if (!url.isValid() || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) {
        emit failed(QStringLiteral("更新下载地址无效（只支持 HTTPS 直链）。"));
        return;
    }
    // 只有直链附件才能自动替换；发布页地址只能交给用户手动处理。
    const QString suffix = QFileInfo(url.path()).suffix().toLower();
    if (suffix != QStringLiteral("zip") && suffix != QStringLiteral("exe")) {
        emit failed(QStringLiteral("该发布没有可自动安装的附件（需要 .zip 或 .exe 直链）。"));
        return;
    }

    const QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    m_filePath = QDir(dir).filePath(QStringLiteral("DesktopCanvas-update.%1").arg(suffix));
    QFile::remove(m_filePath);
    m_file = new QFile(m_filePath, this);
    if (!m_file->open(QIODevice::WriteOnly)) {
        delete m_file;
        m_file = nullptr;
        emit failed(QStringLiteral("无法写入更新临时文件。"));
        return;
    }

    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("DesktopCanvas/%1").arg(QCoreApplication::applicationVersion()));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(120000);

    m_reply = m_network->get(request);
    connect(m_reply, &QNetworkReply::downloadProgress, this,
            [this](qint64 received, qint64 total) { emit progress(received, total); });
    connect(m_reply, &QNetworkReply::readyRead, this, [this] {
        if (m_file && m_reply) {
            const QByteArray chunk = m_reply->readAll();
            m_file->write(chunk);
        }
    });
    connect(m_reply, &QNetworkReply::finished, this, [this] { handleFinished(); });
}

void AppUpdater::handleFinished()
{
    if (!m_reply) return;
    const QNetworkReply::NetworkError error = m_reply->error();
    const QString errorString = m_reply->errorString();
    if (m_file) {
        m_file->write(m_reply->readAll());
        m_file->close();
    }
    m_reply->deleteLater();
    m_reply = nullptr;

    if (error != QNetworkReply::NoError) {
        emit failed(QStringLiteral("下载更新失败：%1").arg(errorString));
        return;
    }
    if (m_filePath.isEmpty() || !QFileInfo::exists(m_filePath)
        || QFileInfo(m_filePath).size() > kMaximumBytes) {
        emit failed(QStringLiteral("下载的更新文件无效。"));
        return;
    }

    QString scriptPath;
    if (!writeUpdaterScript(m_filePath, &scriptPath)) {
        emit failed(QStringLiteral("无法生成更新替换脚本。"));
        return;
    }

    const QString installDir = QCoreApplication::applicationDirPath();
    const QString exeName = QFileInfo(QCoreApplication::applicationFilePath()).fileName();
    const QStringList args{
        QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
        QStringLiteral("-File"), scriptPath,
        QStringLiteral("-AppPid"), QString::number(QCoreApplication::applicationPid()),
        QStringLiteral("-InstallDir"), installDir,
        QStringLiteral("-ExeName"), exeName,
        QStringLiteral("-Payload"), m_filePath};
    if (!QProcess::startDetached(QStringLiteral("powershell"), args)) {
        emit failed(QStringLiteral("无法启动更新替换进程。"));
        return;
    }
    emit readyToRestart();
}

bool AppUpdater::writeUpdaterScript(const QString &payloadPath, QString *scriptPath)
{
    // 替换脚本：等本进程退出 -> 备份旧文件 -> 解压/覆盖安装目录 -> 失败回滚 -> 重启。
    // ASCII-only，避免 PowerShell 5.1 按 ANSI 读取 .ps1 时把中文读花。
    // 之所以必须"退出后再由外部脚本替换"，是因为 Windows 不允许覆盖正在运行的 exe。
    const QString script = QStringLiteral(
        "param([int]$AppPid, [string]$InstallDir, [string]$ExeName, [string]$Payload)\n"
        "$log = Join-Path $env:TEMP 'DesktopCanvas-update.log'\n"
        "function Log([string]$m) { try { Add-Content $log ((Get-Date).ToString('s') + ' ' + $m) } catch {} }\n"
        "function Copy-Robust([string]$src, [string]$dst, [switch]$Recurse) {\n"
        "  for ($i = 0; $i -lt 20; $i++) {\n"
        "    try {\n"
        "      if ($Recurse) { Copy-Item $src $dst -Recurse -Force } else { Copy-Item $src $dst -Force }\n"
        "      return $true\n"
        "    } catch { Start-Sleep -Milliseconds 500 }\n"
        "  }\n"
        "  return $false\n"
        "}\n"
        "for ($i = 0; $i -lt 240; $i++) {\n"
        "  if (-not (Get-Process -Id $AppPid -ErrorAction SilentlyContinue)) { break }\n"
        "  Start-Sleep -Milliseconds 500\n"
        "}\n"
        "Start-Sleep -Milliseconds 900\n"
        "$staging = Join-Path $env:TEMP ('dc_update_' + [guid]::NewGuid().ToString('N'))\n"
        "$backup  = Join-Path $env:TEMP ('dc_backup_' + [guid]::NewGuid().ToString('N'))\n"
        "$newRoot = $staging\n"
        "try {\n"
        "  New-Item -ItemType Directory -Path $staging -Force | Out-Null\n"
        "  if ($Payload -match '\\.zip$') {\n"
        "    Expand-Archive -Path $Payload -DestinationPath $staging -Force\n"
        "    $exe = Get-ChildItem $staging -Recurse -Filter $ExeName | Select-Object -First 1\n"
        "    if (-not $exe) { throw ('update package has no ' + $ExeName) }\n"
        "    $newRoot = $exe.DirectoryName\n"
        "  } else {\n"
        "    Copy-Item $Payload (Join-Path $staging $ExeName) -Force\n"
        "  }\n"
        "  $items = @(Get-ChildItem $newRoot -Force)\n"
        "  New-Item -ItemType Directory -Path $backup -Force | Out-Null\n"
        "  foreach ($item in $items) {\n"
        "    if ($item.Name -eq 'default-wallpapers') { continue }\n"
        "    $target = Join-Path $InstallDir $item.Name\n"
        "    if (Test-Path $target) {\n"
        "      if (-not (Copy-Robust $target (Join-Path $backup $item.Name) -Recurse)) { throw ('backup failed: ' + $item.Name) }\n"
        "    }\n"
        "  }\n"
        "  foreach ($item in $items) {\n"
        "    if (-not (Copy-Robust $item.FullName $InstallDir -Recurse)) { throw ('copy failed: ' + $item.Name) }\n"
        "  }\n"
        "  Log 'update applied'\n"
        "} catch {\n"
        "  Log ('update failed: ' + $_.Exception.Message)\n"
        "  $ok = $true\n"
        "  foreach ($item in @(Get-ChildItem $backup -Force -ErrorAction SilentlyContinue)) {\n"
        "    if (-not (Copy-Robust $item.FullName $InstallDir -Recurse)) { $ok = $false }\n"
        "  }\n"
        "  if ($ok) { Log 'rolled back' } else { Log 'rollback incomplete' }\n"
        "}\n"
        "Start-Process (Join-Path $InstallDir $ExeName)\n"
        "Remove-Item $staging -Recurse -Force -ErrorAction SilentlyContinue\n"
        "Remove-Item $backup -Recurse -Force -ErrorAction SilentlyContinue\n"
        "Remove-Item $Payload -Force -ErrorAction SilentlyContinue\n"
        "Remove-Item $PSCommandPath -Force -ErrorAction SilentlyContinue\n");

    const QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    const QString path = QDir(dir).filePath(QStringLiteral("DesktopCanvas-update.ps1"));
    QFile::remove(path);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    file.write(script.toUtf8());
    file.close();
    if (scriptPath) *scriptPath = path;
    return true;
}
