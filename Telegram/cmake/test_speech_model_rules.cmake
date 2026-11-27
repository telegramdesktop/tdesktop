# This file is part of Telegram Desktop,
# the official desktop application for the Telegram messaging service.
#
# For license and copyright information please follow this link:
# https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL

add_executable(test_speech_model_rules)
init_non_host_target(test_speech_model_rules "(tests)")

nice_target_sources(test_speech_model_rules ${src_loc}
PRIVATE
    speech/speech_model_rules.cpp
    speech/speech_model_rules.h
    speech/speech_routing.cpp
    speech/speech_routing.h
    tests/test_named_checks.hpp
    tests/test_speech_model_rules.cpp
)

target_include_directories(test_speech_model_rules
PRIVATE
    ${src_loc}
)

target_link_libraries(test_speech_model_rules
PRIVATE
    desktop-app::lib_base
)

set_target_properties(test_speech_model_rules PROPERTIES
    EXCLUDE_FROM_ALL TRUE
    EXCLUDE_FROM_DEFAULT_BUILD TRUE
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/test_speech_model_rules
)
