set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ROOT}/scripts/fetch_online_deps.py")
execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${ROOT}/scripts/fetch_online_deps.py" --path
  RESULT_VARIABLE ONLINE_DEPS_RESULT
  OUTPUT_VARIABLE ONLINE_DEPS_ROOT
  OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT ONLINE_DEPS_RESULT STREQUAL "0")
  message(FATAL_ERROR "Prepare the online libraries with python3 scripts/fetch_online_deps.py before configuring")
endif()

# mbedTLS (TLS and certificates) and nghttp2 (HTTP/2) for the in-host online services (dm/host/online)
# mbedTLS 4: the sources and include directories of upstream's library/Makefile (TLS and X.509, TF-PSA-Crypto, and the optional drivers it lists, which the default
# configuration leaves off)
set(TFPSA ${ONLINE_DEPS_ROOT}/mbedtls/tf-psa-crypto)
set(TFDRV ${TFPSA}/drivers)
file(GLOB MBEDTLS_C CONFIGURE_DEPENDS ${ONLINE_DEPS_ROOT}/mbedtls/library/*.c ${TFPSA}/core/*.c ${TFPSA}/dispatch/*.c ${TFPSA}/extras/*.c ${TFPSA}/platform/*.c ${TFPSA}/utilities/*.c
     ${TFDRV}/builtin/src/*.c ${TFDRV}/pqcp/src/*.c)
list(APPEND MBEDTLS_C ${TFDRV}/everest/library/x25519.c ${TFDRV}/everest/library/Hacl_Curve25519_joined.c ${TFDRV}/p256-m/p256-m_driver_entrypoints.c ${TFDRV}/p256-m/p256-m/p256-m.c)
set(MBEDTLS_PUBLIC_INC ${ONLINE_DEPS_ROOT}/mbedtls/include ${TFPSA}/include ${TFDRV}/builtin/include ${TFDRV}/everest/include ${TFDRV}/everest/include/tf-psa-crypto/private/everest
    ${TFDRV}/everest/include/tf-psa-crypto/private/everest/kremlib ${TFDRV}/p256-m ${TFDRV}/pqcp/include)
add_library(mbedtls STATIC ${MBEDTLS_C})
target_include_directories(mbedtls PRIVATE ${ONLINE_DEPS_ROOT}/mbedtls/library ${TFPSA}/core ${TFDRV}/builtin/src ${TFPSA}/dispatch ${TFPSA}/extras ${TFPSA}/platform ${TFPSA}/utilities
    ${TFDRV}/pqcp/src ${TFDRV}/pqcp/mldsa-native/mldsa PUBLIC ${MBEDTLS_PUBLIC_INC})
target_compile_options(mbedtls PRIVATE -O2 -w -fvisibility=hidden)
file(GLOB NGHTTP2_C CONFIGURE_DEPENDS ${ONLINE_DEPS_ROOT}/nghttp2/lib/*.c)
add_library(nghttp2 STATIC ${NGHTTP2_C})
target_include_directories(nghttp2 PUBLIC ${ONLINE_DEPS_ROOT}/nghttp2/lib/includes PRIVATE ${ONLINE_DEPS_ROOT}/nghttp2/lib)
target_compile_definitions(nghttp2 PUBLIC NGHTTP2_STATICLIB PRIVATE HAVE_ARPA_INET_H HAVE_NETINET_IN_H)
target_compile_options(nghttp2 PRIVATE -O2 -w -fvisibility=hidden)
