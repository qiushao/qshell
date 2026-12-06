#pragma once

#include "core/ConfigManager.h"
#include <QIcon>

namespace InterfaceTheme {

template<typename Apply>
void bind(QObject *owner, Apply apply) {
    auto *config = ConfigManager::instance();
    apply(config->globalSettings().classicTheme);
    QObject::connect(config, &ConfigManager::interfaceThemeChanged, owner, apply);
}

inline QIcon icon(const QString &name, bool classic) {
    const auto path = classic ? QStringLiteral(":/images/classic/") : QStringLiteral(":/images/");
    return QIcon(path + name + QStringLiteral(".png"));
}

} // namespace InterfaceTheme
