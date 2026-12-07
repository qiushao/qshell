#pragma once

#include "core/ConfigManager.h"

#include <QApplication>
#include <QColor>
#include <QFile>
#include <QGuiApplication>
#include <QIcon>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QStyleHints>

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
            QColor(214, 221, 232), // border: #d6dde8
            QColor(191, 202, 218), // borderStrong: #bfcoda
            QColor(31, 41, 55),    // text: #1f2937
            QColor(100, 116, 139), // textMuted: #64748b
            QColor(148, 163, 184), // textDisabled: #94a3b8
            QColor(37, 99, 235),   // accent: #2563eb
            QColor(29, 78, 216),   // accentHover: #1d4ed8
            QColor(30, 64, 175),   // accentPressed: #1e40af
            QColor(232, 240, 254), // accentSoft: #e8f0fe
            QColor(255, 255, 255), // accentText: #ffffff
            QColor(255, 255, 255), // tooltipBg: #ffffff
            QColor(31, 41, 55),    // tooltipText: #1f2937
    };
}

inline ThemeColors darkColors() {
    return {
            QColor(24, 28, 36),    // window: #181c24
            QColor(33, 38, 49),    // surface: #212631
            QColor(43, 50, 64),    // surfaceAlt: #2b3240
            QColor(27, 32, 41),    // input: #1b2029
            QColor(44, 51, 66),    // button: #2c3342
            QColor(53, 62, 80),    // buttonHover: #353e50
            QColor(63, 74, 95),    // buttonPressed: #3f4a5f
            QColor(51, 59, 74),    // border: #333b4a
            QColor(68, 79, 99),    // borderStrong: #444f63
            QColor(229, 234, 242), // text: #e5eaf2
            QColor(142, 154, 175), // textMuted: #8e9aaf
            QColor(103, 115, 137), // textDisabled: #677389
            QColor(76, 139, 245),  // accent: #4c8bf5
            QColor(59, 124, 232),  // accentHover: #3b7ce8
            QColor(47, 108, 212),  // accentPressed: #2f6cd4
            QColor(38, 56, 86),    // accentSoft: #263856
            QColor(255, 255, 255), // accentText: #ffffff
            QColor(43, 49, 62),    // tooltipBg: #2b313e
            QColor(229, 234, 242), // tooltipText: #e5eaf2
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
    const QColor textMuted = blend(text, surface, 0.38);
    const QColor textDisabled = blend(text, surface, 0.56);
    const QColor accentHover = dark ? accent.darker(110) : accent.darker(115);
    const QColor accentPressed = dark ? accent.darker(122) : accent.darker(128);
    const QColor accentSoft = blend(surface, accent, dark ? 0.24 : 0.12);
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

inline bool isDark(const QString &theme = ConfigManager::instance()->globalSettings().interfaceTheme) {
    const QString normalized = normalizeInterfaceTheme(theme);
    if (normalized == QStringLiteral("dark")) {
        return true;
    }
    if (normalized == QStringLiteral("light")) {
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

inline QString loadStylesheet(const ThemeColors &colors, bool dark) {
    QFile file(QStringLiteral(":/interface.qss"));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    QString stylesheet = QString::fromUtf8(file.readAll());
    if (dark) {
        stylesheet.replace(QStringLiteral(":/images/tab_close.png"),
                           QStringLiteral(":/images/tab_close_dark.png"));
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
    } else {
        if (updatePalette) {
            QApplication::setPalette(QPalette());
        }
        colors = colorsFromPalette(QApplication::palette());
    }

    const QString stylesheet = loadStylesheet(colors, isDark(normalized));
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

inline QPixmap tintPixmap(const QPixmap &source, const QColor &color) {
    if (source.isNull()) {
        return source;
    }
    QPixmap tinted(source.size());
    tinted.setDevicePixelRatio(source.devicePixelRatio());
    tinted.fill(Qt::transparent);
    QPainter painter(&tinted);
    painter.drawPixmap(0, 0, source);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(tinted.rect(), color);
    painter.end();
    return tinted;
}

inline QIcon icon(const QString &name, bool dark = isDark()) {
    const QString path = QStringLiteral(":/images/") + name + QStringLiteral(".png");
    if (!dark || name == QStringLiteral("connect_state")) {
        return QIcon(path);
    }
    const QPixmap source(path);
    if (source.isNull()) {
        return QIcon(path);
    }
    QIcon adaptive;
    adaptive.addPixmap(tintPixmap(source, QColor(194, 207, 222)), QIcon::Normal);
    adaptive.addPixmap(tintPixmap(source, QColor(95, 106, 125)), QIcon::Disabled);
    return adaptive;
}

template<typename Apply>
void bind(QObject *owner, Apply applyFn) {
    auto *config = ConfigManager::instance();
    applyFn(isDark(config->globalSettings().interfaceTheme));
    QObject::connect(config, &ConfigManager::interfaceThemeChanged, owner,
                     [applyFn](const QString &theme) { applyFn(isDark(theme)); });
}

} // namespace InterfaceTheme
