#!/usr/bin/env bash
set -euo pipefail

test -x /usr/bin/qsession
test -f /usr/share/applications/qshell.desktop
test -f /usr/share/icons/hicolor/128x128/apps/qshell.png
test -f /usr/share/qshell/docs/index.html
QT_QPA_PLATFORM=offscreen /usr/bin/qshell --version
