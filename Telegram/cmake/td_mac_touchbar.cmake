# This file is part of Telegram Desktop,
# the official desktop application for the Telegram messaging service.
#
# For license and copyright information please follow this link:
# https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL

add_library(td_mac_touchbar OBJECT)
init_non_host_target(td_mac_touchbar)
add_library(tdesktop::td_mac_touchbar ALIAS td_mac_touchbar)

target_precompile_headers(td_mac_touchbar PRIVATE ${src_loc}/ui/ui_pch.h)
nice_target_sources(td_mac_touchbar ${src_loc}
PRIVATE
    platform/mac/touchbar/mac_touchbar_audio.h
    platform/mac/touchbar/mac_touchbar_audio.mm
    platform/mac/touchbar/mac_touchbar_common.h
    platform/mac/touchbar/mac_touchbar_common.mm
    platform/mac/touchbar/mac_touchbar_controls.h
    platform/mac/touchbar/mac_touchbar_controls.mm
    platform/mac/touchbar/mac_touchbar_host.h
    platform/mac/touchbar/mac_touchbar_main.h
    platform/mac/touchbar/mac_touchbar_main.mm
    platform/mac/touchbar/mac_touchbar_manager.h
    platform/mac/touchbar/mac_touchbar_manager.mm
    platform/mac/touchbar/mac_touchbar_media_view.h
    platform/mac/touchbar/mac_touchbar_media_view.mm
    platform/mac/touchbar/items/mac_formatter_item.h
    platform/mac/touchbar/items/mac_formatter_item.mm
    platform/mac/touchbar/items/mac_pinned_chat_accessibility.h
    platform/mac/touchbar/items/mac_pinned_chat_accessibility.mm
    platform/mac/touchbar/items/mac_pinned_chats_item.h
    platform/mac/touchbar/items/mac_pinned_chats_item.mm
    platform/mac/touchbar/items/mac_scrubber_item.h
    platform/mac/touchbar/items/mac_scrubber_item.mm
    platform/mac/touchbar/items/mac_sticker_item_view.h
    platform/mac/touchbar/items/mac_sticker_item_view.mm
    platform/mac/touchbar/items/mac_touchbar_emoji_images.h
    platform/mac/touchbar/items/mac_touchbar_emoji_images.mm
)

target_include_directories(td_mac_touchbar
PUBLIC
    ${src_loc}
)

target_link_libraries(td_mac_touchbar
PUBLIC
    desktop-app::lib_base
    desktop-app::lib_ui
    tdesktop::td_lang
PRIVATE
    tdesktop::td_ui
)
