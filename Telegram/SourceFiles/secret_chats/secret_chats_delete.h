#pragma once

#include "secret_chats/secret_chats_store.h"
#include "storage/details/storage_secret_chat_deletion_snapshot.h"

namespace SecretChats {

struct PendingScrub {
	Storage::details::DeletionTarget target;
	EnvelopeFile file;
};

} // namespace SecretChats
