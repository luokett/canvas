#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include "ShellThemeState.h"

// Canvas 侧 → Shell 插件的控制通道（交接文档第五节阶段 2/3）。
//
// 边界：Canvas 主程序自己不做进程注入或 XAML 修改，只负责：
//   1. 按目标进程启动独立的 CanvasShellHost.exe 把插件注入进去；
//   2. 把主题状态推给那个进程里的插件（命名管道，一个进程一条）；
//   3. 目标进程重启（含 Explorer）后重新注入；
//   4. 恢复系统默认外观。
// 目标进程没运行、注入失败、管道连不上都只记日志，绝不影响壁纸播放。
class ShellHostClient : public QObject {
    Q_OBJECT
public:
    explicit ShellHostClient(QObject *parent = nullptr);

    // 宿主 exe 与插件 DLL 都在程序目录（或 shell/ 子目录）里时才算可用。
    bool available() const { return m_available; }
    QString runtimeHint() const;

    // 目标清单（任务栏与托盘都在 explorer，其余各是一个进程）。
    int targetCount() const;
    QString targetLabel(int index) const;
    QString targetProcess(int index) const;
    bool targetRunning(int index) const;
    quint32 targetMode(int index) const;

    // 用户选择：mode 见 ShellTaskbarMode。写入设置并立即应用（需要时先注入）。
    void setTargetMode(int index, quint32 mode);

    // 文件夹窗口（资源管理器）磨砂：走窗口层 API，不需要注入，用常驻看护进程跟进新窗口。
    quint32 folderMode() const { return m_folderMode; }
    void setFolderMode(quint32 mode);

    // 溢出面板（“显示隐藏的图标”）的样式，**与任务栏模式解耦**（用户建议做成独立按钮）。
    // 0 = 系统默认（不碰面板），2 = 玻璃。
    quint32 overflowMode() const { return m_overflowMode; }
    void setOverflowMode(quint32 mode);

    // 把所有改动过的目标恢复成系统默认。
    void restoreAll();
    // 完全退出前的收尾：任务栏和溢出面板的改动全在 explorer 进程的 XAML 里，
    // 进程内“猜”还原会留黑块/线条，所以必须让 explorer 重建一次。
    // 返回 true 表示已经发起了重建 —— 调用方要**晚几秒再真正退出**，
    // 否则重启后的兵底（explorer 没自己起来就手动拉一个）没人执行，用户会没任务栏。
    bool prepareExit();
    // 启动时按上次设置恢复。
    void resume();

private:
    void requestApply(int index, bool inject);
    void pushState(int index);
    void restoreTarget(int index);
    // 任务栏回到“系统默认”：杀掉资源管理器让它自己重建。
    // 改动全在 explorer 进程的 XAML 里，而原始 accent 读不回来，
    // 进程内“猜”还原会留下黑块/线条（实测）——进程重建才是零残留。
    void restartExplorer();
    void checkTargets();
    void stopFolderWatcher();
    void runHost(const QStringList &arguments);
    QString stateTextFor(int index) const;
    QString folderEffectText() const;
    // 插件还活着吗？靠宿主连管道探测（模块在 ≠ 插件在，踩过）。
    bool pluginAlive(const QString &process);
    // 异步版心跳探测：**不能同步等** —— 这个探测在 UI 线程上跑，
    // 同步等最坏能冻住界面好几秒（用户报的“溢出按钮一点都不流畅”）。
    void probePluginAsync(int index, quint32 pid);

    QString m_hostPath;
    QString m_pluginPath;
    QTimer m_watchTimer;
    QTimer m_folderWatchTimer;
    QVector<quint32> m_modes;
    QVector<quint32> m_appliedPid;  // 最近一次成功应用时的目标 pid
    quint32 m_folderMode = 0;
    quint32 m_overflowMode = 0;
    qint64 m_folderWatcherPid = 0;
    bool m_available = false;
    bool m_exited = false;
};
