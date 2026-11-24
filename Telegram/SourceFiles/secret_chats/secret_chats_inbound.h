#pragma once

#include "scheme.h"

namespace SecretChats {

class Chat;
enum class InboundAdmission;

InboundAdmission DeliverEncrypted(
	not_null<Chat*> chat,
	const MTPEncryptedMessage &message);

} // namespace SecretChats
