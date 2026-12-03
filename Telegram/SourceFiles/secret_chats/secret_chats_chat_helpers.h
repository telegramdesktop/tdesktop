#pragma once

#include "secret_chats/secret_chats_chat.h"
#include "secret_scheme.h"

namespace SecretChats::ChatHelpers {

[[nodiscard]] QByteArray BuildWrapper(
		ChatState &state,
		int xIn,
		const SecretApi::MTPDecryptedMessage &message);
[[nodiscard]] QByteArray BuildWrapper(
	int layer,
	int inSeqNo,
	int outSeqNo,
	const SecretApi::MTPDecryptedMessage &message);
[[nodiscard]] EntitiesInText RecordEntities(
		not_null<Main::Session*> session,
		const HistoryRecord &record,
		const QString &text);

} // namespace SecretChats::ChatHelpers
