/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/serialize_draft_replies.h"

#include "api/api_text_entities.h"
#include "storage/serialize_common.h"

namespace Serialize {
namespace {

[[nodiscard]] mtpBuffer SerializeEntities(
		not_null<Main::Session*> session,
		const EntitiesInText &entities) {
	auto result = mtpBuffer();
	if (!entities.isEmpty()) {
		Api::EntitiesToMTP(
			session,
			entities,
			Api::ConvertOption::SkipLocal).write(result);
	}
	return result;
}

[[nodiscard]] EntitiesInText DeserializeEntities(
		not_null<Main::Session*> session,
		const QByteArray &serialized) {
	auto from = reinterpret_cast<const mtpPrime*>(serialized.constData());
	const auto till = from + serialized.size() / sizeof(mtpPrime);
	auto entities = MTPVector<MTPMessageEntity>();
	return entities.read(from, till)
		? Api::EntitiesFromMTP(session, entities.v)
		: EntitiesInText();
}

} // namespace

void writeDraftReplies(
		QDataStream &stream,
		not_null<Main::Session*> session,
		const std::vector<std::pair<Data::DraftKey, FullReplyTo>> &replies) {
	if (replies.empty()) {
		return;
	}
	stream << quint32(replies.size());
	for (const auto &[key, reply] : replies) {
		const auto entities = SerializeEntities(
			session,
			reply.quote.entities);
		stream
			<< key.serialize()
			<< reply.quote.text
			<< Serialize::bytes(bytes::make_span(entities))
			<< qint32(reply.quoteOffset)
			<< qint32(reply.todoItemId)
			<< reply.pollOption;
	}
}

void readDraftReplies(
		QDataStream &stream,
		not_null<Main::Session*> session,
		Data::HistoryDrafts &drafts) {
	if (stream.atEnd()) {
		return;
	}
	quint32 count = 0;
	stream >> count;
	for (auto i = 0; i != count; ++i) {
		qint64 key = 0;
		QString text;
		QByteArray entities;
		qint32 offset = 0, todoItemId = 0;
		QByteArray pollOption;
		stream
			>> key
			>> text
			>> entities
			>> offset
			>> todoItemId
			>> pollOption;
		if (stream.status() != QDataStream::Ok) {
			return;
		}
		const auto j = drafts.find(Data::DraftKey::FromSerialized(key));
		if (j != end(drafts)) {
			auto &reply = j->second->reply;
			reply.quote = TextWithEntities{
				text,
				DeserializeEntities(session, entities),
			};
			reply.quoteOffset = offset;
			reply.todoItemId = todoItemId;
			reply.pollOption = pollOption;
		}
	}
}

} // namespace Serialize
