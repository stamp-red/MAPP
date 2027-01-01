# A fresh Desktop component install is the product under test. Running the
# same owned-client Qt fixture from its bin directory proves sibling CLI
# packaging instead of finding an executable elsewhere on PATH.
if(NOT MAPP_INSTALL_PREFIX STREQUAL "${MAPP_BINARY_DIR}/map187-installed-acceptance")
    message(FATAL_ERROR "Installed proxy test prefix is outside its build directory")
endif()
file(REMOVE_RECURSE "${MAPP_INSTALL_PREFIX}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${MAPP_BINARY_DIR}" --component Desktop
            --prefix "${MAPP_INSTALL_PREFIX}"
    RESULT_VARIABLE installed
    OUTPUT_VARIABLE install_output
    ERROR_VARIABLE install_error
    TIMEOUT 30)
if(NOT installed STREQUAL "0")
    message(FATAL_ERROR "Desktop component install failed: ${installed}\n${install_error}")
endif()

if(WIN32)
    set(suffix ".exe")
else()
    set(suffix "")
endif()
set(bin "${MAPP_INSTALL_PREFIX}/bin")
if(NOT EXISTS "${bin}/mapp${suffix}" OR NOT EXISTS "${bin}/mapp_desktop${suffix}")
    message(FATAL_ERROR "Desktop install lacks the packaged desktop or sibling CLI")
endif()
file(COPY "${MAPP_TEST_BINARY}" DESTINATION "${bin}")
get_filename_component(test_name "${MAPP_TEST_BINARY}" NAME)
set(ENV{QT_QPA_PLATFORM} offscreen)
execute_process(COMMAND "${bin}/mapp_desktop${suffix}" --smoke
                RESULT_VARIABLE smoke OUTPUT_VARIABLE smoke_out ERROR_VARIABLE smoke_error
                TIMEOUT 20)
if(NOT smoke STREQUAL "0")
    message(FATAL_ERROR "Installed desktop smoke failed: ${smoke}\n${smoke_error}")
endif()
execute_process(COMMAND "${bin}/${test_name}"
                RESULT_VARIABLE product OUTPUT_VARIABLE product_out ERROR_VARIABLE product_error
                TIMEOUT 80)
if(NOT product STREQUAL "0")
    message(FATAL_ERROR "Installed owned-client Qt product test failed: ${product}\n"
                        "${product_out}\n${product_error}")
endif()
message(STATUS "Installed Desktop component, sibling CLI, smoke and owned-client proxy test passed")
