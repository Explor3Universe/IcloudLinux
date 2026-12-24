# SPDX-License-Identifier: GPL-3.0-or-later
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME integration
    COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/integration.py $<TARGET_FILE:linuxicloud-daemon>)

add_executable(window window.cpp)
target_link_libraries(window PRIVATE Qt6::Widgets Qt6::Quick Qt6::Test KF6::I18n KF6::I18nQml)
set_tests_properties(integration PROPERTIES ENVIRONMENT
    "WINDOW_TEST=$<TARGET_FILE:window>;QML_IMPORT_PATH=${CMAKE_BINARY_DIR}/bin")

add_executable(preview EXCLUDE_FROM_ALL preview.cpp)
target_link_libraries(preview PRIVATE Qt6::Widgets Qt6::Quick KF6::I18n KF6::I18nQml)

# In a network of its own, see its head.
add_executable(networkwatch networkwatch.cpp)
target_link_libraries(networkwatch PRIVATE linuxicloud-core)
add_test(NAME networkwatch COMMAND networkwatch)
set_tests_properties(networkwatch PROPERTIES SKIP_RETURN_CODE 77)
