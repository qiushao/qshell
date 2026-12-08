#pragma once

#include "core/ConfigManager.h"

#include <QApplication>
#include <QColor>
#include <QFile>
#include <QGuiApplication>
#include <QIcon>
#include <QIconEngine>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QProxyStyle>
#include <QStyleHints>
#include <QStyleOption>
#include <QSvgRenderer>
#include <cmath>
#include <utility>

namespace InterfaceTheme {

struct ThemeColors {
    QColor window;
    QColor surface;
    QColor surfaceAlt;
    QColor input;
    QColor button;
    QColor buttonHover;
    QColor buttonPressed;
    QColor border;
    QColor borderStrong;
    QColor text;
    QColor textMuted;
    QColor textDisabled;
    QColor accent;
    QColor accentHover;
    QColor accentPressed;
    QColor accentSoft;
    QColor accentText;
    QColor tooltipBg;
    QColor tooltipText;
};

inline bool &applyingFlag() {
    static bool applying = false;
    return applying;
}

inline bool isApplying() {
    return applyingFlag();
}

inline QColor blend(const QColor &base, const QColor &overlay, double overlayWeight) {
    const double baseWeight = 1.0 - overlayWeight;
    return QColor(qRound(base.red() * baseWeight + overlay.red() * overlayWeight),
                  qRound(base.green() * baseWeight + overlay.green() * overlayWeight),
                  qRound(base.blue() * baseWeight + overlay.blue() * overlayWeight));
}

inline ThemeColors lightColors() {
    return {
            QColor(242, 244, 248), // window: #f2f4f8
            QColor(255, 255, 255), // surface: #ffffff
            QColor(232, 237, 244), // surfaceAlt: #e8edf4
            QColor(255, 255, 255), // input: #ffffff
            QColor(238, 242, 247), // button: #eef2f7
            QColor(226, 232, 240), // buttonHover: #e2e8f0
            QColor(211, 220, 232), // buttonPressed: #d3dce8
            QColor(207, 214, 224), // border: #cfd6e0
            QColor(179, 191, 207), // borderStrong: #b3bfcf
            QColor(11, 15, 25),    // text: #0b0f19
            QColor(55, 65, 81),    // textMuted: #374151
            QColor(140, 150, 165), // textDisabled: #8c96a5
            QColor(37, 99, 235),   // accent: #2563eb
            QColor(29, 78, 216),   // accentHover: #1d4ed8
            QColor(30, 64, 175),   // accentPressed: #1e40af
            QColor(219, 234, 254), // accentSoft: #dbeafe
            QColor(255, 255, 255), // accentText: #ffffff
            QColor(255, 255, 255), // tooltipBg: #ffffff
            QColor(11, 15, 25),    // tooltipText: #0b0f19
    };
}

inline ThemeColors darkColors() {
    return {
            QColor(18, 21, 27),    // window: #12151b
            QColor(26, 30, 38),    // surface: #1a1e26
            QColor(38, 43, 54),    // surfaceAlt: #262b36
            QColor(21, 24, 31),    // input: #15181f
            QColor(39, 45, 56),    // button: #272d38
            QColor(50, 57, 71),    // buttonHover: #323947
            QColor(61, 70, 87),    // buttonPressed: #3d4657
            QColor(52, 60, 74),    // border: #343c4a
            QColor(72, 83, 104),   // borderStrong: #485368
            QColor(248, 250, 252), // text: #f8fafc
            QColor(190, 198, 211), // textMuted: #bec6d3
            QColor(115, 126, 145), // textDisabled: #737e91
            QColor(76, 139, 245),  // accent: #4c8bf5
            QColor(59, 124, 232),  // accentHover: #3b7ce8
            QColor(47, 108, 212),  // accentPressed: #2f6cd4
            QColor(45, 70, 110),   // accentSoft: #2d466e
            QColor(255, 255, 255), // accentText: #ffffff
            QColor(38, 43, 54),    // tooltipBg: #262b36
            QColor(248, 250, 252), // tooltipText: #f8fafc
    };
}

inline ThemeColors warmColors() {
    return {
            QColor(244, 239, 230), // window: #f4efe6
            QColor(251, 248, 243), // surface: #fbf8f3
            QColor(235, 227, 213), // surfaceAlt: #ebe3d5
            QColor(255, 253, 249), // input: #fffdf9
            QColor(239, 232, 220), // button: #efe8dc
            QColor(229, 218, 200), // buttonHover: #e5dac8
            QColor(216, 201, 178), // buttonPressed: #d8c9b2
            QColor(216, 203, 182), // border: #d8cbb6
            QColor(192, 174, 148), // borderStrong: #c0ae94
            QColor(24, 16, 9),     // text: #181009
            QColor(74, 59, 46),    // textMuted: #4a3b2e
            QColor(158, 141, 123), // textDisabled: #9e8d7b
            QColor(184, 86, 30),   // accent: #b8561e
            QColor(162, 73, 23),   // accentHover: #a24917
            QColor(138, 60, 18),   // accentPressed: #8a3c12
            QColor(242, 220, 198), // accentSoft: #f2dcc6
            QColor(255, 255, 255), // accentText: #ffffff
            QColor(255, 253, 249), // tooltipBg: #fffdf9
            QColor(24, 16, 9),     // tooltipText: #181009
    };
}

inline ThemeColors colorsFromPalette(const QPalette &palette) {
    const QColor window = palette.color(QPalette::Window);
    const QColor base = palette.color(QPalette::Base);
    const QColor text = palette.color(QPalette::Text);
    const QColor accent = palette.color(QPalette::Highlight);
    const QColor accentText = palette.color(QPalette::HighlightedText);
    const bool dark = window.lightness() < palette.color(QPalette::WindowText).lightness();

    const QColor surface = base.isValid() ? base : window;
    const QColor surfaceAlt = blend(surface, text, dark ? 0.08 : 0.06);
    const QColor input = dark ? blend(surface, QColor(0, 0, 0), 0.14) : surface;
    const QColor button = blend(surface, text, dark ? 0.10 : 0.05);
    const QColor buttonHover = blend(surface, text, dark ? 0.16 : 0.10);
    const QColor buttonPressed = blend(surface, text, dark ? 0.22 : 0.16);
    const QColor border = blend(surface, text, dark ? 0.16 : 0.14);
    const QColor borderStrong = blend(surface, text, dark ? 0.26 : 0.24);
    const QColor textMuted = blend(text, surface, 0.30);
    const QColor textDisabled = blend(text, surface, 0.56);
    const QColor accentHover = dark ? accent.darker(110) : accent.darker(115);
    const QColor accentPressed = dark ? accent.darker(122) : accent.darker(128);
    const QColor accentSoft = blend(surface, accent, dark ? 0.30 : 0.18);
    const QColor tooltipBg = palette.color(QPalette::ToolTipBase);
    const QColor tooltipText = palette.color(QPalette::ToolTipText);
    return {
            window, surface, surfaceAlt, input, button, buttonHover, buttonPressed,
            border, borderStrong, text, textMuted, textDisabled,
            accent, accentHover, accentPressed, accentSoft, accentText,
            tooltipBg, tooltipText,
    };
}

inline QPalette buildPalette(const ThemeColors &colors, bool dark) {
    QPalette palette;
    palette.setColor(QPalette::Window, colors.window);
    palette.setColor(QPalette::WindowText, colors.text);
    palette.setColor(QPalette::Base, colors.input);
    palette.setColor(QPalette::AlternateBase, colors.surfaceAlt);
    palette.setColor(QPalette::ToolTipBase, colors.tooltipBg);
    palette.setColor(QPalette::ToolTipText, colors.tooltipText);
    palette.setColor(QPalette::Text, colors.text);
    palette.setColor(QPalette::PlaceholderText, colors.textMuted);
    palette.setColor(QPalette::Button, colors.button);
    palette.setColor(QPalette::ButtonText, colors.text);
    palette.setColor(QPalette::BrightText, colors.accentText);
    palette.setColor(QPalette::Light, dark ? colors.buttonHover : colors.surface);
    palette.setColor(QPalette::Midlight, colors.border);
    palette.setColor(QPalette::Mid, colors.borderStrong);
    palette.setColor(QPalette::Dark, dark ? QColor(14, 17, 22) : colors.textMuted);
    palette.setColor(QPalette::Shadow, dark ? QColor(10, 12, 16) : colors.borderStrong);
    palette.setColor(QPalette::Highlight, colors.accent);
    palette.setColor(QPalette::HighlightedText, colors.accentText);
    palette.setColor(QPalette::Link, colors.accent);
    palette.setColor(QPalette::LinkVisited, dark ? QColor(178, 141, 255) : QColor(124, 58, 237));

    palette.setColor(QPalette::Disabled, QPalette::WindowText, colors.textDisabled);
    palette.setColor(QPalette::Disabled, QPalette::Text, colors.textDisabled);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, colors.textDisabled);
    palette.setColor(QPalette::Disabled, QPalette::Base, colors.surfaceAlt);
    palette.setColor(QPalette::Disabled, QPalette::Button, colors.surfaceAlt);
    palette.setColor(QPalette::Disabled, QPalette::Highlight, colors.border);
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, colors.textMuted);
    return palette;
}

inline QPalette lightPalette() {
    return buildPalette(lightColors(), false);
}

inline QPalette darkPalette() {
    return buildPalette(darkColors(), true);
}

inline QPalette warmPalette() {
    return buildPalette(warmColors(), false);
}

inline bool isDark(const QString &theme = ConfigManager::instance()->globalSettings().interfaceTheme) {
    const QString normalized = normalizeInterfaceTheme(theme);
    if (normalized == QStringLiteral("dark")) {
        return true;
    }
    if (normalized == QStringLiteral("light") || normalized == QStringLiteral("warm")) {
        return false;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (const auto *hints = QGuiApplication::styleHints()) {
        if (hints->colorScheme() == Qt::ColorScheme::Dark) {
            return true;
        }
        if (hints->colorScheme() == Qt::ColorScheme::Light) {
            return false;
        }
    }
#endif
    const QPalette palette = qApp != nullptr ? QApplication::palette() : QPalette();
    return palette.color(QPalette::Window).lightness() < palette.color(QPalette::WindowText).lightness();
}

inline QString loadStylesheet(const ThemeColors &colors, bool dark, bool warm = false) {
    QFile file(QStringLiteral(":/interface.qss"));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    QString stylesheet = QString::fromUtf8(file.readAll());
    if (dark) {
        stylesheet.replace(QStringLiteral(":/icons/tab_close.svg"),
                           QStringLiteral(":/icons/tab_close_dark.svg"));
        stylesheet.replace(QStringLiteral(":/icons/chevron_down.svg"),
                           QStringLiteral(":/icons/chevron_down_dark.svg"));
    } else if (warm) {
        stylesheet.replace(QStringLiteral(":/icons/tab_close.svg"),
                           QStringLiteral(":/icons/tab_close_warm.svg"));
        stylesheet.replace(QStringLiteral(":/icons/chevron_down.svg"),
                           QStringLiteral(":/icons/chevron_down_warm.svg"));
    }
    stylesheet.replace(QStringLiteral("{{window}}"), colors.window.name());
    stylesheet.replace(QStringLiteral("{{surface}}"), colors.surface.name());
    stylesheet.replace(QStringLiteral("{{surfaceAlt}}"), colors.surfaceAlt.name());
    stylesheet.replace(QStringLiteral("{{input}}"), colors.input.name());
    stylesheet.replace(QStringLiteral("{{button}}"), colors.button.name());
    stylesheet.replace(QStringLiteral("{{buttonHover}}"), colors.buttonHover.name());
    stylesheet.replace(QStringLiteral("{{buttonPressed}}"), colors.buttonPressed.name());
    stylesheet.replace(QStringLiteral("{{border}}"), colors.border.name());
    stylesheet.replace(QStringLiteral("{{borderStrong}}"), colors.borderStrong.name());
    stylesheet.replace(QStringLiteral("{{text}}"), colors.text.name());
    stylesheet.replace(QStringLiteral("{{textMuted}}"), colors.textMuted.name());
    stylesheet.replace(QStringLiteral("{{textDisabled}}"), colors.textDisabled.name());
    stylesheet.replace(QStringLiteral("{{accent}}"), colors.accent.name());
    stylesheet.replace(QStringLiteral("{{accentHover}}"), colors.accentHover.name());
    stylesheet.replace(QStringLiteral("{{accentPressed}}"), colors.accentPressed.name());
    stylesheet.replace(QStringLiteral("{{accentSoft}}"), colors.accentSoft.name());
    stylesheet.replace(QStringLiteral("{{accentText}}"), colors.accentText.name());
    stylesheet.replace(QStringLiteral("{{tooltipBg}}"), colors.tooltipBg.name());
    stylesheet.replace(QStringLiteral("{{tooltipText}}"), colors.tooltipText.name());
    return stylesheet;
}

inline void applyClassPalettes(const QPalette &palette) {
    for (const char *className : {
                 "QWidget", "QAbstractItemView", "QAbstractScrollArea", "QTextEdit", "QPlainTextEdit",
                 "QLineEdit", "QComboBox", "QSpinBox", "QPushButton", "QToolButton", "QCheckBox",
                 "QRadioButton", "QLabel", "QGroupBox", "QMenu", "QMenuBar", "QTabBar", "QTabWidget",
                 "QHeaderView", "QToolTip", "QDialog", "QDockWidget", "QToolBar"}) {
        QApplication::setPalette(palette, className);
    }
}

class MenuCheckProxyStyle final : public QProxyStyle {
public:
    explicit MenuCheckProxyStyle(const QString &key) : QProxyStyle(key) {
        QFile file(QStringLiteral(":/icons/menu_check.svg"));
        if (file.open(QIODevice::ReadOnly)) {
            svgTemplate_ = file.readAll();
        }
    }

    void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                       const QWidget *widget = nullptr) const override {
        if (element == PE_IndicatorMenuCheckMark && option != nullptr && painter != nullptr &&
            !svgTemplate_.isEmpty()) {
            const bool enabled = (option->state & State_Enabled) != 0;
            const QColor color = option->palette.color(
                    enabled ? QPalette::Active : QPalette::Disabled, QPalette::Text);
            QByteArray svg = svgTemplate_;
            svg.replace("currentColor", color.name().toLatin1());
            QSvgRenderer renderer(svg);
            const qreal dpr =
                    painter->device() != nullptr ? painter->device()->devicePixelRatioF() : 1.0;
            const qreal sidePx = std::round(13.0 * dpr);
            const QPointF originPx = painter->deviceTransform().map(QPointF(0.0, 0.0));
            const QPointF centerPx = painter->deviceTransform().map(QRectF(option->rect).center());
            const QRectF target((std::round(centerPx.x() - sidePx / 2.0) - originPx.x()) / dpr,
                                (std::round(centerPx.y() - sidePx / 2.0) - originPx.y()) / dpr,
                                sidePx / dpr, sidePx / dpr);
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            renderer.render(painter, target);
            painter->restore();
            return;
        }
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }

private:
    QByteArray svgTemplate_;
};

inline void ensureMenuCheckStyle() {
    if (qApp == nullptr || qApp->property("_qshellMenuCheckStyle").toBool()) {
        return;
    }
    if (!qApp->styleSheet().isEmpty()) {
        qApp->setStyleSheet(QString());
    }
    const QString baseKey = qApp->style() != nullptr ? qApp->style()->name() : QString();
    qApp->setStyle(new MenuCheckProxyStyle(baseKey));
    qApp->setProperty("_qshellMenuCheckStyle", true);
}

inline void apply(const QString &theme, bool updatePalette = true) {
    if (qApp == nullptr) {
        return;
    }
    struct Guard {
        bool previous;
        Guard() : previous(applyingFlag()) {
            applyingFlag() = true;
        }
        ~Guard() {
            applyingFlag() = previous;
        }
    };
    const Guard guard;
    ensureMenuCheckStyle();

    const QString normalized = normalizeInterfaceTheme(theme);
    ThemeColors colors;
    if (normalized == QStringLiteral("dark")) {
        colors = darkColors();
        if (updatePalette) {
            const QPalette palette = buildPalette(colors, true);
            QApplication::setPalette(palette);
            applyClassPalettes(palette);
        }
    } else if (normalized == QStringLiteral("light")) {
        colors = lightColors();
        if (updatePalette) {
            const QPalette palette = buildPalette(colors, false);
            QApplication::setPalette(palette);
            applyClassPalettes(palette);
        }
    } else if (normalized == QStringLiteral("warm")) {
        colors = warmColors();
        if (updatePalette) {
            const QPalette palette = buildPalette(colors, false);
            QApplication::setPalette(palette);
            applyClassPalettes(palette);
        }
    } else {
        if (updatePalette) {
            QApplication::setPalette(QPalette());
        }
        colors = colorsFromPalette(QApplication::palette());
    }

    const QString stylesheet =
            loadStylesheet(colors, isDark(normalized), normalized == QStringLiteral("warm"));
    if (qApp->styleSheet() == stylesheet) {
        qApp->setStyleSheet(QString());
    }
    qApp->setStyleSheet(stylesheet);
}

inline void refreshSystemTheme() {
    if (qApp == nullptr || isApplying()) {
        return;
    }
    auto *config = ConfigManager::instance();
    const QString theme = normalizeInterfaceTheme(config->globalSettings().interfaceTheme);
    if (theme != QStringLiteral("system")) {
        return;
    }
    struct Guard {
        Guard() {
            applyingFlag() = true;
        }
        ~Guard() {
            applyingFlag() = false;
        }
    };
    const Guard guard;
    apply(theme, false);
    emit config->interfaceThemeChanged(theme);
}

class ThemedSvgIconEngine final : public QIconEngine {
public:
    ThemedSvgIconEngine(QByteArray normalSvg, QByteArray disabledSvg)
        : normalSvg_(std::move(normalSvg)), disabledSvg_(std::move(disabledSvg)) {}

    void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State state) override {
        Q_UNUSED(state)
        if (rect.isEmpty()) {
            return;
        }
        const int side = qMin(rect.width(), rect.height());
        const QRect target(rect.x() + (rect.width() - side) / 2,
                           rect.y() + (rect.height() - side) / 2, side, side);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        QSvgRenderer renderer(mode == QIcon::Disabled ? disabledSvg_ : normalSvg_);
        renderer.render(painter, QRectF(target));
        painter->restore();
    }

    QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state,
                         qreal scale) override {
        Q_UNUSED(state)
        if (size.isEmpty()) {
            return {};
        }
        const qreal dpr = scale > 0.0 ? scale : 1.0;
        // Qt 6 passes `size` already in physical pixels (logicalSize * scale).
        QPixmap pixmap(size);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        paint(&painter, QRect(QPoint(0, 0), size), mode, state);
        painter.end();
        pixmap.setDevicePixelRatio(dpr);
        return pixmap;
    }

    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override {
        return scaledPixmap(size, mode, state, 1.0);
    }

    QIconEngine *clone() const override {
        return new ThemedSvgIconEngine(*this);
    }

    QString key() const override {
        return QStringLiteral("ThemedSvgIconEngine");
    }

private:
    QByteArray normalSvg_;
    QByteArray disabledSvg_;
};

inline std::pair<QColor, QColor> iconColors(const QString &name, bool dark, bool warm) {
    const QColor softDisabled =
            dark ? QColor(82, 92, 110) : (warm ? QColor(194, 180, 165) : QColor(182, 192, 206));
    if (name == QStringLiteral("category")) {
        return {dark ? QColor(229, 170, 78) : (warm ? QColor(204, 128, 40) : QColor(217, 143, 43)),
                softDisabled};
    }
    if (name == QStringLiteral("file")) {
        return {dark ? QColor(148, 166, 192) : (warm ? QColor(108, 117, 130) : QColor(107, 128, 158)),
                softDisabled};
    }
    if (name == QStringLiteral("disconnect") || name == QStringLiteral("disconnect_state")) {
        return {dark ? QColor(235, 112, 112) : (warm ? QColor(204, 82, 68) : QColor(220, 86, 86)),
                softDisabled};
    }
    if (name == QStringLiteral("paste") || name == QStringLiteral("clear") ||
        name == QStringLiteral("setting")) {
        return {dark ? QColor(156, 173, 198) : (warm ? QColor(96, 104, 116) : QColor(82, 102, 128)),
                softDisabled};
    }
    if (dark && name == QStringLiteral("settings_terminal")) {
        return {QColor(156, 173, 198), softDisabled}; // #9cadc6 / #525c6e
    }
    if (dark) {
        return {QColor(226, 232, 240), QColor(95, 106, 125)}; // #e2e8f0 / #5f6a7d
    }
    if (warm) {
        return {QColor(59, 42, 28), QColor(178, 161, 144)}; // #3b2a1c / #b2a190
    }
    return {QColor(31, 41, 55), QColor(156, 163, 175)}; // #1f2937 / #9ca3af
}

// Icons are Bootstrap Icons SVGs (https://icons.getbootstrap.com, MIT license) using
// `currentColor`, which is replaced by a theme color and rendered directly via QIconEngine
// at native resolution.
inline QIcon icon(const QString &name, bool dark = isDark()) {
    QFile file(QStringLiteral(":/icons/") + name + QStringLiteral(".svg"));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QByteArray svg = file.readAll();
    const bool warm =
            !dark && normalizeInterfaceTheme(ConfigManager::instance()->globalSettings().interfaceTheme) ==
                             QStringLiteral("warm");
    const auto [normal, disabled] = iconColors(name, dark, warm);
    QByteArray normalSvg = svg;
    normalSvg.replace("currentColor", normal.name().toLatin1());
    QByteArray disabledSvg = svg;
    disabledSvg.replace("currentColor", disabled.name().toLatin1());
    return QIcon(new ThemedSvgIconEngine(std::move(normalSvg), std::move(disabledSvg)));
}

template<typename Apply>
void bind(QObject *owner, Apply applyFn) {
    auto *config = ConfigManager::instance();
    applyFn(isDark(config->globalSettings().interfaceTheme));
    QObject::connect(config, &ConfigManager::interfaceThemeChanged, owner,
                     [applyFn](const QString &theme) { applyFn(isDark(theme)); });
}

} // namespace InterfaceTheme
