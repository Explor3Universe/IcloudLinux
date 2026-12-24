# SPDX-License-Identifier: GPL-3.0-or-later
configure_file(linuxicloud-daemon.service.in linuxicloud-daemon.service @ONLY)
configure_file(io.github.Explor3Universe.LinuxIcloud.service.in io.github.Explor3Universe.LinuxIcloud.service @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/linuxicloud-daemon.service DESTINATION ${KDE_INSTALL_SYSTEMDUSERUNITDIR})
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/io.github.Explor3Universe.LinuxIcloud.service
    DESTINATION ${KDE_INSTALL_DBUSSERVICEDIR})
install(PROGRAMS io.github.Explor3Universe.LinuxIcloud.desktop DESTINATION ${KDE_INSTALL_APPDIR})
install(FILES io.github.Explor3Universe.LinuxIcloud.metainfo.xml DESTINATION ${KDE_INSTALL_METAINFODIR})
install(FILES io.github.Explor3Universe.LinuxIcloud.svg DESTINATION ${KDE_INSTALL_ICONDIR}/hicolor/scalable/apps)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/plasmoid/
    DESTINATION ${KDE_INSTALL_DATADIR}/plasma/plasmoids/io.github.Explor3Universe.LinuxIcloud)
