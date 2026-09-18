#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QWidget>

class RawTransparencyWindow final : public QWidget {
public:
    RawTransparencyWindow()
    {
        setWindowFlags(Qt::FramelessWindowHint | Qt::Tool);
        setAttribute(Qt::WA_TranslucentBackground, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setAutoFillBackground(false);
        resize(640, 400);
        move(120, 120);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        // The rest of the window is deliberately never painted. Only this
        // low-alpha panel should cover the desktop.
        const QRectF panel = QRectF(rect()).adjusted(24.0, 24.0, -24.0, -24.0);
        painter.setPen(QPen(QColor(255, 255, 255, 170), 1.0));
        painter.setBrush(QColor(75, 210, 200, 72));
        painter.drawRoundedRect(panel, 24.0, 24.0);

        painter.setPen(QColor(255, 255, 255, 230));
        painter.drawText(panel.adjusted(28.0, 24.0, -28.0, -24.0),
                         Qt::AlignLeft | Qt::AlignTop,
                         QStringLiteral("RAW QT TRANSPARENCY"));
        painter.setPen(QColor(235, 255, 252, 190));
        painter.drawText(panel.adjusted(28.0, 62.0, -28.0, -24.0),
                         Qt::AlignLeft | Qt::AlignTop,
                         QStringLiteral("Desktop should be visible outside and through this panel."));
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            m_dragOffset = event->globalPosition().toPoint() - frameGeometry().topLeft();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (event->buttons() & Qt::LeftButton) {
            move(event->globalPosition().toPoint() - m_dragOffset);
            event->accept();
            return;
        }
        QWidget::mouseMoveEvent(event);
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Escape) {
            close();
            return;
        }
        QWidget::keyPressEvent(event);
    }

private:
    QPoint m_dragOffset;
};

int main(int argc, char *argv[])
{
    QApplication application(argc, argv);
    RawTransparencyWindow window;
    window.show();
    return application.exec();
}
