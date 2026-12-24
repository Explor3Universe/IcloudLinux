# SPDX-License-Identifier: GPL-3.0-or-later

# What the widget and the app have in common. Plasma loads it from outside, so it
# has to be a shared library.
set(BUILD_SHARED_LIBS ON)
ecm_add_qml_module(linuxicloud-ui
    URI "io.github.explor3universe.linuxicloud"
    VERSION 1.0
    GENERATE_PLUGIN_SOURCE
    DEPENDENCIES QtQuick org.kde.kirigami
    QML_FILES
        ActionStrip.qml
        CloudGlyph.qml
        DropHint.qml
        IconButton.qml
        Label.qml
        Meter.qml
        PushButton.qml
        RowButton.qml
        SignInPane.qml
        ThinScrollBar.qml
        Toast.qml
        TransferStatus.qml
        TrayIcon.qml
        UploadTarget.qml
        WidgetView.qml
    SOURCES
        cloud.cpp cloud.h
        entrymodel.cpp entrymodel.h
)
target_compile_definitions(linuxicloud-ui PRIVATE TRANSLATION_DOMAIN="linuxicloud")
target_link_libraries(linuxicloud-ui PRIVATE Qt6::Quick Qt6::DBus KF6::I18n)
ecm_finalize_qml_module(linuxicloud-ui)
