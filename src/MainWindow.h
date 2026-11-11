#pragma once

#include "DesktopHost.h"
#include "WallpaperLibrary.h"
#include "update/UpdateChecker.h"

#include <QByteArray>
#include <QMainWindow>

class QListWidget;
class QLabel;
class QCloseEvent;
class QComboBox;
class QEvent;
class QFrame;
class QLineEdit;
class QMoveEvent;
class QResizeEvent;
class QProgressBar;
class QPushButton;
class QSystemTrayIcon;
class QDoubleSpinBox;
class QSlider;
class QShowEvent;
class QStackedWidget;
class QToolButton;
class QTimer;
class QWidget;
class WallpaperPlayer;
class CanvasAdjustOverlay;
class WorkshopDownloadService;
class WorkshopMarketDialog;
class ShellHostClient;
class QActionGroup;

namespace RoseUi {
class Backdrop;
}

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow();
    ~MainWindow() override;
    void importAndApplyPath(const QString &path);
    // 发布包里的内置壁纸（exe 旁边 default-wallpapers/），启动时扫一次入库。

protected:
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
    void showEvent(QShowEvent *event) override;
    void changeEvent(QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void moveEvent(QMoveEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private slots:
    void onUpdateAvailable(const UpdateInfo &info);
    void onUpdateUnavailable();
    void onNoReleasePublished();
    void onUpdateCheckFailed(const QString &error);
    void checkForUpdates();
    void importWallpaper();
    void importBundledWallpapers();
    void importFile();
    void importFolder();
    void importWorkshop();
    void removeSelected();
    void selectWallpaper();
    void applySelected();
    void stopWallpaper();
    void refreshLibrary();
    void showControlWindow();
    void createDesktopShortcut();
    void quitApplication();
    void showSupportDialog();

private:
    // 窗口/预览画布尺寸稳定后的收尾：唤醒网页视图 + 重绘预览那块 + 整窗重绘。
    void refreshAfterWindowChange();
    void importSinglePath(const QString &path);
    const WallpaperItem *selectedItem() const;
    void updateDetails(const WallpaperItem *item);
    void updatePresentationControls(const WallpaperItem *item);
    void savePresentation();
    void saveRenderPreferences();
    void saveWebAudio();
    // 同一张网页壁纸在预览和桌面各有一路 WebView2，都会发声，于是两路声音一前一后
    // 地互相干扰。这里按“桌面优先”决定哪一路出声。
    void updateWebAudioOwnership();
    void setupTrayIcon();
    void updateLibraryFilter();
    // 预览区正中那条警戒线的显隐 —— 跟着**预览播放器**走（它才知道预览里在放什么）。
    void updatePreviewLoading(bool active, const QString &message);
    void updateDesktopOcclusion();
    // 把一张壁纸挂到桌面并开始播放；成功返回 true。调用方负责错误提示。
    bool attachAndPlayDesktop(const WallpaperItem &item);
    // Explorer 重建桌面宿主后自动重挂当前壁纸，不用用户手动再点"应用壁纸"。
    void recoverDesktopIfNeeded();
    // 场景壁纸：桌面层收不到鼠标事件，这里高频轮询光标位置 + 钩子按键状态推给 WebWallGL。
    void pushScenePointerFromCursor();

    WallpaperLibrary m_library;
    DesktopHost m_desktopHost;
    RoseUi::Backdrop *m_roseBackdrop = nullptr;
    QTimer *m_moveResumeTimer = nullptr;
    WallpaperPlayer *m_previewPlayer = nullptr;
    WallpaperPlayer *m_desktopPlayer = nullptr;
    QSystemTrayIcon *m_trayIcon = nullptr;
    QListWidget *m_libraryList = nullptr;
    QLineEdit *m_librarySearch = nullptr;
    QLabel *m_libraryCount = nullptr;
    QLabel *m_statusLabel = nullptr;
    QLabel *m_titleLabel = nullptr;
    QLabel *m_infoLabel = nullptr;
    // 预览区上那条缓存提示警戒线（自绘，无外框）。
    QWidget *m_loadingPanel = nullptr;
    QWidget *m_previewSurface = nullptr;
    QWidget *m_renderPanel = nullptr;
    QComboBox *m_qualityControl = nullptr;
    QComboBox *m_frameRateControl = nullptr;
    QWidget *m_presentationPanel = nullptr;
    QDoubleSpinBox *m_speedControl = nullptr;
    QPushButton *m_resetPresentationButton = nullptr;
    QWidget *m_webAudioPanel = nullptr;
    QSlider *m_webAudioSlider = nullptr;
    QToolButton *m_webMuteButton = nullptr;
    CanvasAdjustOverlay *m_canvasOverlay = nullptr;
    WorkshopDownloadService *m_workshopDownloader = nullptr;
    WorkshopMarketDialog *m_workshopMarket = nullptr;
    UpdateChecker *m_updateChecker = nullptr;
    QTimer *m_updateTimer = nullptr;
    QTimer *m_occlusionTimer = nullptr;
    QTimer *m_scenePointerTimer = nullptr;
    // 网页壁纸的指针推送降频用的计数器（场景保持每帧，网页每 6 帧一次）。
    int m_webPointerTick = 0;
    // 上一次窗口变化是缩放还是纯拖动：决定收尾时要不要让预览重新加载。
    bool m_windowResized = false;
    QTimer *m_trayRetryTimer = nullptr;
    ShellHostClient *m_shellHost = nullptr;
    QActionGroup *m_taskbarModeActions = nullptr;
    QStackedWidget *m_pageStack = nullptr;
    QVector<QComboBox *> m_targetCombos;
    bool m_occlusionCandidate = false;
    bool m_occlusionState = false;
    int m_occlusionCandidateTicks = 0;
    // 上次自动恢复桌面壁纸的时间（毫秒），宿主持续不可用时按 5s 冷却重试。
    qint64 m_lastDesktopRecoveryMs = 0;
    bool m_updatingPresentation = false;
    bool m_trayReady = false;
    bool m_quitting = false;
    // 手动点「检查更新」时才弹结果提示，启动时的静默检查不打扰用户。
    bool m_manualUpdateCheck = false;
};
