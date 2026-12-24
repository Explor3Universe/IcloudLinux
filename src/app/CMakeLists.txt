# SPDX-License-Identifier: GPL-3.0-or-later
add_executable(linuxicloud main.cpp)
target_compile_definitions(linuxicloud PRIVATE TRANSLATION_DOMAIN="linuxicloud")
ecm_add_qml_module(linuxicloud
    URI "io.github.explor3universe.linuxicloud.app"
    VERSION 1.0
    DEPENDENCIES QtQuick io.github.explor3universe.linuxicloud
    QML_FILES
        Breadcrumbs.qml
        EmptyHint.qml
        EntryItem.qml
        EntryView.qml
        FilesPage.qml
        Main.qml
        PageHeader.qml
        RecentPage.qml
        Selection.qml
        SettingsPage.qml
        Sidebar.qml
        TransfersPage.qml
        TrashPage.qml
)
target_link_libraries(linuxicloud PRIVATE Qt6::Widgets Qt6::Quick Qt6::QuickControls2 Qt6::DBus KF6::I18n KF6::I18nQml)
install(TARGETS linuxicloud ${KDE_INSTALL_TARGETS_DEFAULT_ARGS})
