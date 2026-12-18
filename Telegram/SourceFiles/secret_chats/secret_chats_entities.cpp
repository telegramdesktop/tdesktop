/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_entities.h"

#include "base/flat_map.h"
#include "base/flat_set.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_tl_view.h"
#include "ui/basic_click_handlers.h"

#include <limits>
#include <compare>

namespace SecretChats {
namespace {

constexpr auto kNewEntitiesLayer = 101;
constexpr auto kSpoilerAndCustomEmojiLayer = 144;
constexpr auto kMaxInboundEntities = 1000;
constexpr auto kMaxInboundCustomEmoji = 100;
constexpr auto kMaxInboundPre = 100;
constexpr auto kMaxAutoParseLength = 4096;

struct InboundEntityKey {
	EntityType type = EntityType::Invalid;
	int offset = 0;
	int length = 0;

	friend auto operator<=>(
		const InboundEntityKey &,
		const InboundEntityKey &) = default;
};

[[nodiscard]] bool IsBlockEntity(EntityType type) {
	return (type == EntityType::Pre) || (type == EntityType::Blockquote);
}

[[nodiscard]] bool TryClaimBlockRange(
		base::flat_map<int, int> &blocks,
		int offset,
		int length) {
	const auto end = offset + length;
	const auto next = blocks.upper_bound(offset);
	if (next != blocks.end() && next->first < end) {
		return false;
	}
	if (next != blocks.begin() && std::prev(next)->second > offset) {
		return false;
	}
	blocks.emplace(offset, end);
	return true;
}

[[nodiscard]] bool IsFormattingEntity(const EntityInText &entity) {
	switch (entity.type()) {
	case EntityType::Bold:
	case EntityType::Italic:
	case EntityType::Underline:
	case EntityType::StrikeOut:
	case EntityType::Code:
	case EntityType::Pre:
	case EntityType::Blockquote:
	case EntityType::Spoiler:
	case EntityType::CustomUrl:
	case EntityType::CustomEmoji:
	case EntityType::MentionName:
		return true;
	}
	return false;
}

[[nodiscard]] bool IsInternalUrl(const QString &url) {
	return url.startsWith(u"internal:"_q, Qt::CaseInsensitive);
}

} // namespace

QVector<SecretApi::MTPMessageEntity> EntitiesToSecret(
		const EntitiesInText &entities,
		int32 layer) {
	auto result = QVector<SecretApi::MTPMessageEntity>();
	result.reserve(entities.size());
	for (const auto &entity : entities) {
		if (entity.length() <= 0) {
			continue;
		}
		const auto offset = MTP_int(entity.offset());
		const auto length = MTP_int(entity.length());
		switch (entity.type()) {
		case EntityType::Mention:
			result.push_back(
				SecretApi::MTP_messageEntityMention(
					offset,
					length));
			break;
		case EntityType::MentionName: {
			const auto fields
				= TextUtilities::MentionNameDataToFields(
				entity.data());
			const auto max = uint64(
				std::numeric_limits<int32>::max());
			if (fields.userId > 0 && fields.userId <= max) {
				result.push_back(
					SecretApi::
						MTP_messageEntityMentionName(
					offset,
					length,
					MTP_int(int32(fields.userId))));
			}
		} break;
		case EntityType::Hashtag:
			result.push_back(
				SecretApi::MTP_messageEntityHashtag(
					offset,
					length));
			break;
		case EntityType::Url:
			result.push_back(
				SecretApi::MTP_messageEntityUrl(
					offset,
					length));
			break;
		case EntityType::Email:
			result.push_back(
				SecretApi::MTP_messageEntityEmail(
					offset,
					length));
			break;
		case EntityType::Bold:
			result.push_back(
				SecretApi::MTP_messageEntityBold(
					offset,
					length));
			break;
		case EntityType::Italic:
			result.push_back(
				SecretApi::MTP_messageEntityItalic(
					offset,
					length));
			break;
		case EntityType::Code:
			result.push_back(
				SecretApi::MTP_messageEntityCode(
					offset,
					length));
			break;
		case EntityType::Pre:
			result.push_back(
				SecretApi::MTP_messageEntityPre(
					offset,
					length,
					MTP_string(entity.data())));
			break;
		case EntityType::CustomUrl: {
			const auto external
				= UrlClickHandler::ExternalUrlFromInternalUrl(
				entity.data());
			const auto url = external.isEmpty()
				? entity.data()
				: external;
			if (!IsInternalUrl(url)) {
				result.push_back(
					SecretApi::MTP_messageEntityTextUrl(
						offset,
						length,
						MTP_string(url)));
			}
		} break;
		case EntityType::Underline:
			if (layer >= kNewEntitiesLayer) {
				result.push_back(
					SecretApi::MTP_messageEntityUnderline(
						offset,
						length));
			}
			break;
		case EntityType::StrikeOut:
			if (layer >= kNewEntitiesLayer) {
				result.push_back(
					SecretApi::MTP_messageEntityStrike(
						offset,
						length));
			}
			break;
		case EntityType::Blockquote:
			if (layer >= kNewEntitiesLayer) {
				result.push_back(SecretApi::
						MTP_messageEntityBlockquote(
							offset,
							length));
			}
			break;
		case EntityType::Spoiler:
			if (layer >= kSpoilerAndCustomEmojiLayer) {
				result.push_back(
					SecretApi::MTP_messageEntitySpoiler(
						offset,
						length));
			}
			break;
		case EntityType::CustomEmoji:
			if (layer >= kSpoilerAndCustomEmojiLayer) {
				if (const auto id
					= Data::ParseCustomEmojiData(
						entity.data())) {
					using SecretApi::
						MTP_messageEntityCustomEmoji;
					result.push_back(
						MTP_messageEntityCustomEmoji(
							offset,
							length,
							MTP_long(id)));
				}
			}
			break;
		}
	}
	return result;
}

namespace {

[[nodiscard]] EntitiesInText ConvertEntities(
		not_null<Main::Session*> session,
		const QVector<SecretApi::MTPMessageEntity> &entities,
		const QString *inboundText) {
	auto result = EntitiesInText();
	result.reserve(inboundText
		? std::min<qsizetype>(entities.size(), kMaxInboundEntities)
		: entities.size());
	auto seen = base::flat_set<InboundEntityKey>();
	auto blocks = base::flat_map<int, int>();
	auto customEmoji = 0;
	auto pre = 0;
	for (const auto &entity : entities) {
		const auto before = result.size();
		entity.match([&](
			const SecretApi::MTPDmessageEntityUnknown &) {
		}, [&](const SecretApi::MTPDmessageEntityMention &d) {
			result.push_back({
				EntityType::Mention,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityHashtag &d) {
			result.push_back({
				EntityType::Hashtag,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityBotCommand &d) {
			result.push_back({
				EntityType::BotCommand,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityUrl &d) {
			result.push_back({
				EntityType::Url,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityEmail &d) {
			result.push_back({
				EntityType::Email,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityBold &d) {
			result.push_back({
				EntityType::Bold,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityItalic &d) {
			result.push_back({
				EntityType::Italic,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityCode &d) {
			result.push_back({
				EntityType::Code,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityPre &d) {
			result.push_back({
				EntityType::Pre,
				d.voffset().v,
				d.vlength().v,
				qs(d.vlanguage()),
			});
		}, [&](const SecretApi::MTPDmessageEntityTextUrl &d) {
			const auto url = qs(d.vurl());
			if (IsInternalUrl(url)) {
				return;
			}
			result.push_back({
				EntityType::CustomUrl,
				d.voffset().v,
				d.vlength().v,
				url,
			});
		}, [&](const SecretApi::MTPDmessageEntityMentionName &d) {
			if (d.vuser_id().v <= 0) {
				return;
			}
			const auto userId = UserId(uint64(d.vuser_id().v));
			const auto user = session->data().userLoaded(userId);
			result.push_back({
				EntityType::MentionName,
				d.voffset().v,
				d.vlength().v,
				TextUtilities::MentionNameDataFromFields({
					.selfId =
						session->userId().bare,
					.userId = userId.bare,
					.accessHash = user
					? user->accessHash()
						: 0,
				}),
			});
		}, [&](const SecretApi::MTPDmessageEntityPhone &d) {
			result.push_back({
				EntityType::Phone,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityCashtag &d) {
			result.push_back({
				EntityType::Cashtag,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityBankCard &d) {
			result.push_back({
				EntityType::BankCard,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityUnderline &d) {
			result.push_back({
				EntityType::Underline,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityStrike &d) {
			result.push_back({
				EntityType::StrikeOut,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityBlockquote &d) {
			result.push_back({
				EntityType::Blockquote,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntitySpoiler &d) {
			result.push_back({
				EntityType::Spoiler,
				d.voffset().v,
				d.vlength().v,
			});
		}, [&](const SecretApi::MTPDmessageEntityCustomEmoji &d) {
			if (inboundText && customEmoji >= kMaxInboundCustomEmoji) {
				return;
			}
			result.push_back(
				{
					EntityType::CustomEmoji,
					d.voffset().v,
					d.vlength().v,
					Data::SerializeCustomEmojiId(
						d.vdocument_id().v),
				});
		});
		if (!inboundText || result.size() == before) {
			continue;
		}
		const auto &added = result.back();
		if (!IsFormattingEntity(added)
			|| added.offset() < 0
			|| added.length() <= 0
			|| added.offset() > inboundText->size()
			|| added.length() > inboundText->size() - added.offset()) {
			result.pop_back();
			continue;
		}
		if (added.type() == EntityType::Pre && pre >= kMaxInboundPre) {
			result.pop_back();
			continue;
		}
		if (IsBlockEntity(added.type())) {
			if (!TryClaimBlockRange(blocks, added.offset(), added.length())) {
				result.pop_back();
				continue;
			}
		} else if (!seen.emplace(InboundEntityKey{
			.type = added.type(),
			.offset = added.offset(),
			.length = added.length(),
		}).second) {
			result.pop_back();
			continue;
		}
		if (added.type() == EntityType::CustomEmoji) {
			++customEmoji;
		} else if (added.type() == EntityType::Pre) {
			++pre;
		}
		if (result.size() >= kMaxInboundEntities) {
			break;
		}
	}
	return result;
}

} // namespace

EntitiesInText EntitiesFromSecret(
		not_null<Main::Session*> session,
		const QVector<SecretApi::MTPMessageEntity> &entities) {
	return ConvertEntities(session, entities, nullptr);
}

EntitiesInText InboundEntities(
		not_null<Main::Session*> session,
		const QString &text,
		const QVector<SecretApi::MTPMessageEntity> &entities) {
	const auto scan = (text.size() > kMaxAutoParseLength)
		? text.left(kMaxAutoParseLength)
		: text;
	auto result = TextUtilities::ParseEntities(
		scan,
		TextParseLinks
			| TextParseMentions
			| TextParseHashtags
			| TextParseBotCommands).entities;
	if (scan.size() < text.size() && !text.at(scan.size()).isSpace()) {
		while (!result.empty()
			&& result.back().offset() + result.back().length()
				== scan.size()) {
			result.pop_back();
		}
	}
	const auto formatting = ConvertEntities(session, entities, &text);
	const auto available = kMaxInboundEntities - formatting.size();
	if (result.size() > available) {
		result.erase(result.begin() + available, result.end());
	}
	result += formatting;
	ranges::stable_sort(result, std::less<>(), &EntityInText::offset);
	return result;
}

QByteArray SerializeEntities(
		const QVector<SecretApi::MTPMessageEntity> &entities) {
	if (entities.isEmpty()) {
		return QByteArray();
	}
	const auto boxed = MTPVector<SecretApi::MTPMessageEntity>(
		MTP_vector<SecretApi::MTPMessageEntity>(entities));
	auto serialized = mtpBuffer();
	boxed.write(serialized);
	return QByteArray(
		reinterpret_cast<const char*>(serialized.constData()),
		serialized.size() * sizeof(mtpPrime));
}

QVector<SecretApi::MTPMessageEntity> ParseEntities(
		const QByteArray &serialized) {
	if (serialized.isEmpty() || (serialized.size() % 4 != 0)) {
		return {};
	}
	const auto primes = PrimesView(serialized);
	auto from = primes.data();
	const auto end = from + primes.size();
	auto result = MTPVector<SecretApi::MTPMessageEntity>();
	if (!result.read(from, end)) {
		return {};
	}
	return result.v;
}

} // namespace SecretChats
