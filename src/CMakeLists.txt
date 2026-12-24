# SPDX-License-Identifier: GPL-3.0-or-later

# iCloud's web API. Knows nothing about this computer.
add_library(linuxicloud-cloud STATIC
    cloud/drive.cpp
    cloud/http.cpp
    cloud/multiplexer.cpp
    cloud/result.cpp
    cloud/session.cpp
)
target_link_libraries(linuxicloud-cloud PUBLIC Qt6::Core PRIVATE CURL::libcurl)

# The drive as a tree of files with a cache and a queue.
configure_file(daemon/paths.h.in ${CMAKE_CURRENT_BINARY_DIR}/paths.h @ONLY)
add_library(linuxicloud-core STATIC
    cloud/secretstore.cpp
    daemon/contentcache.cpp
    daemon/dbusinterface.cpp
    daemon/desktop.cpp
    daemon/library.cpp
    daemon/mount.cpp
    daemon/names.cpp
    daemon/networkwatch.cpp
    daemon/service.cpp
    daemon/systemd.cpp
    daemon/transfers.cpp
    daemon/trashfolder.cpp
)
target_include_directories(linuxicloud-core PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(linuxicloud-core
    PUBLIC linuxicloud-cloud Qt6::Core Qt6::DBus Qt6::Network KF6::I18n
    PRIVATE PkgConfig::FUSE3 PkgConfig::SECRET
)

add_executable(linuxicloud-daemon daemon/main.cpp)
target_link_libraries(linuxicloud-daemon PRIVATE linuxicloud-core)
install(TARGETS linuxicloud-daemon ${KDE_INSTALL_TARGETS_DEFAULT_ARGS})

add_executable(linuxicloud-login login/main.cpp)
target_link_libraries(linuxicloud-login PRIVATE Qt6::WebEngineWidgets KF6::I18n)
install(TARGETS linuxicloud-login DESTINATION ${KDE_INSTALL_LIBEXECDIR})
add_subdirectory(ui)
add_subdirectory(app)
