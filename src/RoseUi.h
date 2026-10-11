#pragma once

#include <QComboBox>
#include <QColor>
#include <QFrame>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QPushButton>
#include <QSize>
#include <QString>
#include <QWidget>

class QFont;
class QDialog;
class QPainter;
class QPaintEvent;
class QRectF;
class QTimer;
class QVBoxLayout;

namespace RoseUi {

QString styleSheet();

// 应用调色板（Backdrop 边框、警示带用的是同一组）。
QColor inkColor();
QColor roseColor();
QColor lightColor();

// 画一条"警戒带"：玫瑰底 + 浅色斜条纹 + 居中文字，可带轻微倾角。
// 加载提示条、边框装饰牌都用它，保证风格一致。
void paintWarningTape(QPainter &painter, const QRectF &area, const QString &text,
                      qreal angle = 0.0);

// 同上，但斜纹会按 phase（[0,1) 的循环相位）横向滚动一格，做出"胶带在走"的动态。
// 加载提示条用它；静止的装饰牌用上面那个。
void paintWarningTapeScrolling(QPainter &painter, const QRectF &area, const QString &text,
                               qreal phase, qreal angle = 0.0);

// 应用统一的漫画字体（Black 字重的 Comic Sans），给定字号。警示带文字、标题都用它。
// 对外暴露是为了让离线预览工具（tools/TapePreview.cpp）能按同一份字体度量算字号。
QFont comicFontForSize(int pointSize);

// 项目自带的品牌字体（exe 旁的 fonts/DesktopCanvasBrand.ttf）。
// 首次调用时加载并缓存；加载失败返回空串，调用方回退到系统字体。
QString brandFontFamily();

// Comic style glyph drawn in the current rose palette, used for the header
// settings entry. Rendered at 1x/2x/3x so it stays crisp on scaled displays.
QIcon settingsIcon(int size);

enum class MessageKind { Info, Warning };

// 给 QDialog 套上与应用同色系的外壳：无边框深色圆角底 + 漫画边框 + 左上角标题牌。
// 返回内容布局（内边距与标题牌位置已处理好），把控件加进去即可；
// 原生标题栏在深色主题里很跳，所以这里统一走无边框。
QVBoxLayout *installDialogShell(QDialog *dialog, const QString &title);

// 与应用同色系的提示框，替代原生 QMessageBox。
void showMessage(QWidget *parent, const QString &title, const QString &text,
                 MessageKind kind = MessageKind::Info);

class Panel final : public QFrame {
public:
    explicit Panel(QWidget *parent = nullptr);

protected:
    void paintEvent(QPaintEvent *event) override;
};

// 保留子类只为将来单独调按钮用；外观目前仍由 styleSheet() 里的 QSS 画。
class Button final : public QPushButton {
public:
    explicit Button(const QString &text, QWidget *parent = nullptr);

protected:
    void paintEvent(QPaintEvent *event) override;
};

// 下拉框：画成面板上的凹槽（上暗下亮的反向渐变 + 内侧顶阴影），
// 右侧一块玫瑰色箭头方块。
class ComboBox final : public QComboBox {
public:
    explicit ComboBox(QWidget *parent = nullptr);

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    bool m_hovered = false;
};

class GraffitiTitle final : public QWidget {
public:
    explicit GraffitiTitle(const QString &text, QWidget *parent = nullptr);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_text;
};

class Backdrop final : public QWidget {
public:
    explicit Backdrop(QWidget *parent = nullptr);
    void setAnimating(bool enabled);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void buildPattern();

    QTimer *m_timer = nullptr;
    QTimer *m_resumeTimer = nullptr;
    // 图案是 4 种 tile 循环铺出来的，所以 4x4 块就能无缝平铺：一份固定尺寸的
    // 图案缓存可以服务任意窗口尺寸，缩放窗口不用重建。
    QPixmap m_pattern;
    qreal m_motionOffset = 0.0;
};

} // namespace RoseUi
