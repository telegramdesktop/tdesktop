#pragma once

#include "data/data_types.h"
#include "ui/text/text_entity.h"

class SecretChatData;

namespace SecretChats {

struct ForwardResult {
	Data::ForwardDraft remaining;
	bool commentSent = false;

	[[nodiscard]] bool complete() const {
		return commentSent && remaining.ids.empty();
	}
};

struct ForwardStep {
	FullMsgId source;
	TextWithEntities caption;
	uint64 groupedId = 0;
	Fn<bool()> valid;
	Fn<void(bool)> done;
	bool accepted = false;

	~ForwardStep();
};

[[nodiscard]] bool CanForward(
	not_null<PeerData*> peer,
	const HistoryItemsList &items);

void Forward(
	not_null<SecretChatData*> peer,
	Data::ForwardDraft draft,
	const TextWithTags &comment,
	Fn<void(ForwardResult)> done,
	FullMsgId commentReply = {});

} // namespace SecretChats
