#include "UpdateDialog.h"
#include "UpdateChecker.h"
#include "RoseUi.h"
#include <QFont>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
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
        emit downloadRequested(m_downloadUrl);
        QDesktopServices::openUrl(QUrl(m_downloadUrl));
        accept();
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
}
