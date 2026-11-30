set(TDESKTOP_TESTS_DIR "${CMAKE_SOURCE_DIR}/../tests_tdesktop" CACHE PATH
    "Path to the Telegram Desktop tests repository")
set(tdesktop_external_tests_entry "${TDESKTOP_TESTS_DIR}/Telegram/cmake/tdesktop_tests.cmake")
set(tdesktop_external_tests_default OFF)
if (CMAKE_BUILD_TYPE STREQUAL "Debug"
    AND EXISTS "${tdesktop_external_tests_entry}")
    set(tdesktop_external_tests_default ON)
endif()
option(TDESKTOP_BUILD_EXTERNAL_TESTS "Build tests from tests_tdesktop"
    ${tdesktop_external_tests_default})
if (TDESKTOP_BUILD_EXTERNAL_TESTS)
    include("${tdesktop_external_tests_entry}" OPTIONAL RESULT_VARIABLE tdesktop_external_tests_loaded)
    if (tdesktop_external_tests_loaded STREQUAL "NOTFOUND")
        message(STATUS "External Telegram Desktop tests are unavailable in ${TDESKTOP_TESTS_DIR}")
    endif()
endif()
