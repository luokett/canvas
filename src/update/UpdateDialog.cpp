#include "UpdateDialog.h"
#include "AppUpdater.h"
#include "UpdateChecker.h"
#include "RoseUi.h"
#include <QFileInfo>
#include <QFont>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QTextBrowser>
#include <QPushButton>
#include <QDesktopServices>
#include <QUrl>

UpdateDialog::UpdateDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("发现新版本"));
    setMinimumSize(560, 460);

    // 与主界面同一套弹窗外壳（无边框 + 深色圆角底 + 标题牌）。
    auto *layout = RoseUi::installDialogShell(this, QStringLiteral("发现新版本"));
    layout->setSpacing(12);

    const QString brand = RoseUi::brandFontFamily();

    m_titleLabel = new QLabel(this);
    m_titleLabel->setObjectName(QStringLiteral("updateTitle"));
    {
        QFont font(m_titleLabel->font());
        font.setPixelSize(22);
        font.setWeight(QFont::Bold);
        if (!brand.isEmpty()) font.setFamily(brand);
        m_titleLabel->setFont(font);
    }
    layout->addWidget(m_titleLabel);

    m_versionLabel = new QLabel(this);
    m_versionLabel->setObjectName(QStringLiteral("mutedLabel"));
    {
        QFont font(m_versionLabel->font());
        font.setPixelSize(16);
        if (!brand.isEmpty()) font.setFamily(brand);
        m_versionLabel->setFont(font);
    }
    layout->addWidget(m_versionLabel);

    m_changelog = new QTextBrowser(this);
    m_changelog->setOpenExternalLinks(true);
    m_changelog->setStyleSheet(QStringLiteral(
        "QTextBrowser{background:#0b1625;border:1px solid rgba(245,220,226,110);"
        "border-radius:10px;color:#e6ebf2;font-size:16px;padding:10px;}"));
    layout->addWidget(m_changelog, 1);

    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    m_progress->setTextVisible(false);
    m_progress->setFixedHeight(6);
    m_progress->setVisible(false);
    m_progress->setStyleSheet(QStringLiteral(
        "QProgressBar{background:rgba(245,220,226,30);border:0;border-radius:3px;}"
        "QProgressBar::chunk{background:#c36f8b;border-radius:3px;}"));
    layout->addWidget(m_progress);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("mutedLabel"));
    m_status->setWordWrap(true);
    m_status->setVisible(false);
    {
        QFont font(m_status->font());
        font.setPixelSize(14);
        if (!brand.isEmpty()) font.setFamily(brand);
        m_status->setFont(font);
    }
    layout->addWidget(m_status);

    auto *btnLayout = new QHBoxLayout;
    btnLayout->setSpacing(8);
    m_downloadBtn = new RoseUi::Button(QStringLiteral("下载更新"), this);
    m_downloadBtn->setProperty("role", "primary");
    m_openBtn = new RoseUi::Button(QStringLiteral("打开发布页"), this);
    m_openBtn->setProperty("role", "secondary");
    m_skipBtn = new RoseUi::Button(QStringLiteral("暂不更新"), this);
    btnLayout->addWidget(m_downloadBtn);
    btnLayout->addWidget(m_openBtn);
    btnLayout->addStretch();
    btnLayout->addWidget(m_skipBtn);
    layout->addLayout(btnLayout);

    connect(m_downloadBtn, &QPushButton::clicked, this, [this]() {
        if (m_downloadUrl.isEmpty()) return;
        if (!canAutoInstall()) {
            // 没有可自动安装的附件（发布页地址）：只能打开页面手动下载。
            QDesktopServices::openUrl(QUrl(m_downloadUrl));
            return;
        }
        startDownload();
    });
    connect(m_openBtn, &QPushButton::clicked, this, [this]() {
        const QString url = m_releaseUrl.isEmpty() ? m_downloadUrl : m_releaseUrl;
        if (url.isEmpty()) return;
        QDesktopServices::openUrl(QUrl(url));
    });
    connect(m_skipBtn, &QPushButton::clicked, this, &QDialog::reject);
}

void UpdateDialog::setInfo(const UpdateInfo &info)
{
    m_downloadUrl = info.downloadUrl;
    m_releaseUrl = info.releaseUrl;

    m_titleLabel->setText(QStringLiteral("新版本 %1 已发布").arg(info.latestVersion));
    m_versionLabel->setText(QStringLiteral("当前版本 %1  →  最新版本 %2")
                                .arg(info.currentVersion, info.latestVersion));
    m_changelog->setMarkdown(
        info.changelog.trimmed().isEmpty()
            ? QStringLiteral("本次更新未提供说明。")
            : info.changelog);
    m_openBtn->setVisible(!m_releaseUrl.isEmpty());
    // 没有可自动安装的附件时隐藏下载按钮，只留“打开发布页”。
    m_downloadBtn->setVisible(canAutoInstall());
}

bool UpdateDialog::canAutoInstall() const
{
    const QString suffix = QFileInfo(QUrl(m_downloadUrl).path()).suffix().toLower();
    return suffix == QStringLiteral("exe") || suffix == QStringLiteral("zip");
}

void UpdateDialog::startDownload()
{
    if (m_updater && m_updater->isRunning()) return;
    if (!m_updater) {
        m_updater = new AppUpdater(this);
        connect(m_updater, &AppUpdater::progress, this,
                [this](qint64 received, qint64 total) {
                    if (total > 0) {
                        m_progress->setRange(0, 100);
                        m_progress->setValue(int(received * 100 / total));
                    } else {
                        m_progress->setRange(0, 0);  // 总长未知：走忙碌指示。
                    }
                });
        connect(m_updater, &AppUpdater::failed, this, [this](const QString &message) {
            m_progress->setVisible(false);
            m_status->setText(message);
            m_status->setVisible(true);
            m_downloadBtn->setEnabled(true);
        });
        connect(m_updater, &AppUpdater::readyToRestart, this, [this]() {
            // 替换脚本已就绪：通知主窗口退出，脚本会覆盖旧版并重启。
            accept();
            emit installReady();
        });
    }

    m_downloadBtn->setEnabled(false);
    m_status->setText(QStringLiteral("正在下载更新…"));
    m_status->setVisible(true);
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    m_progress->setVisible(true);
    m_updater->start(m_downloadUrl);
}
