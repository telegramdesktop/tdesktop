# This file is part of Telegram Desktop,
# the official desktop application for the Telegram messaging service.
#
# For license and copyright information please follow this link:
# https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL

add_executable(test_calls_broadcast)
init_non_host_target(test_calls_broadcast "(tests)")

nice_target_sources(test_calls_broadcast ${src_loc}
PRIVATE
    calls/broadcast/calls_broadcast_controller.cpp
    calls/broadcast/calls_broadcast_controller.h
    calls/broadcast/calls_broadcast_handoff.cpp
    calls/broadcast/calls_broadcast_handoff.h
    calls/broadcast/calls_broadcast_unified_part.cpp
    calls/broadcast/calls_broadcast_unified_part.h
    tests/test_calls_broadcast.cpp
    tests/test_named_checks.hpp
)

target_include_directories(test_calls_broadcast
PRIVATE
    ${src_loc}
)

target_link_libraries(test_calls_broadcast
PRIVATE
    desktop-app::lib_base
)

set_target_properties(test_calls_broadcast PROPERTIES
    EXCLUDE_FROM_ALL TRUE
    EXCLUDE_FROM_DEFAULT_BUILD TRUE
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test_calls_broadcast
)
