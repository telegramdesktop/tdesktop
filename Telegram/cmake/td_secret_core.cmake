# This file is part of Telegram Desktop,
# the official desktop application for the Telegram messaging service.
#
# For license and copyright information please follow this link:
# https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL

set(td_secret_core_sources
    platform/linux/secret_chat_sync_linux.cpp
    platform/mac/secret_chat_sync_mac.cpp
    platform/posix/secret_chat_database_posix.cpp
    platform/posix/secret_chat_file_posix.cpp
    platform/win/secret_chat_database_win.cpp
    platform/win/secret_chat_file_win.cpp
    secret_chats/secret_chats_deletion.h
    secret_chats/secret_chats_deletion_core.cpp
    secret_chats/secret_chats_deletion_core.h
    secret_chats/secret_chats_encryption.cpp
    secret_chats/secret_chats_encryption.h
    secret_chats/secret_chats_inbound_core.cpp
    secret_chats/secret_chats_inbound_core.h
    secret_chats/secret_chats_lifetime.h
    secret_chats/secret_chats_media_tl.cpp
    secret_chats/secret_chats_media_tl.h
    secret_chats/secret_chats_outbox.cpp
    secret_chats/secret_chats_outbox.h
    secret_chats/secret_chats_protocol.cpp
    secret_chats/secret_chats_protocol.h
    secret_chats/secret_chats_rekey.cpp
    secret_chats/secret_chats_rekey.h
    secret_chats/secret_chats_resend.cpp
    secret_chats/secret_chats_resend.h
    secret_chats/secret_chats_search_text.cpp
    secret_chats/secret_chats_search_text.h
    secret_chats/secret_chats_seq_no.cpp
    secret_chats/secret_chats_seq_no.h
    secret_chats/secret_chats_store.cpp
    secret_chats/secret_chats_store.h
    secret_chats/secret_chats_task.h
    secret_chats/secret_chats_tl_view.h
    secret_chats/secret_chats_ttl_core.cpp
    secret_chats/secret_chats_ttl_core.h
    secret_chats/secret_core_pch.h
    storage/details/storage_secret_chat_database.cpp
    storage/details/storage_secret_chat_database_deadline.cpp
    storage/details/storage_secret_chat_database_deadline.h
    storage/details/storage_secret_chat_database_heads.cpp
    storage/details/storage_secret_chat_database_heads.h
    storage/details/storage_secret_chat_database_inbound.cpp
    storage/details/storage_secret_chat_database_inbound.h
    storage/details/storage_secret_chat_database_triggers.cpp
    storage/details/storage_secret_chat_database_triggers.h
    storage/details/storage_secret_chat_database_vfs.cpp
    storage/details/storage_secret_chat_database_vfs.h
    storage/details/storage_secret_chat_database.h
    storage/details/storage_secret_chat_database_sql.h
    storage/details/storage_secret_chat_deletion_snapshot.cpp
    storage/details/storage_secret_chat_deletion_snapshot.h
    storage/details/storage_secret_chat_records.h
    storage/details/storage_secret_chat_file.cpp
    storage/details/storage_secret_chat_file.h
    storage/details/storage_secret_chat_master.cpp
    storage/details/storage_secret_chat_master.h
    storage/details/storage_secret_chat_master_file.cpp
    storage/details/storage_secret_chat_master_file.h
)

add_library(td_secret_core OBJECT)
init_non_host_target(td_secret_core)
add_library(tdesktop::td_secret_core ALIAS td_secret_core)

target_precompile_headers(td_secret_core PRIVATE ${src_loc}/secret_chats/secret_core_pch.h)
nice_target_sources(td_secret_core ${src_loc}
PRIVATE
    ${td_secret_core_sources}
)

target_include_directories(td_secret_core
PUBLIC
    ${src_loc}
)

target_link_libraries(td_secret_core
PUBLIC
    td_sqlcipher
    desktop-app::lib_base
    desktop-app::lib_storage
    tdesktop::td_scheme
    tdesktop::td_secret_scheme
)
