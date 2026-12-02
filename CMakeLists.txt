cmake_minimum_required(VERSION 3.21.1)
if(APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Oldest supported macOS")
endif()
project(Orbite VERSION 0.8.0 LANGUAGES CXX)
set(ORBITE_VERSION "${PROJECT_VERSION}-beta.2")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    # Keep exception unwinding enabled even if a preset overrides CMAKE_CXX_FLAGS.
    # Orbite uses RAII to close files and remove any uncommitted attachment copy.
    add_compile_options(/utf-8 /EHsc)
endif()

find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets Concurrent Sql)

# Qt 6.8.3 exports an unused AGL dependency, removed by the macOS 26 SDK.
# Backport the link-interface part of qtbase cdb33c3d562 without changing
# the Qt binaries, deployment target, or any other graphics framework.
if(APPLE AND TARGET WrapOpenGL::WrapOpenGL)
    get_target_property(orbite_opengl_links WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
    if(orbite_opengl_links)
        list(FILTER orbite_opengl_links EXCLUDE REGEX "^-framework AGL$|(^|/)AGL[.]framework(/|$)")
        set_property(TARGET WrapOpenGL::WrapOpenGL PROPERTY INTERFACE_LINK_LIBRARIES "${orbite_opengl_links}")
    endif()
endif()

add_library(orbite_core STATIC
    src/common.cpp src/profile.cpp src/workspace.cpp src/attachments.cpp
    src/rpc.cpp src/acp.cpp src/computer_use.cpp src/elicitation.cpp)
target_include_directories(orbite_core PUBLIC src)
target_link_libraries(orbite_core PUBLIC Qt6::Core Qt6::Sql)
target_compile_definitions(orbite_core PRIVATE ORBITE_VERSION="${ORBITE_VERSION}")

# Stamp the actual checkout (including GitHub's synthetic PR merge), not the PR head.
# Local builds might be dirty, so deliberately do not assign them an immutable source identity.
if("$ENV{GITHUB_ACTIONS}" STREQUAL "true")
    find_package(Git REQUIRED)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE orbite_source_sha OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY)
    string(LENGTH "${orbite_source_sha}" orbite_sha_length)
    if(NOT orbite_sha_length EQUAL 40 OR NOT orbite_source_sha MATCHES "^[0-9a-f]+$"
        OR NOT "${orbite_source_sha}" STREQUAL "$ENV{GITHUB_SHA}"
        OR NOT "$ENV{GITHUB_RUN_ID}" MATCHES "^[1-9][0-9]*$"
        OR NOT "$ENV{GITHUB_RUN_ATTEMPT}" MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR "Cannot identify the GitHub Actions checkout and run.")
    endif()
    target_compile_definitions(orbite_core PRIVATE
        ORBITE_SOURCE_SHA="${orbite_source_sha}"
        ORBITE_CI_RUN="$ENV{GITHUB_RUN_ID}.$ENV{GITHUB_RUN_ATTEMPT}")
endif()

add_library(orbite_widgets STATIC src/controller.cpp src/window.cpp src/review_panel.cpp src/theme.cpp src/workbench.cpp src/question_dialog.cpp)
target_link_libraries(orbite_widgets PUBLIC orbite_core Qt6::Widgets Qt6::Concurrent)

qt_add_executable(Orbite WIN32 MACOSX_BUNDLE src/main.cpp)
qt_add_resources(Orbite "orbite_brand" PREFIX "/" FILES assets/orbite-mark.png)
target_link_libraries(Orbite PRIVATE orbite_widgets)
target_compile_definitions(Orbite PRIVATE ORBITE_VERSION="${ORBITE_VERSION}")
set_target_properties(Orbite PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME Orbite
    MACOSX_BUNDLE_GUI_IDENTIFIER io.github.rseam07.orbite
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_ICON_FILE Orbite.icns)
if(APPLE)
    set(version_file "${CMAKE_CURRENT_BINARY_DIR}/release-version.txt")
    file(GENERATE OUTPUT "${version_file}" CONTENT "${ORBITE_VERSION}\n")
    target_sources(Orbite PRIVATE assets/Orbite.icns "${version_file}")
    set_source_files_properties(assets/Orbite.icns "${version_file}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
endif()
install(TARGETS Orbite BUNDLE DESTINATION . RUNTIME DESTINATION bin)

include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Test)
    add_executable(orbite_fixture tests/acp_fixture.cpp)
    target_link_libraries(orbite_fixture PRIVATE Qt6::Core)
    add_executable(orbite_tests tests/core_tests.cpp)
    target_link_libraries(orbite_tests PRIVATE orbite_core Qt6::Test)
    add_dependencies(orbite_tests orbite_fixture)
    add_test(NAME orbite_core COMMAND orbite_tests -o -,txt -o orbite-core-test.log,txt)
    add_executable(orbite_desktop_tests tests/desktop_tests.cpp)
    qt_add_resources(orbite_desktop_tests "orbite_test_brand" PREFIX "/" FILES assets/orbite-mark.png)
    target_link_libraries(orbite_desktop_tests PRIVATE orbite_widgets Qt6::Test)
    add_dependencies(orbite_desktop_tests orbite_fixture)
    # Record entry into each Windows test so the current case is visible on a
    # hosted-runner timeout, before QtTest has written a PASS/FAIL for the case.
    set(orbite_desktop_log_options)
    if(WIN32)
        list(APPEND orbite_desktop_log_options -v1)
    endif()
    add_test(NAME orbite_desktop COMMAND orbite_desktop_tests ${orbite_desktop_log_options} -o -,txt -o orbite-desktop-test.log,txt)
    add_executable(orbite_question_dialog_tests tests/question_dialog_tests.cpp)
    target_link_libraries(orbite_question_dialog_tests PRIVATE orbite_widgets Qt6::Test)
    add_dependencies(orbite_question_dialog_tests orbite_fixture)
    add_test(NAME orbite_question_dialog COMMAND orbite_question_dialog_tests)
    set_tests_properties(orbite_question_dialog PROPERTIES TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM=1")
    set_tests_properties(orbite_core PROPERTIES TIMEOUT 45)
    # This suite contains dozens of sequential subprocess, picker and save-retry
    # scenarios. The Windows runner can exceed 45s in aggregate; individual
    # waits remain bounded by their QtTest assertions.
    set_tests_properties(orbite_desktop PROPERTIES TIMEOUT 75)
    set_tests_properties(orbite_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM=1")
endif()
