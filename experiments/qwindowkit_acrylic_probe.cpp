#include <QAction>
#include <QApplication>
#include <QFile>
#include <QFrame>
#include <QGridLayout>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QElapsedTimer>
#include <QLabel>
#include <QLinearGradient>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QPainter>
#include <QPainterPath>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QOpenGLShaderProgram>
#include <QShowEvent>
#include <QSlider>
#include <QScreen>
#include <QStackedLayout>
#include <QSurfaceFormat>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVector2D>

#include <cmath>

#include <QWKWidgets/widgetwindowagent.h>

#include <widgetframe/windowbar.h>
#include <widgetframe/windowbutton.h>

namespace {

class FluidLightLayer final : public QOpenGLWidget, protected QOpenGLFunctions {
public:
    explicit FluidLightLayer(QWidget *parent = nullptr,
                             const QImage &background = QImage())
        : QOpenGLWidget(parent), m_background(background)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_AlwaysStackOnTop);

        m_timer.setInterval(33);
        connect(&m_timer, &QTimer::timeout, this, [this]() {
            update();
        });
        m_clock.start();
        m_timer.start();
    }

    ~FluidLightLayer() override
    {
        makeCurrent();
        if (m_backgroundTexture != 0) {
            glDeleteTextures(1, &m_backgroundTexture);
            m_backgroundTexture = 0;
        }
        delete m_program;
        m_program = nullptr;
        doneCurrent();
    }

protected:
    void initializeGL() override
    {
        initializeOpenGLFunctions();
        m_program = new QOpenGLShaderProgram;
        if (!m_background.isNull()) {
            glGenTextures(1, &m_backgroundTexture);
            glBindTexture(GL_TEXTURE_2D, m_backgroundTexture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA,
                         m_background.width(), m_background.height(), 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, m_background.constBits());
            glBindTexture(GL_TEXTURE_2D, 0);
        }
        createShaderProgram();
    }

    void resizeGL(int width, int height) override
    {
        glViewport(0, 0, width, height);
    }

    void paintGL() override
    {
        // The pure shader baseline needs an opaque GL surface; otherwise a
        // low-alpha first frame is discarded by the Windows layered window.
        glClearColor(0.018f, 0.030f, 0.055f, 0.12f);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (!m_shaderReady) {
            return;
        }

        static const GLfloat vertices[] = {
            -1.0f, -1.0f,
             1.0f, -1.0f,
            -1.0f,  1.0f,
             1.0f,  1.0f,
        };
        m_program->bind();
        m_program->setUniformValue(m_timeLocation,
                                   static_cast<float>(m_clock.elapsed() / 1000.0));
        m_program->setUniformValue(m_resolutionLocation,
                                   QVector2D(static_cast<float>(width()),
                                             static_cast<float>(height())));
        if (m_backgroundTexture != 0) {
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, m_backgroundTexture);
            m_program->setUniformValue(m_backgroundLocation, 0);
        }
        m_program->enableAttributeArray(m_positionLocation);
        m_program->setAttributeArray(m_positionLocation, GL_FLOAT, vertices, 2);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        m_program->disableAttributeArray(m_positionLocation);
        m_program->release();
        if (m_backgroundTexture != 0) {
            glBindTexture(GL_TEXTURE_2D, 0);
        }
    }

private:
    void createShaderProgram()
    {
        static constexpr const char *vertexShader = R"GLSL(
            attribute vec2 a_position;
            varying vec2 v_uv;
            void main() {
                v_uv = a_position * 0.5 + 0.5;
                gl_Position = vec4(a_position, 0.0, 1.0);
            }
        )GLSL";

        static constexpr const char *fragmentShader = R"GLSL(
            uniform float u_time;
            uniform vec2 u_resolution;
            uniform sampler2D u_background;
            varying vec2 v_uv;

            float hash21(vec2 p) {
                p = fract(p * vec2(123.34, 456.21));
                p += dot(p, p + 45.32);
                return fract(p.x * p.y);
            }

            float noise2d(vec2 p) {
                vec2 i = floor(p);
                vec2 f = fract(p);
                f = f * f * (3.0 - 2.0 * f);
                float a = hash21(i);
                float b = hash21(i + vec2(1.0, 0.0));
                float c = hash21(i + vec2(0.0, 1.0));
                float d = hash21(i + vec2(1.0, 1.0));
                return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
            }

            float fbm(vec2 p) {
                float value = 0.0;
                float amplitude = 0.5;
                for (int octave = 0; octave < 5; ++octave) {
                    value += amplitude * noise2d(p);
                    p = p * 2.03 + vec2(17.1, 9.2);
                    amplitude *= 0.5;
                }
                return value;
            }

            void main() {
                vec2 uv = v_uv;
                float time = u_time * 0.12;
                vec2 aspect = vec2(u_resolution.x / max(u_resolution.y, 1.0), 1.0);
                vec2 p = (uv - 0.5) * aspect;

                // Domain warping makes the light cells flow like refracted
                // water instead of sliding along a single animation path.
                vec2 warp = vec2(
                    fbm(p * 2.2 + vec2(time, -time * 0.7)),
                    fbm(p * 2.0 + vec2(-time * 0.55, time)));
                vec2 fluid = p * 3.0 + (warp - 0.5) * 1.6;
                float broad = fbm(fluid + vec2(time * 0.4, -time * 0.24));
                float detail = fbm(fluid * 2.1 - vec2(time * 0.25, time * 0.18));

                // Broken, soft caustic pools. The double threshold avoids
                // contour lines and leaves only the luminous intersections.
                float caustic = smoothstep(0.58, 0.82, broad)
                              * smoothstep(0.46, 0.72, detail);
                caustic *= smoothstep(0.24, 0.82, uv.y);

                // Wide shafts of light are attenuated with depth and gently
                // displaced by the same fluid field.
                float bentX = uv.x + (warp.x - 0.5) * 0.12;
                float shaftA = exp(-pow((bentX - 0.18) / 0.13, 2.0));
                float shaftB = exp(-pow((bentX - 0.47) / 0.16, 2.0));
                float shaftC = exp(-pow((bentX - 0.74) / 0.14, 2.0));
                float shafts = (shaftA + shaftB + shaftC) * smoothstep(0.02, 0.52, uv.y);
                shafts *= 0.35 + 0.65 * smoothstep(0.42, 0.88, broad);

                vec3 teal = vec3(0.30, 0.92, 0.84);
                vec3 blue = vec3(0.48, 0.68, 1.0);
                vec3 warm = vec3(1.0, 0.66, 0.50);
                vec3 shaftColor = mix(teal, blue, smoothstep(0.22, 0.64, uv.x));
                shaftColor = mix(shaftColor, warm, smoothstep(0.62, 0.92, uv.x));
                vec3 color = mix(shaftColor, vec3(0.78, 1.0, 0.96), caustic);

                // A very restrained ambient field keeps the light readable
                // while leaving the interior optically transparent.
                float ambient = 0.10 + 0.16 * broad + 0.06 * detail;
                vec3 ambientColor = mix(teal, blue,
                                        smoothstep(0.08, 0.88, uv.x));
                ambientColor = mix(ambientColor, warm,
                                   smoothstep(0.72, 0.98, uv.x) * 0.38);
                color = mix(ambientColor * 0.22, color,
                            smoothstep(0.22, 0.78, broad));

                // Broad surface sheen adds a soft glass texture without
                // introducing graphic lines or geometric patterns.
                float sheenA = exp(-pow((broad - 0.66) / 0.18, 2.0));
                float sheenB = exp(-pow((detail - 0.58) / 0.22, 2.0));
                float sheen = sheenA * sheenB * smoothstep(0.16, 0.86, uv.y);
                color = mix(color, vec3(0.92, 1.0, 0.98), sheen * 0.42);

                float edge = smoothstep(0.0, 0.12, uv.x)
                           * smoothstep(0.0, 0.12, 1.0 - uv.x)
                           * smoothstep(0.0, 0.08, uv.y)
                           * smoothstep(0.0, 0.08, 1.0 - uv.y);
                float alpha = (ambient * 0.035 + caustic * 0.22
                               + shafts * 0.09 + sheen * 0.035) * edge;

                // The program frame is a continuous optical volume, not a
                // painted outline. Distance from the four window edges gives
                // a broad transparent halo plus a tighter Fresnel rim.
                float edgeDistance = min(min(uv.x, 1.0 - uv.x),
                                         min(uv.y, 1.0 - uv.y));
                float halo = exp(-pow(edgeDistance / 0.030, 2.0));
                float fresnel = exp(-pow((edgeDistance - 0.010) / 0.006, 2.0));
                float edgeNoise = noise2d(p * 10.0 + vec2(time * 0.12,
                                                           -time * 0.08));
                vec3 refractedEdge = mix(vec3(0.62, 0.94, 1.0),
                                         vec3(0.82, 1.0, 0.94),
                                         smoothstep(0.18, 0.76, uv.x));
                refractedEdge = mix(refractedEdge, vec3(1.0, 0.68, 0.48),
                                    smoothstep(0.72, 1.0, uv.x) * 0.42);
                vec2 bgUv = vec2(uv.x, 1.0 - uv.y);
                vec2 bend = (warp - 0.5) * 0.048 * (halo + fresnel * 2.2);
                // Chromatic dispersion: each channel travels through a
                // slightly different optical path at the glass edge.
                vec2 bendRed = bend * 1.22 + vec2(0.0025, -0.0010);
                vec2 bendGreen = bend * 0.98;
                vec2 bendBlue = bend * 0.76 + vec2(-0.0020, 0.0015);
                vec3 refractedDesktop = vec3(
                    texture2D(u_background, clamp(bgUv + bendRed, 0.0, 1.0)).r,
                    texture2D(u_background, clamp(bgUv + bendGreen, 0.0, 1.0)).g,
                    texture2D(u_background, clamp(bgUv + bendBlue, 0.0, 1.0)).b);
                refractedEdge = mix(refractedEdge,
                                    refractedDesktop * 1.12 + vec3(0.04),
                                    (halo * 0.18 + fresnel * 0.42));
                vec3 spectral = vec3(1.0, 0.18, 0.05) * (1.0 - uv.x)
                              + vec3(0.08, 0.72, 1.0) * uv.x;
                float dispersion = fresnel * (0.34 + 0.12 * edgeNoise);
                color += spectral * dispersion * 0.24;
                color += refractedEdge * (halo * 0.10 + fresnel * 0.34)
                         * (0.90 + edgeNoise * 0.10);
                alpha += halo * 0.045 + fresnel * 0.16;
                float grain = (hash21(gl_FragCoord.xy + u_time) - 0.5) * 0.008;
                color += grain;
                gl_FragColor = vec4(color, clamp(alpha, 0.0, 0.38));
            }
        )GLSL";

        const bool vertexOk = m_program->addShaderFromSourceCode(
            QOpenGLShader::Vertex, vertexShader);
        const bool fragmentOk = m_program->addShaderFromSourceCode(
            QOpenGLShader::Fragment, fragmentShader);
        m_shaderReady = vertexOk && fragmentOk && m_program->link();
        if (!m_shaderReady) {
            qWarning().noquote() << "fluid shader initialization failed:"
                                 << m_program->log();
            return;
        }
        m_positionLocation = m_program->attributeLocation("a_position");
        m_timeLocation = m_program->uniformLocation("u_time");
        m_resolutionLocation = m_program->uniformLocation("u_resolution");
        m_backgroundLocation = m_program->uniformLocation("u_background");
    }

    QOpenGLShaderProgram *m_program = nullptr;
    QTimer m_timer;
    QElapsedTimer m_clock;
    int m_positionLocation = -1;
    int m_timeLocation = -1;
    int m_resolutionLocation = -1;
    int m_backgroundLocation = -1;
    bool m_shaderReady = false;
    QImage m_background;
    GLuint m_backgroundTexture = 0;
};

class LiquidGlassPanel final : public QFrame {
public:
    explicit LiquidGlassPanel(QWidget *parent = nullptr)
        : QFrame(parent)
    {
        setAttribute(Qt::WA_TranslucentBackground);
        setAutoFillBackground(false);
        auto *halo = new QGraphicsDropShadowEffect(this);
        halo->setBlurRadius(18.0);
        halo->setOffset(0.0, 0.0);
        halo->setColor(QColor(164, 241, 233, 72));
        setGraphicsEffect(halo);
        setProperty("glass-alpha", 8);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF bounds = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
        const qreal radius = objectName() == QStringLiteral("glass-surface") ? 20.0 : 18.0;
        QPainterPath shape;
        shape.addRoundedRect(bounds, radius, radius);

        const int glassAlpha = qBound(4, property("glass-alpha").toInt(), 24);

        QLinearGradient body(bounds.topLeft(), bounds.bottomRight());
        body.setColorAt(0.0, QColor(255, 255, 255, glassAlpha + 5));
        body.setColorAt(0.42, QColor(216, 242, 243, qMax(2, glassAlpha / 3)));
        body.setColorAt(1.0, QColor(132, 177, 187, qMax(1, glassAlpha / 3)));
        painter.fillPath(shape, body);

        // A second, almost invisible sheen makes the surface feel curved
        // without turning the panel into an opaque card.
        QLinearGradient sheen(bounds.topLeft(), bounds.bottomRight());
        sheen.setColorAt(0.0, QColor(255, 255, 255, 11));
        sheen.setColorAt(0.28, QColor(255, 255, 255, 0));
        sheen.setColorAt(0.72, QColor(116, 221, 215, 3));
        sheen.setColorAt(1.0, QColor(44, 95, 119, 0));
        painter.save();
        painter.setClipPath(shape);
        painter.setCompositionMode(QPainter::CompositionMode_Screen);
        painter.fillPath(shape, sheen);
        painter.restore();

    }
};

class GlassWindowChrome final : public QWidget {
public:
    explicit GlassWindowChrome(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_TranslucentBackground);
        setAutoFillBackground(false);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF outer = QRectF(rect()).adjusted(3.0, 3.0, -3.0, -3.0);
        const qreal radius = 3.0;
        QPainterPath silhouette;
        silhouette.addRoundedRect(outer, radius, radius);

        // Only a nearly invisible body remains. The drop shadow effect above
        // supplies a soft halo without drawing a visible outline.
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(255, 255, 255, 2));
        painter.drawPath(silhouette);
    }

};

QFrame *makePanel(QWidget *parent, const QString &objectName)
{
    auto *panel = new LiquidGlassPanel(parent);
    panel->setObjectName(objectName);
    return panel;
}

QLabel *makeLabel(QWidget *parent, const QString &text, const QString &objectName)
{
    auto *label = new QLabel(text, parent);
    label->setObjectName(objectName);
    return label;
}

} // namespace

class AcrylicProbe final : public QMainWindow {
public:
    AcrylicProbe()
    {
        // Windows only creates a layered translucent top-level window when
        // the frameless hint is present before the native handle is created.
        setWindowFlags(Qt::FramelessWindowHint | Qt::Window);
        setAttribute(Qt::WA_DontCreateNativeAncestors);
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_NoSystemBackground);
        setAutoFillBackground(false);
        setObjectName(QStringLiteral("probe-window"));

        {
        // Keep this probe as the original pure shader canvas. The workbench
        // widgets below remain available for the next UI pass, but are not
        // created in the baseline visual mode.
        m_pureShaderMode = true;
        m_windowAgent = new QWK::WidgetWindowAgent(this);
        m_windowAgent->setup(this);
        m_windowAgent->setWindowAttribute(QStringLiteral("acrylic-material"), false);
        m_windowAgent->setWindowAttribute(QStringLiteral("dwm-blur"), true);
        auto *canvas = new QWidget(this);
        canvas->setObjectName(QStringLiteral("shader-canvas"));
        auto *stack = new QStackedLayout(canvas);
        stack->setStackingMode(QStackedLayout::StackAll);
        stack->setContentsMargins(0, 0, 0, 0);

        QImage desktopBackground;
        if (QScreen *screen = QGuiApplication::primaryScreen()) {
            desktopBackground = screen->grabWindow(0).toImage()
                .convertToFormat(QImage::Format_RGBA8888);
        }
        m_flow = new FluidLightLayer(canvas, desktopBackground);
        stack->addWidget(m_flow);

        auto *overlay = new QWidget(canvas);
        overlay->setObjectName(QStringLiteral("shader-overlay"));
        overlay->setAttribute(Qt::WA_TranslucentBackground);
        overlay->setAutoFillBackground(false);
        auto *overlayLayout = new QVBoxLayout(overlay);
        overlayLayout->setContentsMargins(22, 18, 22, 18);
        overlayLayout->setSpacing(0);

        auto *topBar = makePanel(overlay, QStringLiteral("shader-topbar"));
        topBar->setFixedHeight(58);
        auto *topLayout = new QHBoxLayout(topBar);
        topLayout->setContentsMargins(18, 8, 10, 8);
        topLayout->setSpacing(10);
        auto *brand = makeLabel(topBar, QStringLiteral("FLUID GLASS"),
                                QStringLiteral("shader-brand"));
        topLayout->addWidget(brand);
        topLayout->addWidget(makeLabel(topBar, QStringLiteral("LIVE SHADER"),
                                       QStringLiteral("shader-caption")));
        topLayout->addStretch();
        auto *status = makeLabel(topBar, QStringLiteral("COLOR FLOW"),
                                 QStringLiteral("shader-status"));
        status->setAlignment(Qt::AlignCenter);
        topLayout->addWidget(status);
        auto *minimize = new QToolButton(topBar);
        minimize->setObjectName(QStringLiteral("shader-window-button"));
        minimize->setIcon(style()->standardIcon(QStyle::SP_TitleBarMinButton));
        minimize->setToolTip(QStringLiteral("Minimize"));
        topLayout->addWidget(minimize);
        auto *close = new QToolButton(topBar);
        close->setObjectName(QStringLiteral("shader-window-button"));
        close->setIcon(style()->standardIcon(QStyle::SP_TitleBarCloseButton));
        close->setToolTip(QStringLiteral("Close"));
        topLayout->addWidget(close);
        connect(minimize, &QToolButton::clicked, this, &QWidget::showMinimized);
        connect(close, &QToolButton::clicked, this, &QWidget::close);
        overlayLayout->addWidget(topBar);
        overlayLayout->addStretch(1);

        auto *bottomBar = makePanel(overlay, QStringLiteral("shader-bottombar"));
        bottomBar->setFixedHeight(52);
        auto *bottomLayout = new QHBoxLayout(bottomBar);
        bottomLayout->setContentsMargins(18, 7, 18, 7);
        bottomLayout->setSpacing(8);
        bottomLayout->addWidget(makeLabel(bottomBar, QStringLiteral("LIQUID LIGHT FIELD"),
                                          QStringLiteral("shader-bottom-title")));
        bottomLayout->addStretch();
        bottomLayout->addWidget(makeLabel(bottomBar, QStringLiteral("OPENGL 2.1"),
                                          QStringLiteral("shader-bottom-meta")));
        overlayLayout->addWidget(bottomBar);
        stack->addWidget(overlay);

        setCentralWidget(canvas);
        loadStyleSheet();
        setMinimumSize(820, 560);
        resize(minimumSize());
        return;
        }

        installWindowAgent();

        auto *canvas = new QWidget(this);
        canvas->setObjectName(QStringLiteral("probe-canvas"));
        auto *stack = new QStackedLayout(canvas);
        stack->setStackingMode(QStackedLayout::StackAll);
        stack->setContentsMargins(0, 0, 0, 0);

        auto *content = new QWidget(canvas);
        content->setObjectName(QStringLiteral("probe-content"));
        auto *root = new QHBoxLayout(content);
        root->setContentsMargins(20, 16, 20, 18);
        root->setSpacing(12);
        stack->addWidget(content);

        auto *sidebar = makePanel(content, QStringLiteral("sidebar-panel"));
        sidebar->setFixedWidth(182);
        auto *sidebarLayout = new QVBoxLayout(sidebar);
        sidebarLayout->setContentsMargins(14, 16, 14, 14);
        sidebarLayout->setSpacing(8);
        auto *brand = makeLabel(sidebar, QStringLiteral("DESKTOP CANVAS"),
                                QStringLiteral("sidebar-brand"));
        sidebarLayout->addWidget(brand);
        sidebarLayout->addWidget(makeLabel(sidebar, QStringLiteral("Wallpaper studio"),
                                           QStringLiteral("sidebar-subtitle")));
        auto *separator = new QFrame(sidebar);
        separator->setObjectName(QStringLiteral("sidebar-separator"));
        separator->setFrameShape(QFrame::HLine);
        sidebarLayout->addSpacing(8);
        sidebarLayout->addWidget(separator);

        const QVector<QPair<QString, QStyle::StandardPixmap>> actions = {
            {QStringLiteral("Library"), QStyle::SP_DirIcon},
            {QStringLiteral("Scenes"), QStyle::SP_FileDialogDetailedView},
            {QStringLiteral("Appearance"), QStyle::SP_ComputerIcon},
        };
        for (int index = 0; index < actions.size(); ++index) {
            auto *button = new QToolButton(sidebar);
            button->setObjectName(index == 0 ? QStringLiteral("nav-active")
                                             : QStringLiteral("nav-button"));
            button->setText(actions.at(index).first);
            button->setIcon(style()->standardIcon(actions.at(index).second));
            button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            button->setCheckable(true);
            button->setChecked(index == 0);
            sidebarLayout->addWidget(button);
        }
        sidebarLayout->addStretch(1);
        sidebarLayout->addWidget(makeLabel(sidebar, QStringLiteral("Material preview"),
                                           QStringLiteral("sidebar-caption")));
        root->addWidget(sidebar);

        auto *workspace = new QWidget(content);
        workspace->setObjectName(QStringLiteral("workspace"));
        auto *workspaceLayout = new QVBoxLayout(workspace);
        workspaceLayout->setContentsMargins(0, 0, 0, 0);
        workspaceLayout->setSpacing(12);
        root->addWidget(workspace, 1);

        auto *header = makePanel(workspace, QStringLiteral("hero-panel"));
        header->setFixedHeight(68);
        auto *headerLayout = new QHBoxLayout(header);
        headerLayout->setContentsMargins(18, 12, 14, 12);
        auto *headerCopy = new QVBoxLayout;
        headerCopy->setSpacing(1);
        headerCopy->addWidget(makeLabel(header, QStringLiteral("WORKSPACE"),
                                        QStringLiteral("eyebrow")));
        headerCopy->addWidget(makeLabel(header, QStringLiteral("Desktop Canvas"),
                                        QStringLiteral("hero-title")));
        headerLayout->addLayout(headerCopy, 1);
        m_materialPill = makeLabel(header, QStringLiteral("GLASS ACTIVE"),
                                   QStringLiteral("material-pill"));
        m_materialPill->setAlignment(Qt::AlignCenter);
        headerLayout->addWidget(m_materialPill, 0, Qt::AlignVCenter);
        workspaceLayout->addWidget(header);

        auto *stage = makePanel(workspace, QStringLiteral("stage-panel"));
        auto *stageLayout = new QVBoxLayout(stage);
        stageLayout->setContentsMargins(14, 12, 14, 12);
        stageLayout->setSpacing(6);
        auto *stageHeader = new QHBoxLayout;
        stageHeader->addWidget(makeLabel(stage, QStringLiteral("Live preview"),
                                         QStringLiteral("section-title")));
        stageHeader->addStretch();
        stageHeader->addWidget(makeLabel(stage, QStringLiteral("DESKTOP"),
                                         QStringLiteral("live-pill")));
        stageLayout->addLayout(stageHeader);

        auto *glassSurface = makePanel(stage, QStringLiteral("glass-surface"));
        auto *glassLayout = new QVBoxLayout(glassSurface);
        glassLayout->setContentsMargins(18, 16, 18, 16);
        glassLayout->setSpacing(6);
        glassLayout->addWidget(makeLabel(glassSurface, QStringLiteral("Wallpaper surface"),
                                         QStringLiteral("surface-title")));
        glassLayout->addWidget(makeLabel(glassSurface, QStringLiteral("Transparent material with live desktop depth"),
                                         QStringLiteral("surface-copy")));
        glassLayout->addStretch(1);
        auto *surfaceFooter = new QHBoxLayout;
        surfaceFooter->addWidget(makeLabel(glassSurface, QStringLiteral("DWM blur"),
                                           QStringLiteral("surface-meta")));
        surfaceFooter->addStretch();
        surfaceFooter->addWidget(makeLabel(glassSurface, QStringLiteral("Depth + refraction"),
                                           QStringLiteral("surface-meta-accent")));
        glassLayout->addLayout(surfaceFooter);
        stageLayout->addWidget(glassSurface, 1);
        // The direct OpenGL widget is deliberately bounded to the preview's
        // empty middle plane. This preserves native OpenGL visibility while
        // keeping the navigation, labels, and controls as normal widgets.
        m_flow = new FluidLightLayer(glassSurface);
        positionFlow();
        workspaceLayout->addWidget(stage, 1);

        auto *controls = makePanel(workspace, QStringLiteral("control-panel"));
        auto *controlsLayout = new QHBoxLayout(controls);
        controlsLayout->setContentsMargins(14, 8, 10, 8);
        controlsLayout->setSpacing(8);
        controlsLayout->addWidget(makeLabel(controls, QStringLiteral("Material depth"),
                                            QStringLiteral("control-label")));
        auto *strength = new QSlider(Qt::Horizontal, controls);
        strength->setRange(4, 20);
        strength->setValue(m_tintAlpha);
        strength->setToolTip(QStringLiteral("Material depth"));
        controlsLayout->addWidget(strength, 1);
        auto *reset = new QToolButton(controls);
        reset->setObjectName(QStringLiteral("quiet-button"));
        reset->setIcon(style()->standardIcon(QStyle::SP_BrowserReload));
        reset->setToolTip(QStringLiteral("Reset material depth"));
        reset->setAutoRaise(true);
        controlsLayout->addWidget(reset);
        connect(reset, &QToolButton::clicked, strength, [strength]() { strength->setValue(8); });
        connect(strength, &QSlider::valueChanged, this, [this](int value) {
            m_tintAlpha = static_cast<quint8>(qBound(4, value, 20));
            applyAccentOnly(true);
        });
        workspaceLayout->addWidget(controls);

        setCentralWidget(canvas);
        loadStyleSheet();
        setWindowTitle(QStringLiteral("QWindowKit Acrylic Probe"));
        setMinimumSize(820, 560);
        resize(minimumSize());
    }

protected:
    void showEvent(QShowEvent *event) override
    {
        QMainWindow::showEvent(event);
        if (m_pureShaderMode) {
            if (m_flow && m_flow->parentWidget()) {
                m_flow->setGeometry(m_flow->parentWidget()->rect());
            }
            m_flow->update();
            return;
        }
        if (m_flow) {
            positionFlow();
            m_flow->raise();
            m_flow->update();
        }
        if (m_materialAttempted) {
            return;
        }
        m_materialAttempted = true;
        QTimer::singleShot(0, this, [this]() { applyMaterial(true); });
    }

    void resizeEvent(QResizeEvent *event) override
    {
        QMainWindow::resizeEvent(event);
        if (m_pureShaderMode) {
            if (m_flow && m_flow->parentWidget()) {
                m_flow->setGeometry(m_flow->parentWidget()->rect());
            }
            return;
        }
        positionFlow();
    }

private:
    void positionFlow()
    {
        if (!m_flow || !m_flow->parentWidget()) {
            return;
        }
        QWidget *surface = m_flow->parentWidget();
        const int topInset = 54;
        const int bottomInset = 52;
        m_flow->setGeometry(QRect(18, topInset,
                                  qMax(1, surface->width() - 36),
                                  qMax(1, surface->height() - topInset - bottomInset)));
    }

    void applyMaterial(bool highTransparency)
    {
#ifdef Q_OS_WIN
        bool qwindowKitApplied = false;
        bool tuned = false;
        if (highTransparency) {
            // Use QWindowKit's real Windows blur path as the glass backdrop.
            // The public Acrylic backdrop has a fixed opaque tint on this
            // machine, while DWM blur preserves the desktop underneath.
            const bool acrylicDisabled = m_windowAgent->setWindowAttribute(
                QStringLiteral("acrylic-material"), false);
            const bool blurApplied = m_windowAgent->setWindowAttribute(
                QStringLiteral("dwm-blur"), true);
            qwindowKitApplied = acrylicDisabled && blurApplied;
            tuned = blurApplied;
        } else {
            m_windowAgent->setWindowAttribute(QStringLiteral("dwm-blur"), false);
            qwindowKitApplied = m_windowAgent->setWindowAttribute(
                QStringLiteral("acrylic-material"), true);
        }
#else
        const bool qwindowKitApplied = m_windowAgent->setWindowAttribute(
            QStringLiteral("acrylic-material"), true);
        const bool tuned = false;
#endif
        m_materialPill->setText(tuned ? QStringLiteral("DWM BLUR + GLASS")
                                      : QStringLiteral("SYSTEM ACRYLIC"));
        qInfo().noquote() << "qwindowkit acrylic-material=" << qwindowKitApplied
                          << "dwm-blur=" << tuned
                          << "high-transparency=" << tuned
                          << "winId=" << QString::number(winId(), 16);
        updateGlassPanels();
        update();
    }

    void applyAccentOnly(bool enabled)
    {
        m_materialPill->setText(enabled ? QStringLiteral("DWM BLUR + GLASS")
                                        : QStringLiteral("SYSTEM ACRYLIC"));
        updateGlassPanels();
        update();
    }

    void updateGlassPanels()
    {
        const auto panels = findChildren<LiquidGlassPanel *>();
        for (LiquidGlassPanel *panel : panels) {
            panel->setProperty("glass-alpha", static_cast<int>(m_tintAlpha));
            panel->update();
        }
    }

    void installWindowAgent()
    {
        m_windowAgent = new QWK::WidgetWindowAgent(this);
        m_windowAgent->setup(this);

        auto *menuBar = new QMenuBar(this);
        auto *materialMenu = menuBar->addMenu(QStringLiteral("Material"));
        auto *highTransparencyAction = materialMenu->addAction(QStringLiteral("High transparency"));
        highTransparencyAction->setCheckable(true);
        highTransparencyAction->setChecked(true);
        connect(highTransparencyAction, &QAction::toggled, this,
                [this](bool enabled) { applyMaterial(enabled); });

        auto *titleLabel = new QLabel(this);
        titleLabel->setObjectName(QStringLiteral("win-title-label"));
        titleLabel->setAlignment(Qt::AlignCenter);

        auto *iconButton = new QWK::WindowButton();
        iconButton->setObjectName(QStringLiteral("icon-button"));
        auto *pinButton = new QWK::WindowButton();
        pinButton->setObjectName(QStringLiteral("pin-button"));
        pinButton->setCheckable(true);
        pinButton->setProperty("system-button", true);
        auto *minButton = new QWK::WindowButton();
        minButton->setObjectName(QStringLiteral("min-button"));
        minButton->setProperty("system-button", true);
        auto *maxButton = new QWK::WindowButton();
        maxButton->setObjectName(QStringLiteral("max-button"));
        maxButton->setCheckable(true);
        maxButton->setProperty("system-button", true);
        auto *closeButton = new QWK::WindowButton();
        closeButton->setObjectName(QStringLiteral("close-button"));
        closeButton->setProperty("system-button", true);

        auto *windowBar = new QWK::WindowBar(this);
        windowBar->setMenuBar(menuBar);
        windowBar->setTitleLabel(titleLabel);
        windowBar->setIconButton(iconButton);
        windowBar->setPinButton(pinButton);
        windowBar->setMinButton(minButton);
        windowBar->setMaxButton(maxButton);
        windowBar->setCloseButton(closeButton);
        windowBar->setHostWidget(this);
        m_windowAgent->setTitleBar(windowBar);
        m_windowAgent->setHitTestVisible(menuBar, true);
        m_windowAgent->setHitTestVisible(pinButton, true);
        m_windowAgent->setSystemButton(QWK::WindowAgentBase::WindowIcon, iconButton);
        m_windowAgent->setSystemButton(QWK::WindowAgentBase::Minimize, minButton);
        m_windowAgent->setSystemButton(QWK::WindowAgentBase::Maximize, maxButton);
        m_windowAgent->setSystemButton(QWK::WindowAgentBase::Close, closeButton);
        setMenuWidget(windowBar);

        connect(windowBar, &QWK::WindowBar::pinRequested, this, [this, pinButton](bool pin) {
            setWindowFlag(Qt::WindowStaysOnTopHint, pin);
            show();
            pinButton->setChecked(pin);
        });
        connect(windowBar, &QWK::WindowBar::minimizeRequested, this, &QWidget::showMinimized);
        connect(windowBar, &QWK::WindowBar::maximizeRequested, this,
                [this](bool maximize) { maximize ? showMaximized() : showNormal(); });
        connect(windowBar, &QWK::WindowBar::closeRequested, this, &QWidget::close);
    }

    void loadStyleSheet()
    {
        QFile qss(QStringLiteral(":/dark-style.qss"));
        if (!qss.open(QIODevice::ReadOnly | QIODevice::Text)) {
            return;
        }
        setStyleSheet(QString::fromUtf8(qss.readAll()) + QStringLiteral(
            "QMainWindow#probe-window, QWidget#probe-canvas, QWidget#probe-content, QWidget#workspace { background-color: transparent; }"
            "QMainWindow#probe-window[custom-style=true] { background-color: transparent; }"
            "QFrame#sidebar-panel, QFrame#hero-panel, QFrame#stage-panel, QFrame#control-panel { background-color: transparent; border: none; }"
            "QFrame#sidebar-panel { background-color: transparent; }"
            "QLabel#sidebar-brand, QLabel#eyebrow { color: rgba(180,247,235,215); font-size: 11px; font-weight: 700; }"
            "QLabel#sidebar-subtitle, QLabel#sidebar-caption { color: rgba(230,240,246,135); }"
            "QFrame#sidebar-separator { border: none; background-color: rgba(255,255,255,30); max-height: 1px; }"
            "QToolButton#nav-button, QToolButton#nav-active { min-height: 38px; padding: 0 10px; border: 1px solid transparent; border-radius: 10px; text-align: left; color: rgba(240,247,250,180); background: transparent; }"
            "QToolButton#nav-button:hover { background: rgba(255,255,255,20); border-color: rgba(255,255,255,30); }"
            "QToolButton#nav-active { color: rgba(235,255,249,240); background: rgba(118,227,213,28); border-color: rgba(145,244,230,70); }"
             "QLabel#hero-title { color: rgba(255,255,255,238); font-size: 20px; font-weight: 600; }"
             "QLabel#hero-subtitle { color: rgba(229,241,246,158); }"
             "QLabel#material-pill, QLabel#live-pill { color: rgba(220,255,249,235); background: rgba(98,226,209,20); border: 1px solid rgba(166,247,232,72); border-radius: 11px; padding: 5px 9px; font-size: 10px; font-weight: 700; }"
             "QLabel#live-pill { padding: 4px 8px; }"
            "QLabel#section-title { color: rgba(248,253,255,220); font-size: 14px; font-weight: 600; }"
            "QFrame#glass-surface { background: transparent; border: none; }"
            "QLabel#surface-title { color: rgba(255,255,255,230); font-size: 17px; font-weight: 600; }"
            "QLabel#surface-copy, QLabel#surface-meta { color: rgba(228,241,245,145); }"
            "QLabel#surface-meta-accent { color: rgba(156,242,224,210); }"
            "QLabel#control-label { color: rgba(231,244,247,170); }"
             "QToolButton#quiet-button { min-width: 30px; min-height: 30px; border: 1px solid rgba(255,255,255,42); border-radius: 9px; background: rgba(255,255,255,12); }"
             "QToolButton#quiet-button:hover { background: rgba(255,255,255,24); border-color: rgba(175,244,232,95); }"
            "QSlider::groove:horizontal { height: 4px; background: rgba(255,255,255,34); border-radius: 2px; }"
            "QSlider::sub-page:horizontal { background: rgba(132,235,220,185); border-radius: 2px; }"
            "QSlider::handle:horizontal { width: 14px; margin: -5px 0; border-radius: 7px; background: rgba(235,255,250,230); }"
            "QWidget#shader-canvas, QWidget#shader-overlay { background: transparent; }"
            "QLabel#shader-brand { color: rgba(245,255,253,245); font-size: 15px; font-weight: 700; letter-spacing: 1px; }"
            "QLabel#shader-caption { color: rgba(218,245,242,150); font-size: 10px; letter-spacing: 1px; }"
            "QLabel#shader-status { color: rgba(218,255,247,235); background: rgba(94,224,207,18); border: none; border-radius: 12px; padding: 5px 10px; font-size: 10px; font-weight: 700; }"
            "QToolButton#shader-window-button { min-width: 30px; min-height: 30px; border: none; border-radius: 10px; background: rgba(255,255,255,10); }"
            "QToolButton#shader-window-button:hover { background: rgba(164,249,235,42); }"
            "QLabel#shader-bottom-title { color: rgba(241,255,253,215); font-size: 11px; font-weight: 600; letter-spacing: 1px; }"
            "QLabel#shader-bottom-meta { color: rgba(211,245,242,145); font-size: 10px; letter-spacing: 1px; }"));
        setProperty("custom-style", true);
        style()->polish(this);
    }

    QWK::WidgetWindowAgent *m_windowAgent = nullptr;
    FluidLightLayer *m_flow = nullptr;
    bool m_pureShaderMode = false;
    QLabel *m_materialPill = nullptr;
    quint8 m_tintAlpha = 8;
    bool m_materialAttempted = false;
};

int main(int argc, char *argv[])
{
    QApplication application(argc, argv);
    AcrylicProbe window;
    window.show();
    return application.exec();
}
