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

inline bool &applyingFlag() {
    static bool applying = false;
    return applying;
}

inline bool isApplying() {
    return applyingFlag();
}

inline QPalette lightPalette() {
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(244, 246, 249));
    palette.setColor(QPalette::WindowText, QColor(31, 41, 55));
    palette.setColor(QPalette::Base, QColor(255, 255, 255));
    palette.setColor(QPalette::AlternateBase, QColor(238, 242, 247));
    palette.setColor(QPalette::ToolTipBase, QColor(255, 255, 255));
    palette.setColor(QPalette::ToolTipText, QColor(31, 41, 55));
    palette.setColor(QPalette::Text, QColor(31, 41, 55));
    palette.setColor(QPalette::PlaceholderText, QColor(107, 114, 128));
    palette.setColor(QPalette::Button, QColor(248, 250, 252));
    palette.setColor(QPalette::ButtonText, QColor(31, 41, 55));
    palette.setColor(QPalette::BrightText, QColor(255, 255, 255));
    palette.setColor(QPalette::Light, QColor(255, 255, 255));
    palette.setColor(QPalette::Midlight, QColor(216, 224, 234));
    palette.setColor(QPalette::Mid, QColor(148, 163, 184));
    palette.setColor(QPalette::Dark, QColor(100, 116, 139));
    palette.setColor(QPalette::Shadow, QColor(203, 213, 225));
    palette.setColor(QPalette::Highlight, QColor(37, 99, 235));
    palette.setColor(QPalette::HighlightedText, QColor(255, 255, 255));
    palette.setColor(QPalette::Link, QColor(37, 99, 235));
    palette.setColor(QPalette::LinkVisited, QColor(124, 58, 237));

    palette.setColor(QPalette::Disabled, QPalette::WindowText, QColor(148, 163, 184));
    palette.setColor(QPalette::Disabled, QPalette::Text, QColor(148, 163, 184));
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(148, 163, 184));
    palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor(203, 213, 225));
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, QColor(100, 116, 139));
    return palette;
}

inline QPalette darkPalette() {
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(27, 31, 39));
    palette.setColor(QPalette::WindowText, QColor(229, 234, 242));
    palette.setColor(QPalette::Base, QColor(35, 40, 51));
    palette.setColor(QPalette::AlternateBase, QColor(45, 52, 66));
    palette.setColor(QPalette::ToolTipBase, QColor(43, 49, 62));
    palette.setColor(QPalette::ToolTipText, QColor(229, 234, 242));
    palette.setColor(QPalette::Text, QColor(229, 234, 242));
    palette.setColor(QPalette::PlaceholderText, QColor(139, 149, 167));
    palette.setColor(QPalette::Button, QColor(43, 49, 62));
    palette.setColor(QPalette::ButtonText, QColor(229, 234, 242));
    palette.setColor(QPalette::BrightText, QColor(255, 255, 255));
    palette.setColor(QPalette::Light, QColor(63, 72, 89));
    palette.setColor(QPalette::Midlight, QColor(54, 62, 77));
    palette.setColor(QPalette::Mid, QColor(88, 99, 119));
    palette.setColor(QPalette::Dark, QColor(18, 21, 27));
    palette.setColor(QPalette::Shadow, QColor(13, 16, 21));
    palette.setColor(QPalette::Highlight, QColor(76, 139, 245));
    palette.setColor(QPalette::HighlightedText, QColor(255, 255, 255));
    palette.setColor(QPalette::Link, QColor(107, 163, 255));
    palette.setColor(QPalette::LinkVisited, QColor(178, 141, 255));

    palette.setColor(QPalette::Disabled, QPalette::WindowText, QColor(110, 120, 138));
    palette.setColor(QPalette::Disabled, QPalette::Text, QColor(110, 120, 138));
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(110, 120, 138));
    palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor(54, 62, 77));
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, QColor(139, 149, 167));
    return palette;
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

inline QString loadStylesheet(bool dark) {
    QFile file(QStringLiteral(":/interface.qss"));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    QString stylesheet = QString::fromUtf8(file.readAll());
    if (dark) {
        stylesheet.replace(QStringLiteral(":/images/tab_close.png"),
                           QStringLiteral(":/images/tab_close_dark.png"));
    }
    return stylesheet;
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
    if (updatePalette) {
        if (normalized == QStringLiteral("dark")) {
            QApplication::setPalette(darkPalette());
        } else if (normalized == QStringLiteral("light")) {
            QApplication::setPalette(lightPalette());
        } else {
            QApplication::setPalette(QPalette());
        }
    }

    const QString stylesheet = loadStylesheet(isDark(normalized));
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
