find_package(Qt6 REQUIRED COMPONENTS Core Sql Network DBus)
find_package(PkgConfig REQUIRED)
pkg_check_modules(FUSE3 REQUIRED fuse3)
pkg_check_modules(SQLITE3 REQUIRED sqlite3)

include(GNUInstallDirs)

set(DAEMON_SOURCES
    daemon/main.cpp
    service/linuxicloudservice.cpp
    sync/syncengine.cpp
    sync/pythonbridge.cpp
    fuse/fusemount.cpp
    models/syncstate.cpp
    config/config.cpp
)

set(DAEMON_HEADERS
    service/linuxicloudservice.h
    dbus/linuxiclouddbusadaptor.h
    sync/syncengine.h
    sync/pythonbridge.h
    fuse/fusemount.h
    models/drivenode.h
    models/syncstate.h
    config/config.h
)

add_executable(linuxicloud-daemon ${DAEMON_SOURCES} ${DAEMON_HEADERS})

# L6 — generate a small header carrying the install-time helper path so
# callers never have to hardcode /usr/libexec/linuxicloud/icloud_helper.py.
set(LINUXICLOUD_HELPER_INSTALL_PATH
    "${CMAKE_INSTALL_FULL_LIBEXECDIR}/linuxicloud/icloud_helper.py"
    CACHE STRING "Installed path to icloud_helper.py")
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/config/paths.h.in
    ${CMAKE_CURRENT_BINARY_DIR}/config/paths.h
    @ONLY
)

target_include_directories(linuxicloud-daemon PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}
    ${FUSE3_INCLUDE_DIRS}
    ${SQLITE3_INCLUDE_DIRS}
)

target_compile_definitions(linuxicloud-daemon PRIVATE FUSE_USE_VERSION=35)

target_link_libraries(linuxicloud-daemon PRIVATE
    Qt6::Core
    Qt6::Sql
    Qt6::Network
    Qt6::DBus
    ${FUSE3_LIBRARIES}
    ${SQLITE3_LIBRARIES}
)

# Binary
install(TARGETS linuxicloud-daemon DESTINATION ${CMAKE_INSTALL_BINDIR})

# Python helper
install(FILES ${CMAKE_SOURCE_DIR}/python/icloud_helper.py
    DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/linuxicloud
    PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
)

# systemd user service
install(FILES ${CMAKE_SOURCE_DIR}/data/linuxicloud-daemon.service
    DESTINATION /usr/lib/systemd/user
)

# D-Bus service
install(FILES ${CMAKE_SOURCE_DIR}/data/me.linuxicloud.service
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/dbus-1/services
)

# systemd user preset
install(FILES ${CMAKE_SOURCE_DIR}/data/90-linuxicloud.preset
    DESTINATION /usr/lib/systemd/user-preset
)

# Plasma 6 plasmoid
install(DIRECTORY ${CMAKE_SOURCE_DIR}/plasmoid/
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/plasma/plasmoids/me.linuxicloud.plasmoid
    FILES_MATCHING
    PATTERN "*.json"
    PATTERN "*.qml"
)
