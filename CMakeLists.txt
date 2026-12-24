# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.24)
project(LinuxIcloud VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(ECM 6.0 REQUIRED NO_MODULE)
list(APPEND CMAKE_MODULE_PATH ${ECM_MODULE_PATH})
include(KDEInstallDirs6)
include(ECMQmlModule)
include(ECMSetupVersion)
include(FeatureSummary)

find_package(Qt6 6.7 REQUIRED COMPONENTS Core Network DBus Gui Qml Quick QuickControls2 Widgets WebEngineWidgets Test)
find_package(KF6 6.0 REQUIRED COMPONENTS I18n Kirigami)
find_package(CURL 8.16 REQUIRED) # CURLMOPT_NETWORK_CHANGED
find_package(PkgConfig REQUIRED)
pkg_check_modules(FUSE3 REQUIRED IMPORTED_TARGET fuse3>=3.12)
pkg_check_modules(SECRET REQUIRED IMPORTED_TARGET libsecret-1)

set(CMAKE_AUTOMOC ON)
add_compile_definitions(QT_NO_KEYWORDS QT_NO_CAST_TO_ASCII QT_NO_URL_CAST_FROM_STRING)
add_compile_options(-Wall -Wextra -Wpedantic)
ecm_setup_version(PROJECT VARIABLE_PREFIX LINUXICLOUD VERSION_HEADER ${CMAKE_BINARY_DIR}/version.h)
include_directories(${CMAKE_BINARY_DIR} ${CMAKE_SOURCE_DIR}/src)

add_subdirectory(src)
add_subdirectory(data)
include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
ki18n_install(po)
feature_summary(WHAT ALL FATAL_ON_MISSING_REQUIRED_PACKAGES)
