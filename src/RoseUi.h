#pragma once

#include <QComboBox>
#include <QFrame>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QPushButton>
#include <QSize>
#include <QString>
#include <QWidget>

class QDialog;
class QPaintEvent;
class QTimer;
class QVBoxLayout;

namespace RoseUi {

QString styleSheet();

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
