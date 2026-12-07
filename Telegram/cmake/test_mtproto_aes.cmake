# This file is part of Telegram Desktop,
# the official desktop application for the Telegram messaging service.
#
# For license and copyright information please follow this link:
# https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL

add_executable(test_mtproto_aes)
init_non_host_target(test_mtproto_aes "(tests)")

target_precompile_headers(test_mtproto_aes PRIVATE ${src_loc}/mtproto/mtproto_pch.h)
nice_target_sources(test_mtproto_aes ${src_loc}
PRIVATE
    mtproto/details/mtproto_dump_to_text.cpp
    mtproto/details/mtproto_dump_to_text.h
    mtproto/mtproto_auth_key.cpp
    mtproto/mtproto_auth_key.h
    mtproto/mtproto_pch.h
    tests/test_mtproto_aes.cpp
    tests/test_named_checks.hpp
)

target_include_directories(test_mtproto_aes
PRIVATE
    ${src_loc}
)

target_link_libraries(test_mtproto_aes
PRIVATE
    tdesktop::td_scheme
    desktop-app::lib_tl
    desktop-app::lib_base
    desktop-app::lib_storage
    desktop-app::external_openssl
    desktop-app::external_zlib
)

set_target_properties(test_mtproto_aes PROPERTIES
    EXCLUDE_FROM_ALL TRUE
    EXCLUDE_FROM_DEFAULT_BUILD TRUE
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test_mtproto_aes
)
