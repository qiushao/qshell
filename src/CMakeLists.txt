
include_directories(${CMAKE_CURRENT_SOURCE_DIR})

find_package(Qt6 REQUIRED COMPONENTS LinguistTools)
set(QSHELL_TS_FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/resources/i18n/qshell_en.ts
        ${CMAKE_CURRENT_SOURCE_DIR}/resources/i18n/qshell_zh_CN.ts
        ${CMAKE_CURRENT_SOURCE_DIR}/resources/i18n/qshell_zh_TW.ts)
qt_add_translation(QSHELL_QM_FILES ${QSHELL_TS_FILES})
add_library(qshell_i18n STATIC core/LanguageManager.cpp core/LanguageManager.h)
target_include_directories(qshell_i18n PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(qshell_i18n PUBLIC Qt::Core)
qt_add_resources(qshell_i18n qshell_translations
        OUTPUT_TARGETS QSHELL_TRANSLATION_RESOURCE_TARGETS
        PREFIX "/i18n" BASE "${CMAKE_CURRENT_BINARY_DIR}"
        FILES ${QSHELL_QM_FILES})

# Bundle Qt's standard dialog/button translations so installed applications work
# without relying on translation files on the user's machine.
get_target_property(QSHELL_QMAKE_EXECUTABLE Qt6::qmake IMPORTED_LOCATION)
execute_process(COMMAND "${QSHELL_QMAKE_EXECUTABLE}" -query QT_INSTALL_TRANSLATIONS
        OUTPUT_VARIABLE QSHELL_QT_TRANSLATIONS_DIR OUTPUT_STRIP_TRAILING_WHITESPACE)
qt_add_resources(qshell_i18n qshell_qt_translations
        OUTPUT_TARGETS QSHELL_QT_TRANSLATION_RESOURCE_TARGETS
        PREFIX "/i18n" BASE "${QSHELL_QT_TRANSLATIONS_DIR}"
        FILES "${QSHELL_QT_TRANSLATIONS_DIR}/qtbase_en.qm"
              "${QSHELL_QT_TRANSLATIONS_DIR}/qtbase_zh_CN.qm"
              "${QSHELL_QT_TRANSLATIONS_DIR}/qtbase_zh_TW.qm")

# RCC-generated identifiers follow Qt's naming rules, not the project's rules.
set_target_properties(${QSHELL_TRANSLATION_RESOURCE_TARGETS}
        ${QSHELL_QT_TRANSLATION_RESOURCE_TARGETS}
        PROPERTIES CXX_CLANG_TIDY "")

set(SRC_FILES main.cpp
        resources/resources.qrc
        ui/MainWindow.cpp
        ui/SettingDialog.cpp
        core/CryptoHelper.cpp
        core/ConfigManager.cpp
        core/AdbDiscovery.cpp
        core/DeviceFileAccess.cpp
        core/CommandHistory.cpp
        core/GzipCodec.cpp
        core/GzipCodec.h
        core/RemoteFileAccess.cpp
        core/RemoteFileAccess.h
        core/SerialFileAccess.cpp
        core/SerialFileAccess.h
        core/McpShellEnvironment.cpp
        core/McpShellEnvironment.h
        core/zmodem/ZmodemProtocol.cpp
        core/zmodem/ZmodemProtocol.h
        core/zmodem/ZmodemTransfer.cpp
        core/zmodem/ZmodemTransfer.h
        core/xymodem/XyModemProtocol.cpp
        core/xymodem/XyModemProtocol.h
        core/xymodem/XyModemCommandDetector.cpp
        core/xymodem/XyModemCommandDetector.h
        core/xymodem/XyModemTransfer.cpp
        core/xymodem/XyModemTransfer.h
        ui/session/CollapsibleDockWidget.cpp
        ui/session/SftpFileTree.cpp
        ui/session/SftpFileJob.cpp
        ui/session/CodeHighlighter.cpp
        ui/session/PlainTextEditor.cpp
        ui/session/EditorFindDialog.cpp
        ui/session/EditorFunctionDialog.cpp
        ui/session/EditorFunctionOutline.cpp
        ui/session/SftpTextEditor.cpp
        ui/git/GitClient.h
        ui/git/GitClient.cpp
        ui/git/GitDiffView.h
        ui/git/GitDiffView.cpp
        ui/git/GitDialogs.h
        ui/git/GitDialogs.cpp
        ui/svn/SvnActions.h
        ui/svn/SvnActions.cpp
        ui/session/SessionTabWidget.cpp
        ui/session/SessionTreeWidget.cpp
        ui/session/SessionEditDialog.cpp
        ui/session/GroupEditDialog.cpp
        ui/terminal/BaseTerminal.cpp
        ui/terminal/TerminalCommandCompletion.cpp
        ui/terminal/SerialTerminal.cpp
        ui/terminal/DeviceTerminal.cpp
        ui/terminal/LocalTerminal.cpp
        ui/terminal/SSHTerminal.h
        ui/terminal/SSHTerminal.cpp
        ui/terminal/X11Clipboard.cpp
        ui/terminal/SshSocket.h
        ui/command/CommandHistoryDialog.cpp
        ui/command/CommandWindow.cpp
        ui/command/CommandCompletionPopup.cpp
        ui/command/CommandButtonBar.cpp
        scriptengine/LuaScriptEngine.cpp
        scriptengine/LuaAppModule.cpp
        scriptengine/LuaHttpModule.cpp
        scriptengine/LuaScreenModule.cpp
        scriptengine/LuaSerialModule.cpp
        scriptengine/LuaSessionModule.cpp
        scriptengine/LuaTimerModule.cpp
        scriptengine/LuaZmodemModule.cpp
        scriptengine/ScriptRunner.cpp
        mcp/McpHttpServer.cpp
        mcp/McpHttpServer.h
        mcp/McpToolRegistry.cpp
        mcp/McpToolRegistry.h
)

if (CMAKE_SYSTEM_NAME MATCHES "Linux" OR CMAKE_SYSTEM_NAME MATCHES "Darwin")
    set(SRC_FILES ${SRC_FILES} ui/terminal/UnixX11Display.cpp ui/terminal/UnixX11Display.h)
elseif (CMAKE_SYSTEM_NAME MATCHES "Windows")
    enable_language(RC)
    configure_file(
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/qshell.rc.in"
            "${CMAKE_CURRENT_BINARY_DIR}/qshell.rc"
            @ONLY
    )
    set(SRC_FILES ${SRC_FILES}
            ui/terminal/WindowsX11Server.cpp
            ui/terminal/WindowsX11Server.h
            "${CMAKE_CURRENT_BINARY_DIR}/qshell.rc")
else ()
    message(FATAL_ERROR "${CMAKE_SYSTEM_NAME} not supported")
endif ()

if (CMAKE_SYSTEM_NAME MATCHES "Windows")
    add_executable(qshell WIN32
            ${SRC_FILES}
            resources/resources.qrc
    )
else ()
    add_executable(qshell
            ${SRC_FILES}
            resources/resources.qrc
    )
endif ()

target_link_libraries(qshell
        libssh2_static
        qshell_i18n
        qshell_tree_sitter
        Qt::Concurrent
        Qt::Core
        Qt::Gui
        Qt::Widgets
        Qt::Network
        Qt::SerialPort
        Qt::Svg
        qtermwidget
        ptyqt
        lua_static
        sol2
)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
file(GLOB_RECURSE QSHELL_USER_DOCS_INPUTS CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/docs/user/*.md"
        "${CMAKE_SOURCE_DIR}/docs/assets/*")
set(QSHELL_USER_DOCS_SCRIPT "${CMAKE_SOURCE_DIR}/scripts/build-user-docs.py")
set(QSHELL_USER_DOCS_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/docs")
add_custom_command(
        OUTPUT "${QSHELL_USER_DOCS_OUTPUT_DIR}/index.html"
        COMMAND "${Python3_EXECUTABLE}" "${QSHELL_USER_DOCS_SCRIPT}"
                --docs-root "${CMAKE_SOURCE_DIR}/docs"
                --output-dir "${QSHELL_USER_DOCS_OUTPUT_DIR}"
                --version "${APP_VERSION}"
        DEPENDS "${QSHELL_USER_DOCS_SCRIPT}" ${QSHELL_USER_DOCS_INPUTS}
        COMMENT "Generating static HTML user documentation..."
        VERBATIM
)
add_custom_target(qshell_user_docs DEPENDS "${QSHELL_USER_DOCS_OUTPUT_DIR}/index.html")
add_dependencies(qshell qshell_user_docs)

target_compile_definitions(qshell PRIVATE APP_VERSION="${APP_VERSION}")
if (QSHELL_ZLIB_TARGET)
    target_link_libraries(qshell ${QSHELL_ZLIB_TARGET})
endif ()

if (CMAKE_SYSTEM_NAME MATCHES "Windows")
    set(QSHELL_BUNDLED_X11_DIR "" CACHE PATH "Directory that contains a bundled Windows X11 server, such as VcXsrv")
    set(QSHELL_BUNDLED_X11_RUNTIME_DIR "" CACHE PATH "Directory that contains the portable Windows X11 archive and 7zr.exe")
    set(QSHELL_X11_CANDIDATE_DIRS
            "${QSHELL_BUNDLED_X11_DIR}"
            "${CMAKE_SOURCE_DIR}/resources/x11"
            "${CMAKE_SOURCE_DIR}/third_party/vcxsrv"
    )
    unset(QSHELL_RESOLVED_X11_DIR)
    foreach (QSHELL_X11_CANDIDATE_DIR IN LISTS QSHELL_X11_CANDIDATE_DIRS)
        if (QSHELL_X11_CANDIDATE_DIR AND EXISTS "${QSHELL_X11_CANDIDATE_DIR}/vcxsrv.exe")
            set(QSHELL_RESOLVED_X11_DIR "${QSHELL_X11_CANDIDATE_DIR}")
            break()
        endif ()
    endforeach ()
    if (QSHELL_RESOLVED_X11_DIR)
        add_custom_command(TARGET qshell POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_directory
                "${QSHELL_RESOLVED_X11_DIR}"
                "$<TARGET_FILE_DIR:qshell>/x11"
                COMMENT "Copying bundled X11 server...")
    else ()
        message(STATUS "No bundled Windows X11 server found; qshell will use an existing local X server when available")
    endif ()

    set(QSHELL_X11_RUNTIME_CANDIDATE_DIRS
            "${QSHELL_BUNDLED_X11_RUNTIME_DIR}"
            "${CMAKE_SOURCE_DIR}/resources/x11-runtime"
            "${CMAKE_SOURCE_DIR}/third_party/vcxsrv-runtime"
    )
    unset(QSHELL_RESOLVED_X11_RUNTIME_DIR)
    foreach (QSHELL_X11_RUNTIME_CANDIDATE_DIR IN LISTS QSHELL_X11_RUNTIME_CANDIDATE_DIRS)
        if (QSHELL_X11_RUNTIME_CANDIDATE_DIR
                AND EXISTS "${QSHELL_X11_RUNTIME_CANDIDATE_DIR}/7zr.exe")
            file(GLOB QSHELL_X11_RUNTIME_ARCHIVES CONFIGURE_DEPENDS
                    "${QSHELL_X11_RUNTIME_CANDIDATE_DIR}/vcxsrv*.7z"
                    "${QSHELL_X11_RUNTIME_CANDIDATE_DIR}/x11-runtime*.7z")
            if (QSHELL_X11_RUNTIME_ARCHIVES)
                set(QSHELL_RESOLVED_X11_RUNTIME_DIR "${QSHELL_X11_RUNTIME_CANDIDATE_DIR}")
                break()
            endif ()
        endif ()
    endforeach ()
    if (QSHELL_RESOLVED_X11_RUNTIME_DIR)
        add_custom_command(TARGET qshell POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_directory
                "${QSHELL_RESOLVED_X11_RUNTIME_DIR}"
                "$<TARGET_FILE_DIR:qshell>/x11-runtime"
                COMMENT "Copying portable X11 runtime...")
    else ()
        message(STATUS "No portable Windows X11 runtime found; automatic X11 startup will be unavailable")
    endif ()

    add_custom_command(TARGET qshell POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E remove_directory "$<TARGET_FILE_DIR:qshell>/docs"
            COMMAND "${CMAKE_COMMAND}" -E copy_directory
                    "${QSHELL_USER_DOCS_OUTPUT_DIR}"
                    "$<TARGET_FILE_DIR:qshell>/docs"
            COMMENT "Copying HTML user documentation...")

    find_program(WINDEPLOYQT_EXECUTABLE windeployqt HINTS "$ENV{Qt6_DIR}/bin")
    # 编译后执行 windeployqt
    add_custom_command(TARGET qshell POST_BUILD
            COMMAND "${WINDEPLOYQT_EXECUTABLE}"
            --verbose 0
            --no-compiler-runtime
            --dir "$<TARGET_FILE_DIR:qshell>"
            "$<TARGET_FILE:qshell>"
            COMMENT "Running windeployqt to copy DLLs..."
    )
endif ()

if (CMAKE_SYSTEM_NAME MATCHES "Linux" OR CMAKE_SYSTEM_NAME MATCHES "Darwin")
install(TARGETS qshell
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

install(FILES resources/qshell.desktop
        DESTINATION share/applications/)

install(FILES resources/images/qshell.png
        DESTINATION share/icons/hicolor/128x128/apps)

install(DIRECTORY "${QSHELL_USER_DOCS_OUTPUT_DIR}/"
        DESTINATION share/qshell/docs)
endif ()


# ==================== CPack 打包配置 ====================
# 公共配置（Linux 和 macOS 共用）
if (CMAKE_SYSTEM_NAME MATCHES "Linux" OR CMAKE_SYSTEM_NAME MATCHES "Darwin")
    # 基本信息
    set(CPACK_PACKAGE_NAME "qshell")
    set(CPACK_PACKAGE_VERSION "${APP_VERSION}")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "QShell Terminal Emulator")
    set(CPACK_PACKAGE_DESCRIPTION "A multi-protocol terminal emulator supporting SSH, Serial, and Local terminals.")
    set(CPACK_PACKAGE_VENDOR "qiushao")
    set(CPACK_PACKAGE_CONTACT "360325900@qq.com")
    set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/qiushao/qshell")
endif()

# ==================== CPack Linux 打包配置 ====================
if (CMAKE_SYSTEM_NAME MATCHES "Linux")
    # 设置打包类型为 DEB
    set(CPACK_GENERATOR "DEB")

    # DEB 特定配置
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "qiushao <360325900@qq.com>")
    set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
    set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")

    # 自动检测 + 手动补充
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS
            "libqt6core6, libqt6gui6, libqt6widgets6, libqt6serialport6, libqt6svg6"
    )
    set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "xauth")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)

    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
    set(CPACK_RPM_PACKAGE_RELEASE_DIST ON)
    set(CPACK_RPM_PACKAGE_LICENSE "LicenseRef-Unknown")
    set(CPACK_RPM_PACKAGE_URL "${CPACK_PACKAGE_HOMEPAGE_URL}")
    set(CPACK_RPM_PACKAGE_REQUIRES "hicolor-icon-theme, qt6-qtsvg")
    set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
            /usr/share/applications /usr/share/icons /usr/share/icons/hicolor
            /usr/share/icons/hicolor/128x128 /usr/share/icons/hicolor/128x128/apps)

    include(CPack)
endif()

# ==================== CPack macOS DMG 打包配置 ====================
if (CMAKE_SYSTEM_NAME MATCHES "Darwin")
    # 设置打包类型为 DragNDrop (DMG)
    set(CPACK_GENERATOR "DragNDrop")

    # macOS 特定配置
    set(CPACK_DMG_VOLUME_NAME "qshell")
    set(CPACK_DMG_FORMAT "UDZO")  # 压缩格式
    set(CPACK_DMG_BACKGROUND_IMAGE "")  # 可选：设置 DMG 背景图片
    set(CPACK_DMG_DS_STORE "")  # 可选：自定义 .DS_Store 布局

    # 应用程序图标 (需要将 PNG 转换为 ICNS 格式)
    # 注意：需要手动创建 qshell.icns 文件或使用脚本转换
    set(CPACK_BUNDLE_ICON "${CMAKE_CURRENT_SOURCE_DIR}/resources/images/qshell.icns")
    set(CPACK_BUNDLE_NAME "qshell")

    # 配置 Info.plist 模板，替换版本号
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/Info.plist.in"
        "${CMAKE_CURRENT_BINARY_DIR}/Info.plist"
        @ONLY
    )
    set(CPACK_BUNDLE_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist")

    # 设置应用程序类型
    set(CPACK_PACKAGE_FILE_NAME "qshell-${APP_VERSION}-Darwin")

    include(CPack)
endif()
