cmake_minimum_required(VERSION 3.22)

project(UniversalAgentSwitcher
    VERSION 0.8.0
    DESCRIPTION "Desktop account switcher and quota monitor"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(UNIVERSAL_AGENT_VERSION "${PROJECT_VERSION}" CACHE STRING "Version displayed by the desktop app")
set(UNIVERSAL_AGENT_REPOSITORY "https://github.com/jakepanlilio2000/Universal-Agent-Switcher" CACHE STRING "Project repository URL")

if(WIN32 AND EXISTS "C:/Qt/6.8.2/msvc2022_64")
    list(PREPEND CMAKE_PREFIX_PATH "C:/Qt/6.8.2/msvc2022_64")
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS
    Core
    Concurrent
    Widgets
    Sql
    Network
)

qt_standard_project_setup()

add_library(gemini_core STATIC
    src/core/QuotaStore.hpp
    src/core/QuotaStore.cpp
    src/core/QuotaPreferences.hpp
    src/core/timezone_reset.h
    src/core/timezone_reset.cpp
    src/core/AutostartManager.hpp
    src/core/AutostartManager.cpp
    src/core/DefaultPaths.hpp
    src/core/DefaultPaths.cpp
    src/core/IdeLauncher.hpp
    src/core/IdeLauncher.cpp
)

target_include_directories(gemini_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(gemini_core PUBLIC
    Qt6::Core
    Qt6::Sql
)

if(WIN32)
    target_link_libraries(gemini_core PUBLIC user32)
elseif(APPLE)
    enable_language(OBJCXX)
    target_sources(gemini_core PRIVATE src/core/CodexDesktopMac.mm)
    set_property(TARGET gemini_core PROPERTY OBJCXX_STANDARD 20)
    target_link_libraries(gemini_core PUBLIC "-framework AppKit")
endif()

add_library(gemini_collectors STATIC
    src/collectors/gemini/AntigravityPoller.hpp
    src/collectors/gemini/AntigravityPoller.cpp
    src/collectors/gemini/AntigravitySwitcher.hpp
    src/collectors/gemini/AntigravitySwitcher.cpp
    src/collectors/gemini/AntigravityBackend.cpp
    src/collectors/gemini/AntigravityQuotaClient.hpp
    src/collectors/gemini/AntigravityQuotaClient.cpp
    src/collectors/gemini/CliTelemetryServer.hpp
    src/collectors/gemini/CliTelemetryServer.cpp
    src/collectors/codex/CodexUsageClient.hpp
    src/collectors/codex/CodexUsageClient.cpp
    src/collectors/codex/CodexResetClient.hpp
    src/collectors/codex/CodexResetClient.cpp
    src/collectors/claude/ClaudeUsageClient.hpp
    src/collectors/claude/ClaudeUsageClient.cpp
    src/collectors/gemini/OAuthCredentialReader.hpp
    src/collectors/gemini/OAuthCredentialReader.cpp
    src/collectors/resets/ResetTracker.hpp
    src/collectors/resets/ResetTracker.cpp
)

target_include_directories(gemini_collectors PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(gemini_collectors PUBLIC
    gemini_core
    Qt6::Network
    Qt6::Concurrent
)

if(WIN32)
    target_link_libraries(gemini_collectors PUBLIC
        iphlpapi
        ws2_32
        crypt32
        bcrypt
        advapi32
    )
endif()

qt_add_executable(UniversalAgentSwitcher
    src/app/main.cpp
    src/ui/accounts/ClaudeAccountsWidget.hpp
    src/ui/accounts/ClaudeAccountsWidget.cpp
    src/ui/dashboard/ProfileCardWidget.hpp
    src/ui/dashboard/ProfileCardWidget.cpp
    src/ui/settings/ProfileSettingsDialog.hpp
    src/ui/settings/ProfileSettingsDialog.cpp
    src/ui/dashboard/TrayMonitorWindow.hpp
    src/ui/dashboard/TrayMonitorWindow.cpp
    assets/resources.qrc
)

if(WIN32)
    target_sources(UniversalAgentSwitcher PRIVATE assets/app_icon.rc)
endif()

set_target_properties(UniversalAgentSwitcher PROPERTIES
    AUTORCC ON
    WIN32_EXECUTABLE ON
    MACOSX_BUNDLE ON
    MACOSX_BUNDLE_BUNDLE_NAME "Universal Agent Switcher"
    MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.jakepanlilio2000.UniversalAgentSwitcher"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
)

target_include_directories(UniversalAgentSwitcher PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(UniversalAgentSwitcher PRIVATE
    UNIVERSAL_AGENT_VERSION="${UNIVERSAL_AGENT_VERSION}"
    UNIVERSAL_AGENT_REPOSITORY="${UNIVERSAL_AGENT_REPOSITORY}"
)

target_link_libraries(UniversalAgentSwitcher PRIVATE
    gemini_core
    gemini_collectors
    Qt6::Widgets
)

qt_add_executable(gemini-pool
    src/cli/gemini_pool.cpp
)
set_target_properties(gemini-pool PROPERTIES MACOSX_BUNDLE OFF)

target_include_directories(gemini-pool PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(gemini-pool PRIVATE
    UNIVERSAL_AGENT_VERSION="${UNIVERSAL_AGENT_VERSION}"
)

target_link_libraries(gemini-pool PRIVATE
    gemini_core
    gemini_collectors
    Qt6::Network
)

option(BUILD_TESTING "Build the switcher regression tests" OFF)
if(BUILD_TESTING)
    enable_testing()
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    add_executable(switcher_tests tests/SwitcherTests.cpp)
    target_link_libraries(switcher_tests PRIVATE gemini_collectors Qt6::Test)
    add_test(NAME switcher_tests COMMAND switcher_tests)
endif()

if(UNIX AND Qt6_VERSION VERSION_GREATER_EQUAL 6.7)
    include(GNUInstallDirs)
    install(TARGETS UniversalAgentSwitcher BUNDLE DESTINATION . RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    if(APPLE)
        set_target_properties(gemini-pool PROPERTIES INSTALL_RPATH "@executable_path/../Frameworks")
        install(TARGETS gemini-pool RUNTIME DESTINATION UniversalAgentSwitcher.app/Contents/MacOS)
        set(deploy_options DEPLOY_TOOL_OPTIONS "-executable=UniversalAgentSwitcher.app/Contents/MacOS/gemini-pool")
    else()
        install(TARGETS gemini-pool RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()
    qt_generate_deploy_app_script(
        TARGET UniversalAgentSwitcher
        OUTPUT_SCRIPT deploy_script
        NO_TRANSLATIONS
        NO_UNSUPPORTED_PLATFORM_ERROR
        ${deploy_options}
    )
    install(SCRIPT "${deploy_script}")
    install(FILES LICENSE DESTINATION .)
    install(DIRECTORY docs/third-party/ DESTINATION licenses)
endif()
