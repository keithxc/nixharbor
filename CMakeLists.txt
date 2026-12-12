cmake_minimum_required(VERSION 3.21)

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" NH_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
if(NOT NH_VERSION STREQUAL "0.1.0")
    message(FATAL_ERROR "VERSION must be 0.1.0 for this release")
endif()
project(NixHarbor VERSION ${NH_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(GNUInstallDirs)
include(CTest)

option(NIXHARBOR_SANITIZERS "Instrument all targets with AddressSanitizer and UBSan" OFF)
if(NIXHARBOR_SANITIZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(Clang|AppleClang|GNU)$")
        message(FATAL_ERROR "NIXHARBOR_SANITIZERS requires Clang or GCC")
    endif()
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    add_link_options(-fsanitize=address,undefined)
endif()

find_package(ICU REQUIRED COMPONENTS uc)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(CURL REQUIRED)
find_package(Threads REQUIRED)
find_package(nlohmann_json 3.9 REQUIRED)
option(NIXHARBOR_BUILD_UI "Build the native Qt Widgets storefront" ON)

# Reconfigure on revision changes; the resulting PUBLIC definition also reaches tests.
set(NH_REVISION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/catalog/recipe-revision.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NH_REVISION_FILE}")
file(READ "${NH_REVISION_FILE}" NH_NIXPKGS_REV)
string(REGEX REPLACE "\r?\n$" "" NH_NIXPKGS_REV "${NH_NIXPKGS_REV}")
string(LENGTH "${NH_NIXPKGS_REV}" NH_REVISION_LENGTH)
if(NOT NH_REVISION_LENGTH EQUAL 40 OR NOT NH_NIXPKGS_REV MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "catalog/recipe-revision.txt must contain exactly 40 lowercase hex digits")
endif()

file(GLOB NH_CORE_SOURCES CONFIGURE_DEPENDS "src/core/*.cpp")
add_library(nixharbor_core STATIC ${NH_CORE_SOURCES})
target_include_directories(nixharbor_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core")
target_link_libraries(nixharbor_core PUBLIC
    OpenSSL::Crypto CURL::libcurl Threads::Threads nlohmann_json::nlohmann_json ICU::uc)
target_compile_features(nixharbor_core PUBLIC cxx_std_20)
target_compile_definitions(nixharbor_core PUBLIC
    NH_NIXPKGS_REV="${NH_NIXPKGS_REV}"
    NH_CATALOG_DIR="${CMAKE_CURRENT_SOURCE_DIR}/catalog"
    NH_RECIPES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/recipes"
    NH_INSTALLED_DATA_DIR="../${CMAKE_INSTALL_DATADIR}/nixharbor")

# Explicit integration driver only: no CTest registration or normal-build edge.
option(NIXHARBOR_REAL_STORAGE_ACCEPTANCE "Expose the guarded real Linux Nix storage driver" OFF)
if(NIXHARBOR_REAL_STORAGE_ACCEPTANCE)
    add_executable(nixharbor-real-storage EXCLUDE_FROM_ALL tests/real_storage/driver.cpp)
    target_link_libraries(nixharbor-real-storage PRIVATE nixharbor_core)
endif()

option(NIXHARBOR_REAL_BUNDLE_ACCEPTANCE "Expose the isolated Linux migration acceptance driver" OFF)
if(NIXHARBOR_REAL_BUNDLE_ACCEPTANCE)
    add_executable(nixharbor-real-bundle EXCLUDE_FROM_ALL tests/real_bundle/driver.cpp)
    target_link_libraries(nixharbor-real-bundle PRIVATE nixharbor_core)
endif()

add_library(nixharbor_bundle_commands STATIC tools/bundle_cli.cpp)
target_link_libraries(nixharbor_bundle_commands PUBLIC nixharbor_core)
target_include_directories(nixharbor_bundle_commands PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/tools")
add_executable(nixharbor-cli tools/bundle_cli_main.cpp)
target_link_libraries(nixharbor-cli PRIVATE nixharbor_bundle_commands)
install(TARGETS nixharbor-cli RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")

add_library(nixharbor_catalog_commands STATIC tools/catalog_tool.cpp tools/catalog_tool_io.cpp)
target_link_libraries(nixharbor_catalog_commands PUBLIC nixharbor_core)
target_include_directories(nixharbor_catalog_commands PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/tools")
add_executable(nixharbor-catalog-tool tools/catalog_tool_main.cpp)
target_link_libraries(nixharbor-catalog-tool PRIVATE nixharbor_catalog_commands)
install(TARGETS nixharbor-catalog-tool RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")

if(NIXHARBOR_BUILD_UI)
    find_package(Qt6 6.2 REQUIRED COMPONENTS Widgets)
    file(GLOB NH_UI_SOURCES CONFIGURE_DEPENDS "src/ui/*.cpp" "src/ui/*.h" "src/ui/*.hpp")
    list(REMOVE_ITEM NH_UI_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/main.cpp")
    add_library(nixharbor_ui STATIC ${NH_UI_SOURCES})
    set_target_properties(nixharbor_ui PROPERTIES AUTOMOC ON)
    target_include_directories(nixharbor_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/ui")
    target_link_libraries(nixharbor_ui PUBLIC nixharbor_core Qt6::Widgets)

    add_executable(nixharbor src/ui/main.cpp)
    set_target_properties(nixharbor PROPERTIES AUTOMOC ON)
    target_link_libraries(nixharbor PRIVATE nixharbor_ui)
    target_compile_definitions(nixharbor PRIVATE NIXHARBOR_VERSION="${PROJECT_VERSION}")
endif()

if(BUILD_TESTING)
    # Callers may pass a cache path or use the resolved workspace environment.
    set(MYGIT_TESTS_DIR "$ENV{MYGIT_TESTS_DIR}" CACHE PATH "Isolated test output root")
    if(NOT MYGIT_TESTS_DIR)
        set(MYGIT_TESTS_DIR "${CMAKE_CURRENT_BINARY_DIR}/tests" CACHE PATH "Isolated test output root" FORCE)
    endif()
    file(MAKE_DIRECTORY "${MYGIT_TESTS_DIR}")
    file(REAL_PATH "${MYGIT_TESTS_DIR}" MYGIT_TESTS_DIR)
    set(MYGIT_EVIDENCE_DIR "$ENV{MYGIT_EVIDENCE_DIR}" CACHE PATH "Resolved screenshot evidence directory")
    if(NOT MYGIT_EVIDENCE_DIR)
        set(MYGIT_EVIDENCE_DIR "${MYGIT_TESTS_DIR}/evidence" CACHE PATH "Resolved screenshot evidence directory" FORCE)
    endif()
    file(MAKE_DIRECTORY "${MYGIT_EVIDENCE_DIR}")
    file(REAL_PATH "${MYGIT_EVIDENCE_DIR}" MYGIT_EVIDENCE_DIR)

    # A generated runner re-creates directories before every test and fails on any
    # nonzero exit. No tests run at configure/build time, and no Nix is invoked here.
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_isolated.cmake.in" NH_TEST_RUNNER)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_isolated.cmake.in")
    set(NH_TESTS catalog query store bundle bundle_cli download mirror security_fuzz catalog_tool)
    if(NIXHARBOR_BUILD_UI)
        list(APPEND NH_TESTS ui startup)
    endif()
    function(nh_register_test name target)
        set(NH_TEST_NAME "test_${name}")
        set(NH_TEST_EXECUTABLE "$<TARGET_FILE:${target}>")
        set(NH_TEST_ARGUMENTS ${ARGN})
        set(NH_TEST_ROOT "${MYGIT_TESTS_DIR}/${NH_TEST_NAME}")
        string(CONFIGURE "${NH_TEST_RUNNER}" NH_CONFIGURED_RUNNER @ONLY)
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/test-runners/$<CONFIG>/${NH_TEST_NAME}.cmake"
            CONTENT "${NH_CONFIGURED_RUNNER}")
        add_test(NAME ${NH_TEST_NAME}
            COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_BINARY_DIR}/test-runners/$<CONFIG>/${NH_TEST_NAME}.cmake")
        set_tests_properties(${NH_TEST_NAME} PROPERTIES TIMEOUT 180)
    endfunction()
    foreach(name IN LISTS NH_TESTS)
        set(NH_TEST_NAME "test_${name}")
        add_executable(${NH_TEST_NAME} "tests/${NH_TEST_NAME}.cpp")
        if(name MATCHES "^(download|mirror|security_fuzz)$")
            target_sources(${NH_TEST_NAME} PRIVATE tests/http_fixture.cpp)
        endif()
        if(name STREQUAL "ui" OR name STREQUAL "startup")
            set_target_properties(${NH_TEST_NAME} PROPERTIES AUTOMOC ON)
            target_link_libraries(${NH_TEST_NAME} PRIVATE nixharbor_ui)
        elseif(name STREQUAL "bundle_cli")
            target_link_libraries(${NH_TEST_NAME} PRIVATE nixharbor_bundle_commands)
            add_dependencies(${NH_TEST_NAME} nixharbor-cli)
            target_compile_definitions(${NH_TEST_NAME} PRIVATE NH_BUNDLE_CLI_EXECUTABLE="$<TARGET_FILE:nixharbor-cli>")
        elseif(name STREQUAL "catalog_tool")
            target_link_libraries(${NH_TEST_NAME} PRIVATE nixharbor_catalog_commands)
        else()
            target_link_libraries(${NH_TEST_NAME} PRIVATE nixharbor_core)
        endif()
        nh_register_test(${name} ${NH_TEST_NAME})
        if(name STREQUAL "ui")
            set_tests_properties(${NH_TEST_NAME} PROPERTIES TIMEOUT 360)
            nh_register_test(settings test_ui --settings-matrix)
            nh_register_test(discovery_migration test_ui --wave15-matrix)
            set_tests_properties(test_discovery_migration PROPERTIES TIMEOUT 360)
        endif()
    endforeach()
endif()

if(NIXHARBOR_BUILD_UI)
    install(TARGETS nixharbor RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
# Explicit allowlist: signing keys, audit inputs, development fixtures and docs
# must never become runtime resources, even if they appear under catalog later.
install(DIRECTORY catalog/ DESTINATION "${CMAKE_INSTALL_DATADIR}/nixharbor/catalog"
    FILES_MATCHING PATTERN "sample-catalog.json" PATTERN "sample-catalog.sig"
    PATTERN "sample-catalog.json.sig" PATTERN "schema.json" PATTERN "recipe-revision.txt")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/recipes")
    install(DIRECTORY recipes/ DESTINATION "${CMAKE_INSTALL_DATADIR}/nixharbor/recipes"
        FILES_MATCHING PATTERN "*.nix")
endif()
if(NIXHARBOR_BUILD_UI AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    install(FILES packaging/nixharbor.desktop DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    install(FILES packaging/io.github.keithxc.nixharbor.svg
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")
    install(FILES packaging/io.github.keithxc.nixharbor.metainfo.xml
        DESTINATION "${CMAKE_INSTALL_DATADIR}/metainfo")
endif()
