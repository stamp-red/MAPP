# OpenSSL is built from the official, SHA-256-pinned 3.5.10 source release.
# ExternalProject downloads only during the build, never during configure.
# Place the verified archive in build/_vendor/openssl-downloads to build offline.
include(ExternalProject)

function(mapp_add_openssl)
    if(TARGET OpenSSL::Crypto)
        message(FATAL_ERROR "An OpenSSL target already exists before the pinned source build")
    endif()

    find_package(Perl REQUIRED)
    if(WIN32)
        if(NOT MSVC)
            message(FATAL_ERROR "The pinned Windows OpenSSL build requires MSVC")
        endif()
        find_program(_openssl_make NAMES nmake REQUIRED)
        set(_openssl_target VC-WIN64A)
        set(_library_suffix .lib)
        set(_openssl_system_libraries ws2_32 gdi32 advapi32 crypt32 user32)
        set(_build_command "${_openssl_make}" build_libs)
    else()
        find_program(_openssl_make NAMES gmake make REQUIRED)
        set(_openssl_target)
        set(_library_suffix .a)
        find_package(Threads REQUIRED)
        set(_openssl_system_libraries Threads::Threads ${CMAKE_DL_LIBS})
        include(ProcessorCount)
        ProcessorCount(_cores)
        if(_cores LESS 1)
            set(_cores 2)
        elseif(_cores GREATER 8)
            set(_cores 8)
        endif()
        set(_build_command "${_openssl_make}" "-j${_cores}" build_libs)
    endif()

    set(_openssl_hash 809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03)
    set(_openssl_root "${CMAKE_CURRENT_BINARY_DIR}/_vendor/openssl-3.5.10")
    set(_openssl_source "${_openssl_root}/source")
    set(_openssl_include "${_openssl_source}/include")
    set(_openssl_crypto "${_openssl_source}/libcrypto${_library_suffix}")
    set(_openssl_ssl "${_openssl_source}/libssl${_library_suffix}")
    # CMake validates imported include directories at generation. ExternalProject
    # replaces this empty directory with the authenticated archive at build time.
    file(MAKE_DIRECTORY "${_openssl_include}")

    ExternalProject_Add(mapp_openssl_build
        URL "https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz"
        URL_HASH "SHA256=${_openssl_hash}"
        DOWNLOAD_NAME openssl-3.5.10.tar.gz
        DOWNLOAD_DIR "${CMAKE_SOURCE_DIR}/build/_vendor/openssl-downloads"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        PREFIX "${_openssl_root}/steps"
        SOURCE_DIR "${_openssl_source}"
        BUILD_IN_SOURCE TRUE
        CONFIGURE_COMMAND "${PERL_EXECUTABLE}" Configure ${_openssl_target}
            no-apps no-docs no-shared no-asm no-makedepend
            "--prefix=${_openssl_root}/install" --libdir=lib
        BUILD_COMMAND ${_build_command}
        BUILD_BYPRODUCTS "${_openssl_crypto}" "${_openssl_ssl}"
        INSTALL_COMMAND ""
        LOG_CONFIGURE ON
        LOG_BUILD ON)

    add_library(OpenSSL::Crypto STATIC IMPORTED GLOBAL)
    set_target_properties(OpenSSL::Crypto PROPERTIES
        IMPORTED_LOCATION "${_openssl_crypto}"
        INTERFACE_INCLUDE_DIRECTORIES "${_openssl_include}"
        INTERFACE_LINK_LIBRARIES "${_openssl_system_libraries}")
    add_library(OpenSSL::SSL STATIC IMPORTED GLOBAL)
    set_target_properties(OpenSSL::SSL PROPERTIES
        IMPORTED_LOCATION "${_openssl_ssl}"
        INTERFACE_INCLUDE_DIRECTORIES "${_openssl_include}"
        INTERFACE_LINK_LIBRARIES OpenSSL::Crypto)
endfunction()
