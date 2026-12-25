/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "inline_bots/inline_bot_send_data.h"

#include "api/api_text_entities.h"
#include "base/random.h"
#include "data/data_document.h"
#include "history/history.h"
#include "history/history_item.h"
#include "inline_bots/inline_bot_result.h"
#include "iv/iv_rich_page.h"
#include "storage/localstorage.h"
#include "ui/text/format_values.h" // Ui::FormatPhone

namespace InlineBots {
namespace internal {
namespace {

[[nodiscard]] MTPWebPage AddressOnlyWebPage(const QString &url) {
	return MTP_webPage(
		MTP_flags(MTPDwebPage::Flag::f_title),
		MTP_long(base::RandomValue<WebPageId>()),
		MTP_string(url),
		MTP_string(url),
		MTP_int(0), // hash
		MTPstring(), // type
		MTPstring(), // site_name
		MTP_string(url),
		MTPstring(), // description
		MTPPhoto(),
		MTPstring(), // embed_url
		MTPstring(), // embed_type
		MTPint(), // embed_width
		MTPint(), // embed_height
		MTPint(), // duration
		MTPstring(), // author
		MTPDocument(),
		MTPPage(),
		MTPVector<MTPWebPageAttribute>());
}

[[nodiscard]] bool HasLinks(const TextWithEntities &text) {
	const auto link = [](const EntityInText &entity) {
		return (entity.type() == EntityType::Url)
			|| (entity.type() == EntityType::CustomUrl);
	};
	auto parsed = TextWithEntities{ text.text };
	TextUtilities::ParseEntities(parsed, TextParseLinks);
	return ranges::any_of(text.entities, link)
		|| ranges::any_of(parsed.entities, link);
}

} // namespace

QString SendData::getLayoutTitle(const Result *owner) const {
	return owner->_title;
}

QString SendData::getLayoutDescription(const Result *owner) const {
	return owner->_description;
}

not_null<HistoryItem*> SendDataCommon::makeMessage(
		const Result *owner,
		not_null<History*> history,
		HistoryItemCommonFields &&fields) const {
	auto distinct = getSentMessageFields();
	if (fields.replyTo) {
		fields.flags |= MessageFlag::HasReplyInfo;
	}
	if (distinct.invertMedia) {
		fields.flags |= MessageFlag::InvertMedia;
	}
	return history->makeMessage(
		std::move(fields),
		std::move(distinct.text),
		std::move(distinct.media));
}

Data::SendError SendDataCommon::getErrorOnSend(
		const Result *owner,
		not_null<History*> history) const {
	const auto type = ChatRestriction::SendOther;
	return Data::RestrictionError(history->peer, type);
}

auto SendText::webPageRequest() const
-> std::optional<MTPmessages_GetWebPagePreview> {
	using Flag = MTPmessages_GetWebPagePreview::Flag;
	if (_webpage.removed) {
		return std::nullopt;
	} else if (!_webpage.url.isEmpty()) {
		return MTPmessages_GetWebPagePreview(
			MTP_flags(0),
			MTP_string(_webpage.url),
			MTPVector<MTPMessageEntity>());
	} else if (!HasLinks({ _message, _entities })) {
		return std::nullopt;
	}
	return MTPmessages_GetWebPagePreview(
		MTP_flags(Flag::f_entities),
		MTP_string(_message),
		Api::EntitiesToMTP(
			&session(),
			_entities,
			Api::ConvertOption::SkipLocal));
}

void SendText::applyWebPage(const MTPMessageMedia &media) {
	using Flag = MTPDmessageMediaWebPage::Flag;
	auto url = _webpage.url;
	auto page = std::optional<MTPWebPage>();
	if (media.type() == mtpc_messageMediaWebPage) {
		const auto &received = media.c_messageMediaWebPage().vwebpage();
		received.match([&](const MTPDwebPage &) {
			page = received;
		}, [&](const MTPDwebPagePending &data) {
			if (url.isEmpty()) {
				url = qs(data.vurl().value_or_empty());
			}
		}, [](const auto &) {
		});
	}
	if (!page && url.isEmpty()) {
		return;
	} else if (!page) {
		page = AddressOnlyWebPage(url);
	}
	_media = MTP_messageMediaWebPage(
		MTP_flags(Flag()
			| (_webpage.forceLargeMedia ? Flag::f_force_large_media : Flag())
			| (_webpage.forceSmallMedia ? Flag::f_force_small_media : Flag())
			| (_webpage.manual ? Flag::f_manual : Flag())),
		*page);
}

SendDataCommon::SentMessageFields SendText::getSentMessageFields() const {
	return {
		.text = { _message, _entities },
		.media = _media,
		.invertMedia = (_webpage.invert
			&& _media.type() == mtpc_messageMediaWebPage),
	};
}

SendRichMessage::SendRichMessage(
	not_null<Main::Session*> session,
	const MTPRichMessage &message)
: SendData(session)
, _page(Iv::ParseRichPage(session, message))
, _summary(Iv::FlattenRichPageSummary(_page)) {
}

bool SendRichMessage::isValid() const {
	return _page && !_page->blocks.empty();
}

not_null<HistoryItem*> SendRichMessage::makeMessage(
		const Result *owner,
		not_null<History*> history,
		HistoryItemCommonFields &&fields) const {
	if (fields.replyTo) {
		fields.flags |= MessageFlag::HasReplyInfo;
	}
	const auto item = history->makeMessage(
		std::move(fields),
		_summary,
		MTP_messageMediaEmpty());
	item->setRichPage(_page);
	return item;
}

Data::SendError SendRichMessage::getErrorOnSend(
		const Result *owner,
		not_null<History*> history) const {
	const auto type = ChatRestriction::SendOther;
	return Data::RestrictionError(history->peer, type);
}

QString SendRichMessage::getLayoutDescription(const Result *owner) const {
	auto result = SendData::getLayoutDescription(owner);
	if (result.isEmpty()) {
		return _summary.text;
	}
	return result;
}

SendDataCommon::SentMessageFields SendGeo::getSentMessageFields() const {
	if (_period) {
		using Flag = MTPDmessageMediaGeoLive::Flag;
		return { .media = MTP_messageMediaGeoLive(
			MTP_flags((_heading ? Flag::f_heading : Flag(0))
				| (_proximityNotificationRadius
					? Flag::f_proximity_notification_radius
					: Flag(0))),
			_location->toMTP(),
			MTP_int(_heading.value_or(0)),
			MTP_int(*_period),
			MTP_int(_proximityNotificationRadius.value_or(0))) };
	}
	return { .media = MTP_messageMediaGeo(_location->toMTP()) };
}

SendDataCommon::SentMessageFields SendVenue::getSentMessageFields() const {
	return { .media = MTP_messageMediaVenue(
		_location->toMTP(),
		MTP_string(_title),
		MTP_string(_address),
		MTP_string(_provider),
		MTP_string(_venueId),
		MTP_string(QString())) }; // venue_type
}

SendDataCommon::SentMessageFields SendContact::getSentMessageFields() const {
	return {
		.media = MTP_messageMediaContact(
			MTP_string(_phoneNumber),
			MTP_string(_firstName),
			MTP_string(_lastName),
			MTP_string(_vcard),
			MTP_long(0)), // user_id
	};
}

QString SendContact::getLayoutDescription(const Result *owner) const {
	auto result = SendData::getLayoutDescription(owner);
	if (result.isEmpty()) {
		return Ui::FormatPhone(_phoneNumber);
	}
	return result;
}

not_null<HistoryItem*> SendPhoto::makeMessage(
		const Result *owner,
		not_null<History*> history,
		HistoryItemCommonFields &&fields) const {
	return history->makeMessage(
		std::move(fields),
		_photo,
		TextWithEntities{ _message, _entities });
}

Data::SendError SendPhoto::getErrorOnSend(
		const Result *owner,
		not_null<History*> history) const {
	const auto type = ChatRestriction::SendPhotos;
	return Data::RestrictionError(history->peer, type);
}

not_null<HistoryItem*> SendFile::makeMessage(
		const Result *owner,
		not_null<History*> history,
		HistoryItemCommonFields &&fields) const {
	return history->makeMessage(
		std::move(fields),
		_document,
		TextWithEntities{ _message, _entities });
}

Data::SendError SendFile::getErrorOnSend(
		const Result *owner,
		not_null<History*> history) const {
	const auto type = _document->requiredSendRight();
	return Data::RestrictionError(history->peer, type);
}

not_null<HistoryItem*> SendGame::makeMessage(
		const Result *owner,
		not_null<History*> history,
		HistoryItemCommonFields &&fields) const {
	return history->makeMessage(std::move(fields), _game);
}

Data::SendError SendGame::getErrorOnSend(
		const Result *owner,
		not_null<History*> history) const {
	const auto type = ChatRestriction::SendGames;
	return Data::RestrictionError(history->peer, type);
}

SendDataCommon::SentMessageFields SendInvoice::getSentMessageFields() const {
	return { .media = _media };
}

QString SendInvoice::getLayoutDescription(const Result *owner) const {
	return qs(_media.c_messageMediaInvoice().vdescription());
}

SendWidget::SendWidget(
	not_null<Main::Session*> session,
	const MTPDbotInlineMessageWidget &data)
: SendDataCommon(session)
, _caption{
	qs(data.vmessage()),
	Api::EntitiesFromMTP(session, data.ventities().value_or_empty()),
}
, _invertMedia(data.is_invert_media()) {
	using Flag = MTPDmessageMediaWidget::Flag;
	_media = MTP_messageMediaWidget(
		MTP_flags((data.vpublic_data() ? Flag::f_public_data : Flag(0))
			| (data.vchat_data() ? Flag::f_chat_data : Flag(0))
			| (data.vwidget_id() ? Flag::f_widget_id : Flag(0))),
		data.vwidth(),
		data.vheight(),
		data.vpayload(),
		MTP_bytes(data.vpublic_data().value_or_empty()),
		MTP_long(data.vpublic_data_hash().value_or_empty()),
		MTP_bytes(data.vchat_data().value_or_empty()),
		MTP_long(data.vwidget_id().value_or_empty()));
}

bool SendWidget::isValid() const {
	return true;
}

SendDataCommon::SentMessageFields SendWidget::getSentMessageFields() const {
	return { .text = _caption, .media = _media };
}

not_null<HistoryItem*> SendWidget::makeMessage(
		const Result *owner,
		not_null<History*> history,
		HistoryItemCommonFields &&fields) const {
	if (_invertMedia) {
		fields.flags |= MessageFlag::InvertMedia;
	}
	return SendDataCommon::makeMessage(owner, history, std::move(fields));
}

} // namespace internal
} // namespace InlineBots
