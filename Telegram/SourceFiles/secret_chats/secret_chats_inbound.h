#pragma once

#include "scheme.h"
#include "secret_chats/secret_chats_task.h"

namespace SecretChats {

class Chat;
enum class InboundAdmission;

Task<InboundAdmission> DeliverEncrypted(
	not_null<Chat*> chat,
	const MTPEncryptedMessage &message,
	std::optional<int32> liveQts = {});

} // namespace SecretChats
