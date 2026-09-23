#include "WorkshopMarketDialog.h"

#include "WebWallpaperView.h"
#include "WorkshopDownloadService.h"

#include <QComboBox>
#include <QDesktopServices>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>
#include <QShowEvent>
#include <QTimer>

#include <limits>

namespace {
const QString kSourcesKey = QStringLiteral("wallpaperSources/items");

QStringList defaultSources()
{
    return {QStringLiteral("https://moewalls.com/")};
}

bool isHttpsUrl(const QUrl &url)
{
    return url.isValid()
        && url.host().isEmpty() == false
        && url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0;
}

bool isMoewallsPage(const QUrl &url)
{
    const QString host = url.host().toLower();
    return (host == QStringLiteral("moewalls.com")
            || host == QStringLiteral("www.moewalls.com"))
        && !url.path().isEmpty() && url.path() != QStringLiteral("/");
}
}

WorkshopMarketDialog::WorkshopMarketDialog(WorkshopDownloadService *downloader,
                                           QWidget *parent)
    : QDialog(parent), m_downloader(downloader)
{
    setWindowTitle(QStringLiteral("壁纸来源中心"));
    resize(940, 720);
    setMinimumSize(820, 660);
    setStyleSheet(QStringLiteral(
        "QDialog { background: #0b0f12; color: #e9eeee; }"
        "QLabel#marketEyebrow { color: #69cfc2; font-size: 11px; font-weight: 700; }"
        "QLabel#marketTitle { color: #f5f7f6; font-size: 23px; font-weight: 700; }"
        "QLabel#marketDescription { color: #89969a; }"
        "QFrame#marketBar { background: #151a1f; border: 1px solid #293138; border-radius: 9px; }"
        "QLabel#marketStatus { color: #9aa8ab; padding: 2px 1px; }"
        "QPushButton { min-height: 34px; padding: 0 13px; border: 1px solid #39444b; border-radius: 7px; background: #1b2228; color: #e9eeee; }"
        "QPushButton:hover { background: #242d34; border-color: #58666d; }"
        "QPushButton:pressed { background: #12181c; }"
        "QPushButton:disabled { color: #5f6a6e; background: #14191c; border-color: #252d31; }"
        "QPushButton#marketDownload { background: #e8b96b; color: #17120a; border-color: #e8b96b; font-weight: 650; }"
        "QPushButton#marketDownload:hover { background: #f4cb82; border-color: #f4cb82; }"
        "QPushButton#marketPageDownload { background: #183332; color: #8ee8dc; border-color: #2d6861; font-weight: 600; }"
        "QPushButton#marketPageDownload:hover { background: #214541; border-color: #4b9b90; }"
        "QLineEdit, QComboBox { min-height: 34px; border: 1px solid #39444b; border-radius: 7px; padding: 0 10px; background: #0f1418; color: #e9eeee; selection-background-color: #3d6d68; }"
        "QLineEdit:hover, QComboBox:hover { border-color: #56666d; }"
        "QLineEdit:focus, QComboBox:focus { border-color: #69cfc2; }"
        "QComboBox QAbstractItemView { background: #171e23; color: #e9eeee; border: 1px solid #39444b; selection-background-color: #285653; }"
        "QProgressBar { border: 0; background: #293138; border-radius: 3px; }"
        "QProgressBar::chunk { background: #69cfc2; border-radius: 3px; }"));

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(26, 22, 26, 22);
    layout->setSpacing(13);

    auto *header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 2);
    auto *heading = new QVBoxLayout;
    heading->setSpacing(3);
    auto *eyebrow = new QLabel(QStringLiteral("DESKTOP CANVAS  /  SOURCES"), this);
    eyebrow->setObjectName(QStringLiteral("marketEyebrow"));
    auto *title = new QLabel(QStringLiteral("壁纸来源中心"), this);
    title->setObjectName(QStringLiteral("marketTitle"));
    heading->addWidget(eyebrow);
    heading->addWidget(title);
    header->addLayout(heading);
    header->addStretch();
    auto *sourceHint = new QLabel(QStringLiteral("公开网页 · HTTPS"), this);
    sourceHint->setObjectName(QStringLiteral("marketEyebrow"));
    header->addWidget(sourceHint, 0, Qt::AlignTop);
    layout->addLayout(header);

    auto *description = new QLabel(
        QStringLiteral("浏览公开壁纸网站。支持打开 Moewalls 详情页一键下载，也可以粘贴图片或视频 HTTPS 直链。"),
        this);
    description->setObjectName(QStringLiteral("marketDescription"));
    description->setWordWrap(true);
    layout->addWidget(description);

    m_browser = new WebWallpaperView(this);
    m_browser->setProfileName(QStringLiteral("market"));
    m_browser->setMinimumHeight(410);
    layout->addWidget(m_browser, 1);

    auto *sourceBar = new QFrame(this);
    sourceBar->setObjectName(QStringLiteral("marketBar"));
    auto *sourceLayout = new QHBoxLayout(sourceBar);
    sourceLayout->setContentsMargins(10, 9, 10, 9);
    sourceLayout->setSpacing(8);
    m_sourceCombo = new QComboBox(this);
    m_sourceCombo->setMinimumWidth(300);
    auto *addSourceButton = new QPushButton(QStringLiteral("添加网址"), this);
    addSourceButton->setIcon(style()->standardIcon(QStyle::SP_FileDialogNewFolder));
    m_removeSourceButton = new QPushButton(QStringLiteral("删除网址"), this);
    m_removeSourceButton->setIcon(style()->standardIcon(QStyle::SP_TrashIcon));
    auto *browseButton = new QPushButton(QStringLiteral("打开网址"), this);
    browseButton->setIcon(style()->standardIcon(QStyle::SP_DirOpenIcon));
    sourceLayout->addWidget(m_sourceCombo, 1);
    sourceLayout->addWidget(addSourceButton);
    sourceLayout->addWidget(m_removeSourceButton);
    sourceLayout->addWidget(browseButton);
    layout->addWidget(sourceBar);

    auto *downloadBar = new QFrame(this);
    downloadBar->setObjectName(QStringLiteral("marketBar"));
    auto *downloadLayout = new QHBoxLayout(downloadBar);
    downloadLayout->setContentsMargins(10, 9, 10, 9);
    downloadLayout->setSpacing(8);
    m_urlEdit = new QLineEdit(this);
    m_urlEdit->setPlaceholderText(QStringLiteral("粘贴图片或视频的 HTTPS 直链"));
    m_urlEdit->setClearButtonEnabled(true);
    m_downloadButton = new QPushButton(QStringLiteral("下载并导入"), this);
    m_downloadButton->setObjectName(QStringLiteral("marketDownload"));
    m_downloadButton->setIcon(style()->standardIcon(QStyle::SP_DialogSaveButton));
    m_currentPageButton = new QPushButton(QStringLiteral("下载当前页"), this);
    m_currentPageButton->setObjectName(QStringLiteral("marketPageDownload"));
    m_currentPageButton->setIcon(style()->standardIcon(QStyle::SP_ArrowDown));
    m_currentPageButton->setEnabled(false);
    downloadLayout->addWidget(m_urlEdit, 1);
    downloadLayout->addWidget(m_currentPageButton);
    downloadLayout->addWidget(m_downloadButton);
    layout->addWidget(downloadBar);

    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 0);
    m_progress->setTextVisible(false);
    m_progress->setFixedHeight(6);
    m_progress->hide();
    layout->addWidget(m_progress);

    m_status = new QLabel(
        QStringLiteral("请选择网址，或打开 Moewalls 壁纸详情页后点击“下载当前页”。"), this);
    m_status->setObjectName(QStringLiteral("marketStatus"));
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    connect(browseButton, &QPushButton::clicked, this, &WorkshopMarketDialog::browseWorkshop);
    connect(addSourceButton, &QPushButton::clicked, this, &WorkshopMarketDialog::addSource);
    connect(m_removeSourceButton, &QPushButton::clicked, this, &WorkshopMarketDialog::removeSource);
    connect(m_sourceCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this] { loadSelectedSource(); });
    connect(m_downloadButton, &QPushButton::clicked,
            this, &WorkshopMarketDialog::downloadDirectUrl);
    connect(m_currentPageButton, &QPushButton::clicked,
            this, &WorkshopMarketDialog::downloadCurrentPage);

    connect(m_downloader, &WorkshopDownloadService::progress, this,
            [this](qint64 received, qint64 total) {
        m_progress->show();
        if (total > 0 && total <= std::numeric_limits<int>::max()) {
            m_progress->setRange(0, static_cast<int>(total));
            m_progress->setValue(received > std::numeric_limits<int>::max()
                                     ? std::numeric_limits<int>::max()
                                     : static_cast<int>(received));
        } else {
            m_progress->setRange(0, 0);
        }
    });
    connect(m_downloader, &WorkshopDownloadService::completed, this,
            [this](const QString &path) {
        setBusy(false);
        m_status->setText(QStringLiteral("已下载并准备导入：%1").arg(path));
        emit wallpaperReady(path);
    });
    connect(m_downloader, &WorkshopDownloadService::failed, this,
            [this](const QString &message) {
        setBusy(false);
        m_status->setText(message);
    });
    connect(m_browser, &WebWallpaperView::loadFailed, this,
            [this](const QString &message) { m_status->setText(message); });
    connect(m_browser, &WebWallpaperView::loadReady, this, [this] {
        m_status->setText(QStringLiteral("页面已打开。Moewalls 详情页可直接点击“下载当前页”。"));
    });
    connect(m_browser, &WebWallpaperView::urlChanged, this,
            [this](const QUrl &url) {
        m_currentUrl = url;
        m_currentPageButton->setEnabled(isMoewallsPage(url));
    });

    loadSources();
}

void WorkshopMarketDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    if (!m_loadSourceAfterShow) return;

    m_loadSourceAfterShow = false;
    // WebView2 owns a native child window, so create it after the dialog has
    // a visible HWND and the layout has calculated the browser bounds.
    QTimer::singleShot(0, this, [this] {
        if (isVisible()) loadSelectedSource();
    });
}

void WorkshopMarketDialog::browseWorkshop()
{
    openExternalSource();
}

void WorkshopMarketDialog::openExternalSource()
{
    if (!m_currentUrl.isValid()) {
        loadSelectedSource();
        return;
    }

    if (QDesktopServices::openUrl(m_currentUrl)) {
        m_status->setText(QStringLiteral("已在系统浏览器打开：%1").arg(m_currentUrl.toString()));
    } else {
        m_status->setText(QStringLiteral("系统浏览器无法打开网址：%1").arg(m_currentUrl.toString()));
    }
}

void WorkshopMarketDialog::downloadDirectUrl()
{
    const QString input = m_urlEdit->text().trimmed();
    if (input.isEmpty()) {
        m_status->setText(QStringLiteral("请先粘贴文件的 HTTPS 直链。"));
        return;
    }
    setBusy(true);
    m_status->setText(QStringLiteral("正在下载壁纸文件..."));
    m_downloader->downloadUrl(input);
}

void WorkshopMarketDialog::downloadCurrentPage()
{
    if (!isMoewallsPage(m_currentUrl)) {
        m_status->setText(QStringLiteral("请先打开 Moewalls 的具体壁纸详情页。"));
        return;
    }
    setBusy(true);
    m_status->setText(QStringLiteral("正在读取 Moewalls 下载信息..."));
    m_downloader->downloadMoewallsPage(m_currentUrl.toString());
}

void WorkshopMarketDialog::setBusy(bool busy)
{
    m_urlEdit->setEnabled(!busy);
    m_downloadButton->setEnabled(!busy);
    m_currentPageButton->setEnabled(!busy && isMoewallsPage(m_currentUrl));
    m_sourceCombo->setEnabled(!busy);
    m_removeSourceButton->setEnabled(!busy && m_sourceCombo->count() > 1);
    if (busy) m_progress->show();
    else m_progress->hide();
}

void WorkshopMarketDialog::loadSources()
{
    m_sourceCombo->clear();
    QSettings settings;
    QStringList sources = settings.value(kSourcesKey).toStringList();
    if (sources.isEmpty() || sources.first().contains(QLatin1Char('|'))) {
        sources = defaultSources();
        settings.setValue(kSourcesKey, sources);
    }

    for (const QString &entry : sources) {
        const QUrl url(entry.trimmed());
        if (!isHttpsUrl(url)) continue;
        m_sourceCombo->addItem(url.toString(), url);
    }
    m_removeSourceButton->setEnabled(m_sourceCombo->count() > 1);
}

void WorkshopMarketDialog::loadSelectedSource()
{
    if (!isVisible()) {
        m_loadSourceAfterShow = true;
        return;
    }
    if (!m_sourceCombo || m_sourceCombo->currentIndex() < 0) return;
    const QUrl url = QUrl::fromUserInput(m_sourceCombo->currentText().trimmed());
    if (!isHttpsUrl(url)) return;
    m_currentUrl = url;
    m_currentPageButton->setEnabled(isMoewallsPage(url));
    m_browser->loadUrl(url);
}

void WorkshopMarketDialog::addSource()
{
    bool ok = false;
    const QString address = QInputDialog::getText(
        this, QStringLiteral("添加壁纸网址"), QStringLiteral("请输入 HTTPS 网站地址："),
        QLineEdit::Normal, QStringLiteral("https://"), &ok).trimmed();
    const QUrl url = QUrl::fromUserInput(address);
    if (!ok || !isHttpsUrl(url)) {
        m_status->setText(QStringLiteral("请输入有效的 HTTPS 网站地址。"));
        return;
    }

    QSettings settings;
    QStringList sources = settings.value(kSourcesKey).toStringList();
    if (sources.contains(url.toString())) {
        m_sourceCombo->setCurrentIndex(sources.indexOf(url.toString()));
        return;
    }
    sources.append(url.toString());
    settings.setValue(kSourcesKey, sources);
    loadSources();
    m_sourceCombo->setCurrentIndex(m_sourceCombo->count() - 1);
}

void WorkshopMarketDialog::removeSource()
{
    if (m_sourceCombo->count() <= 1) return;
    const int index = m_sourceCombo->currentIndex();
    if (index < 0) return;
    QSettings settings;
    QStringList sources = settings.value(kSourcesKey).toStringList();
    if (index >= sources.size()) return;
    sources.removeAt(index);
    settings.setValue(kSourcesKey, sources);
    loadSources();
    loadSelectedSource();
}
