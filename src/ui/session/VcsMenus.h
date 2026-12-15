#pragma once

#include "ui/git/GitClient.h"
#include "ui/svn/SvnActions.h"
#include <QMenu>
#include <QScreen>

namespace VcsMenus {

inline void updateVisibility(QMenu *menu, QMenu *gitMenu, QMenu *svnMenu, RemoteFileAccess *access,
                             const QByteArray &directory) {
    gitMenu->menuAction()->setVisible(false);
    svnMenu->menuAction()->setVisible(false);
    auto showVcsMenu = [menu](QMenu *submenu) {
        submenu->menuAction()->setVisible(true);
        // Qt positions the popup before the asynchronous checks enlarge it.
        const int overflow = menu->geometry().bottom() - menu->screen()->availableGeometry().bottom();
        if (overflow > 0) menu->move(menu->x(), menu->y() - overflow);
    };
    GitClient::resolveRepoRoot(access, directory, menu, [gitMenu, showVcsMenu](const QByteArray &root, const QString &) {
        if (!root.isEmpty()) showVcsMenu(gitMenu);
    });
    SvnActions::checkWorkingCopy(menu, access, directory, [svnMenu, showVcsMenu](bool inWorkingCopy) {
        if (inWorkingCopy) showVcsMenu(svnMenu);
    });
}

} // namespace VcsMenus
