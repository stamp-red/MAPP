cmake_minimum_required(VERSION 3.25)
project(MAPP VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MAPP_SANITIZERS "Instrument the headless build with Clang ASan and UBSan" OFF)
if(MAPP_SANITIZERS)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "MAPP_SANITIZERS requires Clang on Linux")
    endif()
    add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_library(mapp_model STATIC libs/model/src/result.cpp libs/model/src/outcome.cpp libs/model/src/settings.cpp libs/model/src/history_layout.cpp)
target_include_directories(mapp_model PUBLIC libs/model/include)
target_compile_features(mapp_model PUBLIC cxx_std_20)

add_library(mapp_compare STATIC
    libs/compare/src/lines.cpp libs/compare/src/alignment.cpp libs/compare/src/input.cpp
    libs/compare/src/profiles.cpp libs/compare/src/bytes.cpp libs/compare/src/http_fields.cpp
    libs/compare/src/pinned.cpp)
target_link_libraries(mapp_compare PUBLIC mapp_model)
target_include_directories(mapp_compare PUBLIC libs/compare/include)
target_compile_features(mapp_compare PUBLIC cxx_std_20)

add_library(mapp_import STATIC libs/import/src/har.cpp libs/import/src/timing.cpp
    libs/import/src/events.cpp libs/import/src/delivery_options.cpp)
target_include_directories(mapp_import PUBLIC libs/import/include)
target_link_libraries(mapp_import PUBLIC mapp_model)

add_library(mapp_history STATIC
    libs/history/src/history.cpp libs/history/src/saved_view.cpp libs/history/src/accounting.cpp
    libs/history/src/saved_comparison.cpp libs/history/src/live_history.cpp
    libs/history/src/case_pairing.cpp)
target_include_directories(mapp_history PUBLIC libs/history/include)
target_link_libraries(mapp_history PUBLIC mapp_import mapp_project)

add_library(mapp_project STATIC libs/project/src/project.cpp libs/project/src/import_revision.cpp)
target_include_directories(mapp_project PUBLIC libs/project/include)
target_link_libraries(mapp_project PUBLIC mapp_import)
if(MSVC)
    target_link_libraries(mapp_project PRIVATE winsqlite3)
else()
    find_package(SQLite3 REQUIRED)
    target_link_libraries(mapp_project PRIVATE SQLite::SQLite3)
endif()

include(cmake/BoostAsio.cmake)
mapp_add_boost_asio_headers()
include(cmake/BoostBeast.cmake)
mapp_add_boost_beast_headers()
include(cmake/OpenSSL.cmake)
mapp_add_openssl()
include(cmake/Nghttp2.cmake)
mapp_add_nghttp2()

add_library(mapp_evidence STATIC libs/evidence/src/bundle.cpp libs/evidence/src/projection.cpp)
target_sources(mapp_evidence PRIVATE libs/evidence/src/observations.cpp)
target_include_directories(mapp_evidence PUBLIC libs/evidence/include)
# Packet planning reads frozen Revision and ComparisonNote values without linking project storage.
target_include_directories(mapp_evidence PRIVATE libs/project/include)
target_sources(mapp_evidence PRIVATE libs/evidence/src/packet.cpp)
target_link_libraries(mapp_evidence PUBLIC mapp_model PRIVATE mapp_compare mapp_import OpenSSL::Crypto)
add_dependencies(mapp_evidence mapp_openssl_build)
target_sources(mapp_evidence PRIVATE libs/evidence/src/frame.cpp libs/evidence/src/export_review.cpp)
target_sources(mapp_evidence PRIVATE libs/evidence/src/verify.cpp)
target_sources(mapp_evidence PRIVATE libs/evidence/src/report.cpp)

add_library(mapp_proxy STATIC libs/proxy/src/resources.cpp libs/proxy/src/listener.cpp libs/proxy/src/h2_wire.cpp libs/proxy/src/replay.cpp libs/proxy/src/access.cpp
    libs/proxy/src/ca.cpp libs/proxy/src/scope.cpp libs/proxy/src/rewrite.cpp libs/proxy/src/upstream.cpp
    libs/proxy/src/credential_store.cpp)
target_include_directories(mapp_proxy PUBLIC libs/proxy/include)
target_link_libraries(mapp_proxy PRIVATE mapp_boost_beast)
target_link_libraries(mapp_proxy PUBLIC mapp_model OpenSSL::SSL OpenSSL::Crypto)
target_link_libraries(mapp_proxy PRIVATE nghttp2_static)
# Its public header's deprecated ssize_t APIs are unavailable to MSVC; MAPP
# uses the portable nghttp2_ssize and *2 APIs on every platform.
target_compile_definitions(mapp_proxy PRIVATE NGHTTP2_NO_SSIZE_T)
add_dependencies(mapp_proxy mapp_openssl_build)
if(MSVC)
    target_compile_options(mapp_proxy PRIVATE /bigobj)
    target_link_libraries(mapp_proxy PRIVATE Advapi32 Crypt32)
endif()
target_compile_features(mapp_proxy PUBLIC cxx_std_20)

add_executable(mapp apps/cli/main.cpp apps/cli/history.cpp apps/cli/proxy.cpp)
target_link_libraries(mapp PRIVATE mapp_compare mapp_proxy mapp_history mapp_project)
if(MSVC)
    target_link_libraries(mapp PRIVATE Advapi32)
endif()

# MAP-205 packages the headless process. MAP-206 adds local administration but
# still starts without a data listener; remote ingress is a later S1 task.
# The candidate variant preserves the isolated MAP-205 upgrade rehearsal.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Threads REQUIRED)
    option(MAPP_SERVICE_TEST_CANDIDATE "Build the prior installable S1 test candidate" OFF)
    if(MAPP_SERVICE_TEST_CANDIDATE)
        set(_mapp_service_version "0.1.0~candidate1")
        set(_mapp_service_schema 1)
        set(_mapp_service_read_schema 2)
    else()
        set(_mapp_service_version "0.5.0")
        set(_mapp_service_schema 4)
        set(_mapp_service_read_schema 4)
    endif()
    add_library(mapp_service_admin STATIC apps/service/admin.cpp apps/service/project_acl.cpp
        apps/service/client_auth.cpp apps/service/remote_ingress.cpp)
    target_include_directories(mapp_service_admin PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/service")
    target_link_libraries(mapp_service_admin PUBLIC mapp_project mapp_proxy mapp_history
        PRIVATE Threads::Threads mapp_boost_asio)
    add_executable(mapp_proxyd apps/service/main.cpp)
    target_link_libraries(mapp_proxyd PRIVATE mapp_proxy mapp_service_admin
        mapp_history Threads::Threads)
    target_compile_definitions(mapp_proxyd PRIVATE
        MAPP_SERVICE_VERSION=\"${_mapp_service_version}\"
        MAPP_SERVICE_WRITE_SCHEMA=${_mapp_service_schema}
        MAPP_SERVICE_READ_SCHEMA=${_mapp_service_read_schema})

    include(GNUInstallDirs)
    install(TARGETS mapp_proxyd RUNTIME DESTINATION sbin)
    install(FILES packaging/linux/mapp-proxyd.service
        DESTINATION lib/systemd/system)
    install(FILES docs/guides/linux-service.md
        DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/mapp-proxy-service)
    install(FILES third_party/nghttp2-COPYING
        DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/mapp-proxy-service)

    set(CPACK_GENERATOR "DEB")
    set(CPACK_PACKAGE_NAME "mapp-proxy-service")
    set(CPACK_PACKAGE_VENDOR "MAPP")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "MAPP Linux proxy service host with local administration")
    set(CPACK_PACKAGE_VERSION "${_mapp_service_version}")
    set(CPACK_DEBIAN_PACKAGE_NAME "mapp-proxy-service")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "MAPP maintainers")
    set(CPACK_DEBIAN_PACKAGE_SECTION "net")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS "adduser, systemd")
    set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/postinst;${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/prerm;${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/postrm")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    include(CPack)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(test_saved_timing tests/saved-timing.cpp)
    target_link_libraries(test_saved_timing PRIVATE mapp_history)
    add_test(NAME saved_timing COMMAND test_saved_timing)

    add_executable(test_body_source tests/body-source.cpp)
    target_link_libraries(test_body_source PRIVATE mapp_history)
    if(NOT MSVC)
        target_link_libraries(test_body_source PRIVATE SQLite::SQLite3)
    endif()
    add_test(NAME body_source COMMAND test_body_source)

    add_executable(test_saved_fields tests/saved-fields.cpp)
    target_link_libraries(test_saved_fields PRIVATE mapp_history)
    add_test(NAME saved_fields COMMAND test_saved_fields)

    add_test(NAME saved_cli COMMAND ${CMAKE_COMMAND}
        "-DMAPP=$<TARGET_FILE:mapp>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/saved-cli.cmake")

    add_executable(test_live_history tests/live-history.cpp)
    target_link_libraries(test_live_history PRIVATE mapp_history mapp_project)
    if(MSVC)
        target_link_libraries(test_live_history PRIVATE winsqlite3)
    else()
        target_link_libraries(test_live_history PRIVATE SQLite::SQLite3)
    endif()
    add_test(NAME live_history COMMAND test_live_history)

    add_executable(test_proxy_ca tests/proxy-ca.cpp)
    target_link_libraries(test_proxy_ca PRIVATE mapp_proxy OpenSSL::SSL OpenSSL::Crypto)
    add_dependencies(test_proxy_ca mapp_openssl_build)
    if(MSVC)
        target_link_libraries(test_proxy_ca PRIVATE Advapi32)
    endif()
    add_test(NAME proxy_ca COMMAND test_proxy_ca)

    add_executable(test_proxy_access tests/auth-policy.cpp)
    target_link_libraries(test_proxy_access PRIVATE mapp_proxy)
    add_test(NAME proxy_access COMMAND test_proxy_access)

    add_executable(test_proxy_scope tests/proxy-scope.cpp)
    target_link_libraries(test_proxy_scope PRIVATE mapp_proxy)
    add_test(NAME proxy_scope COMMAND test_proxy_scope)

    add_executable(test_proxy_rewrite tests/proxy-rewrite.cpp)
    target_link_libraries(test_proxy_rewrite PRIVATE mapp_proxy mapp_project)
    if(MSVC)
        target_link_libraries(test_proxy_rewrite PRIVATE winsqlite3)
    else()
        target_link_libraries(test_proxy_rewrite PRIVATE SQLite::SQLite3)
    endif()
    add_test(NAME proxy_rewrite COMMAND test_proxy_rewrite)

    add_executable(test_proxy_listener tests/proxy-listener.cpp)
    target_link_libraries(test_proxy_listener PRIVATE mapp_proxy mapp_boost_asio)
    add_test(NAME proxy_listener COMMAND test_proxy_listener)

    find_package(Python3 3.9 COMPONENTS Interpreter REQUIRED)
    add_executable(test_compatibility tests/compatibility.cpp)
    target_link_libraries(test_compatibility PRIVATE mapp_project mapp_evidence)
    if(MSVC)
        target_link_libraries(test_compatibility PRIVATE winsqlite3)
    else()
        target_link_libraries(test_compatibility PRIVATE SQLite::SQLite3)
    endif()
    add_test(NAME compatibility_library COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/compatibility.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/compatibility-v1"
        $<TARGET_FILE:mapp> $<TARGET_FILE:test_compatibility>)

    add_test(NAME event_fixture COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/events-v1/checkout.py" --check)
    set_tests_properties(event_fixture PROPERTIES FIXTURES_SETUP event_input)
    add_executable(test_events tests/events.cpp)
    target_link_libraries(test_events PRIVATE mapp_project)
    add_test(NAME saved_events COMMAND test_events
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/events-v1/checkout.jsonl")
    set_tests_properties(saved_events PROPERTIES FIXTURES_REQUIRED event_input)

    add_test(NAME delivery_contract COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/delivery-contract.py")
    set_tests_properties(delivery_contract PROPERTIES FIXTURES_SETUP delivery_inputs)

    add_executable(test_saved_case_ids tests/saved-case-ids.cpp)
    target_link_libraries(test_saved_case_ids PRIVATE mapp_history)
    add_test(NAME saved_case_ids COMMAND test_saved_case_ids
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/delivery-v1")
    set_tests_properties(saved_case_ids PROPERTIES FIXTURES_REQUIRED delivery_inputs)

    add_executable(test_case_pairing tests/case-pairing.cpp)
    target_link_libraries(test_case_pairing PRIVATE mapp_history)
    add_test(NAME case_pairing COMMAND test_case_pairing
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/delivery-v1")
    set_tests_properties(case_pairing PROPERTIES FIXTURES_REQUIRED delivery_inputs)

    add_executable(proxy_e2e_host tests/proxy-e2e-host.cpp)
    target_link_libraries(proxy_e2e_host PRIVATE mapp_proxy)
    add_executable(proxy_h2_peer tests/proxy-h2-peer.cpp)
    target_link_libraries(proxy_h2_peer PRIVATE nghttp2_static mapp_boost_asio
        OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(proxy_h2_peer PRIVATE NGHTTP2_NO_SSIZE_T)
    add_dependencies(proxy_h2_peer mapp_openssl_build)
    add_test(NAME proxy_e2e_http COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/proxy-e2e.py" $<TARGET_FILE:proxy_e2e_host>)
    add_test(NAME proxy_product_e2e COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/proxy-product-e2e.py" $<TARGET_FILE:mapp>)
    add_test(NAME proxy_product_h2 COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/proxy-product-h2.py"
        $<TARGET_FILE:mapp> $<TARGET_FILE:proxy_h2_peer>)
    set_tests_properties(proxy_product_h2 PROPERTIES TIMEOUT 90)
    add_test(NAME proxy_product_ws COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/proxy-product-ws.py" $<TARGET_FILE:mapp>)
    set_tests_properties(proxy_product_ws PROPERTIES TIMEOUT 90)
    add_test(NAME proxy_product_rewrite COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/proxy-product-rewrite.py"
        $<TARGET_FILE:mapp> $<TARGET_FILE:proxy_h2_peer>)
    set_tests_properties(proxy_product_rewrite PROPERTIES TIMEOUT 90)
    add_test(NAME proxy_product_replay COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/proxy-product-replay.py" $<TARGET_FILE:mapp>)
    set_tests_properties(proxy_product_replay PROPERTIES TIMEOUT 90)
    add_test(NAME proxy_ws_resources COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/proxy-ws-resources.py" $<TARGET_FILE:proxy_e2e_host>)
    set_tests_properties(proxy_ws_resources PROPERTIES TIMEOUT 90)
    add_test(NAME proxy_fixture COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/proxy-fixture.py")
    add_executable(test_proxy_desktop_text tests/proxy-desktop-text.cpp)
    target_include_directories(test_proxy_desktop_text PRIVATE apps/cli)
    target_link_libraries(test_proxy_desktop_text PRIVATE mapp_model)
    add_test(NAME proxy_desktop_text COMMAND test_proxy_desktop_text)

    if(TARGET mapp_proxyd)
        add_test(NAME service_resources COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/service-resources.py"
            $<TARGET_FILE:proxy_e2e_host> $<TARGET_FILE:proxy_h2_peer>)
        set_tests_properties(service_resources PROPERTIES TIMEOUT 60)
        if(MAPP_SERVICE_TEST_CANDIDATE)
            add_test(NAME service_rollback COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/service-rollback.py" $<TARGET_FILE:mapp_proxyd>)
        else()
            add_test(NAME service_lifecycle COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/service-lifecycle.py" $<TARGET_FILE:mapp_proxyd>)
        endif()
        add_executable(service_admin_host tests/service-admin-host.cpp)
        target_link_libraries(service_admin_host PRIVATE mapp_service_admin Threads::Threads)
        add_test(NAME service_admin COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/service-admin.py" $<TARGET_FILE:service_admin_host>)
        add_test(NAME service_project COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/service-project.py" $<TARGET_FILE:service_admin_host>
            $<TARGET_FILE:service_retention_seed>)
        add_test(NAME service_client_auth COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/service-client-auth.py"
            $<TARGET_FILE:service_admin_host>)
        add_executable(service_remote_host tests/service-remote-host.cpp)
        target_link_libraries(service_remote_host PRIVATE mapp_service_admin mapp_history)
        add_test(NAME service_remote COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/service-remote.py"
            $<TARGET_FILE:service_admin_host> $<TARGET_FILE:service_remote_host>
            $<TARGET_FILE:proxy_h2_peer>)
        set_tests_properties(service_remote PROPERTIES TIMEOUT 90)
        add_test(NAME service_owned_probe COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/service-owned-probe.py"
            $<TARGET_FILE:service_admin_host> $<TARGET_FILE:mapp_proxyd>)
        set_tests_properties(service_owned_probe PROPERTIES TIMEOUT 45)
        add_executable(service_retention_seed tests/service-retention-seed.cpp)
        target_link_libraries(service_retention_seed PRIVATE mapp_history mapp_project)
        add_executable(service_project_acl tests/service-project-acl.cpp)
        target_link_libraries(service_project_acl PRIVATE mapp_service_admin)
        add_test(NAME service_project_acl COMMAND service_project_acl)
        add_test(NAME service_recovery COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/service-recovery.py"
            $<TARGET_FILE:service_admin_host> $<TARGET_FILE:test_compatibility>
            "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/compatibility-v1/projects/v9.sqlite")
        add_executable(service_queued_raw tests/service-queued-raw.cpp)
        target_link_libraries(service_queued_raw PRIVATE mapp_service_admin mapp_proxy mapp_boost_asio)
        add_test(NAME service_queued_raw COMMAND service_queued_raw)
    endif()

    add_executable(test_import_revision tests/import-revision.cpp)
    target_link_libraries(test_import_revision PRIVATE mapp_project)
    add_test(NAME import_revision COMMAND test_import_revision)

    add_executable(test_har_interop tests/har-interop.cpp)
    target_link_libraries(test_har_interop PRIVATE mapp_project)
    add_test(NAME har_interop COMMAND test_har_interop
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/delivery-v1/before.har"
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/delivery-v1/interop-with-pages.har")

    add_executable(test_privacy_markers tests/privacy-markers.cpp)
    target_include_directories(test_privacy_markers PRIVATE fixtures/har-v1)
    target_link_libraries(test_privacy_markers PRIVATE mapp_project)
    add_test(NAME privacy_markers COMMAND test_privacy_markers)

    add_executable(test_accounting tests/accounting.cpp)
    target_link_libraries(test_accounting PRIVATE mapp_history)
    add_test(NAME accounting COMMAND test_accounting accounting.har)
    set_tests_properties(accounting PROPERTIES FIXTURES_REQUIRED har_data)

    add_executable(test_body tests/body.cpp)
    target_link_libraries(test_body PRIVATE mapp_history)
    add_test(NAME body COMMAND test_body "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/har-v1/bodies.har")

    add_executable(test_saved_view tests/saved-view.cpp)
    target_link_libraries(test_saved_view PRIVATE mapp_history)
    add_test(NAME saved_view COMMAND test_saved_view)

    add_executable(test_project tests/project.cpp apps/cli/history.cpp)
    target_include_directories(test_project PRIVATE apps/cli)
    target_link_libraries(test_project PRIVATE mapp_history mapp_compare)
    if(MSVC)
        target_link_libraries(test_project PRIVATE winsqlite3)
    else()
        target_link_libraries(test_project PRIVATE SQLite::SQLite3)
    endif()
    add_test(NAME project COMMAND test_project)

    add_test(NAME har_policy COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/har-policy.cmake")

    add_executable(mapp_fixtures fixtures/har-v1/generate.cpp)
    add_test(NAME har_corpora COMMAND ${CMAKE_COMMAND}
        "-DGENERATOR=$<TARGET_FILE:mapp_fixtures>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/har-corpora.cmake")
    set_tests_properties(har_corpora PROPERTIES FIXTURES_SETUP har_data)

    add_executable(test_har_import tests/har-import.cpp)
    target_link_libraries(test_har_import PRIVATE mapp_import)
    add_test(NAME har_import COMMAND test_har_import accounting.har)
    set_tests_properties(har_import PROPERTIES FIXTURES_REQUIRED har_data)

    # Keep the exhaustive reference independent of all production libraries.
    add_executable(mapp_retention_reference reference/retention.cpp)
    add_test(NAME retention_reference COMMAND ${CMAKE_COMMAND}
        "-DREFERENCE=$<TARGET_FILE:mapp_retention_reference>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/retention-reference.cmake")
    set_tests_properties(retention_reference PROPERTIES FIXTURES_SETUP retention_data)
    add_executable(test_history tests/history.cpp)
    target_link_libraries(test_history PRIVATE mapp_history)
    add_test(NAME history COMMAND test_history retention.txt)
    set_tests_properties(history PROPERTIES FIXTURES_REQUIRED retention_data)

    add_executable(mapp_reference reference/lines.cpp)
    add_test(NAME reference COMMAND ${CMAKE_COMMAND}
        "-DREFERENCE=$<TARGET_FILE:mapp_reference>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference.cmake")

    add_executable(mapp_bundle_reference reference/bundle.cpp)
    add_test(NAME bundle_reference COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/bundle_reference.py" "$<TARGET_FILE:mapp_bundle_reference>")

    add_executable(test_bundle_packet tests/bundle_packet.cpp)
    target_link_libraries(test_bundle_packet PRIVATE mapp_evidence mapp_project)
    add_test(NAME bundle_packet COMMAND test_bundle_packet)

    add_executable(test_bundle_observations tests/bundle_observations.cpp)
    target_link_libraries(test_bundle_observations PRIVATE mapp_evidence mapp_import)
    add_test(NAME bundle_observations COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/bundle_observations.py" "$<TARGET_FILE:test_bundle_observations>")

    add_executable(test_bundle_projection tests/bundle_projection.cpp)
    target_link_libraries(test_bundle_projection PRIVATE mapp_evidence mapp_import)
    add_test(NAME bundle_projection COMMAND test_bundle_projection)

    add_executable(test_bundle_export tests/bundle_export.cpp)
    target_link_libraries(test_bundle_export PRIVATE mapp_evidence)
    add_test(NAME bundle_export COMMAND test_bundle_export)
    set_tests_properties(bundle_export PROPERTIES WORKING_DIRECTORY
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/bundle-v1/DIFF-01.mappbundle")

    add_executable(test_bundle_review tests/bundle_review.cpp)
    target_link_libraries(test_bundle_review PRIVATE mapp_evidence)
    add_test(NAME bundle_review COMMAND test_bundle_review)

    add_executable(test_bundle_verify tests/bundle_verify.cpp)
    target_link_libraries(test_bundle_verify PRIVATE mapp_evidence)
    add_test(NAME bundle_verify COMMAND test_bundle_verify)
    set_tests_properties(bundle_verify PROPERTIES WORKING_DIRECTORY
        "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/bundle-v1/DIFF-01.mappbundle")

    add_executable(test_bundle_report tests/bundle_report.cpp)
    target_link_libraries(test_bundle_report PRIVATE mapp_evidence)
    add_test(NAME bundle_report COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/bundle_report.py" "$<TARGET_FILE:test_bundle_report>")

    add_executable(test_bundle_frame tests/bundle_frame.cpp)
    target_link_libraries(test_bundle_frame PRIVATE mapp_evidence)
    add_test(NAME bundle_frame COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/bundle_frame.py" "$<TARGET_FILE:test_bundle_frame>")

    add_executable(test_bundle_serialization tests/bundle_serialization.cpp)
    target_link_libraries(test_bundle_serialization PRIVATE mapp_evidence)
    add_test(NAME bundle_serialization COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/bundle_serialization.py" "$<TARGET_FILE:test_bundle_serialization>")

    add_executable(test_alignment tests/alignment.cpp)
    target_link_libraries(test_alignment PRIVATE mapp_compare)
    add_test(NAME binary_reference COMMAND mapp_reference --binary-corpus binary.txt)
    set_tests_properties(binary_reference PROPERTIES FIXTURES_SETUP binary_corpus)
    add_test(NAME alignment COMMAND test_alignment binary.txt)
    set_tests_properties(alignment PROPERTIES FIXTURES_REQUIRED binary_corpus)

    add_executable(test_explain tests/explain.cpp)
    target_include_directories(test_explain PRIVATE apps/cli)
    target_link_libraries(test_explain PRIVATE mapp_compare)
    add_test(NAME explain COMMAND test_explain)

    add_executable(test_profiles tests/profiles.cpp)
    target_link_libraries(test_profiles PRIVATE mapp_compare)
    add_test(NAME profiles COMMAND test_profiles)

    add_executable(test_bytes tests/bytes.cpp)
    target_link_libraries(test_bytes PRIVATE mapp_compare mapp_import)
    add_test(NAME bytes COMMAND test_bytes)

    add_executable(test_http_fields tests/http-fields.cpp)
    target_link_libraries(test_http_fields PRIVATE mapp_compare mapp_import)
    add_test(NAME http_fields COMMAND test_http_fields)

    add_executable(test_limits tests/limits.cpp)
    target_link_libraries(test_limits PRIVATE mapp_compare)
    add_test(NAME limits COMMAND test_limits)

    add_executable(test_input tests/input.cpp)
    target_include_directories(test_input PRIVATE apps/cli)
    target_link_libraries(test_input PRIVATE mapp_compare)
    add_test(NAME input COMMAND test_input "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/lines-v1")

    add_executable(test_model tests/model.cpp)
    target_include_directories(test_model PRIVATE apps/cli)
    target_link_libraries(test_model PRIVATE mapp_model)
    add_test(NAME model COMMAND test_model)

    add_executable(test_outcome tests/outcome.cpp)
    target_link_libraries(test_outcome PRIVATE mapp_model)
    add_test(NAME outcome COMMAND test_outcome)

    add_executable(test_settings tests/settings.cpp)
    target_link_libraries(test_settings PRIVATE mapp_model)
    add_test(NAME settings COMMAND test_settings)

    add_executable(test_lines tests/lines.cpp)
    target_link_libraries(test_lines PRIVATE mapp_compare)
    add_test(NAME lines COMMAND test_lines)
    add_test(NAME cli COMMAND ${CMAKE_COMMAND}
        "-DMAPP=$<TARGET_FILE:mapp>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli.cmake")
    add_test(NAME describe COMMAND mapp profile describe lines-v1)
    set_tests_properties(describe PROPERTIES PASS_REGULAR_EXPRESSION "lines-v1.*LF or CRLF")
    add_test(NAME unknown_profile COMMAND mapp profile describe unknown)
    set_tests_properties(unknown_profile PROPERTIES WILL_FAIL TRUE)
endif()

option(MAPP_DESKTOP "Build the native Qt workspace" OFF)
if(MAPP_DESKTOP)
    add_subdirectory(apps/desktop)
endif()
