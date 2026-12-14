#pragma once

#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_outbox.h"

namespace SecretChats::ChatHelpers {

[[nodiscard]] EntitiesInText RecordEntities(
		not_null<Main::Session*> session,
		const HistoryRecord &record,
		const QString &text);

} // namespace SecretChats::ChatHelpers
