# This file is part of Telegram Desktop,
# the official desktop application for the Telegram messaging service.
#
# For license and copyright information please follow this link:
# https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL

add_library(td_secret_scheme OBJECT)
init_non_host_target(td_secret_scheme)
add_library(tdesktop::td_secret_scheme ALIAS td_secret_scheme)

include(cmake/generate_secret_scheme.cmake)

generate_secret_scheme(td_secret_scheme ${src_loc}/codegen/scheme/codegen_secret_scheme.py ${src_loc}/mtproto/scheme/secret_api.tl)

nice_target_sources(td_secret_scheme ${src_loc}/mtproto/scheme
PRIVATE
    secret_api.tl
)

target_include_directories(td_secret_scheme
PUBLIC
    ${src_loc}
)

target_link_libraries(td_secret_scheme
PUBLIC
    desktop-app::lib_base
    desktop-app::lib_tl
)
