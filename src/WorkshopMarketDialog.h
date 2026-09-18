#pragma once

#include <QDialog>
#include <QUrl>

class QLabel;
class QComboBox;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QShowEvent;
class WorkshopDownloadService;
class WebWallpaperView;

class WorkshopMarketDialog final : public QDialog {
    Q_OBJECT
public:
    explicit WorkshopMarketDialog(WorkshopDownloadService *downloader,
                                   QWidget *parent = nullptr);

signals:
    void wallpaperReady(const QString &path);

private slots:
    void browseWorkshop();
    void openExternalSource();
    void downloadDirectUrl();
    void downloadCurrentPage();
    void addSource();
    void removeSource();

private:
    void showEvent(QShowEvent *event) override;
    void setBusy(bool busy);
    void loadSelectedSource();
    void loadSources();

    WorkshopDownloadService *m_downloader = nullptr;
    WebWallpaperView *m_browser = nullptr;
    QComboBox *m_sourceCombo = nullptr;
    QLineEdit *m_urlEdit = nullptr;
    QPushButton *m_downloadButton = nullptr;
    QPushButton *m_currentPageButton = nullptr;
    QPushButton *m_removeSourceButton = nullptr;
    QProgressBar *m_progress = nullptr;
    QLabel *m_status = nullptr;
    QUrl m_currentUrl;
    bool m_loadSourceAfterShow = true;
};
