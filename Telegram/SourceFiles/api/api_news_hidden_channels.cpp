/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_news_hidden_channels.h"

#include "api/api_news_feed.h"
#include "apiwrap.h"
#include "data/data_channel.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"

namespace Api {
namespace {

[[nodiscard]] ChannelData *ItemChannel(
		not_null<Main::Session*> session,
		const MTPfeed_HiddenChannel &item) {
	const auto peer = peerFromMTP(item.data().vpeer());
	return peerIsChannel(peer)
		? session->data().channel(peerToChannel(peer)).get()
		: nullptr;
}

[[nodiscard]] QVector<MTPInputChannel> MissingChannels(
		not_null<Main::Session*> session,
		const MTPfeed_HiddenChannels &result) {
	auto missing = QVector<MTPInputChannel>();
	for (const auto &item : result.data().vitems().v) {
		const auto channel = ItemChannel(session, item);
		if (channel && !channel->accessHash()) {
			missing.push_back(channel->inputChannel());
		}
	}
	return missing;
}

[[nodiscard]] NewsHiddenChannelsSlice ParseSlice(
		not_null<Main::Session*> session,
		const MTPfeed_HiddenChannels &result) {
	const auto &data = result.data();
	const auto &items = data.vitems().v;
	auto channels = std::vector<not_null<ChannelData*>>();
	channels.reserve(items.size());
	for (const auto &item : items) {
		const auto channel = ItemChannel(session, item);
		if (channel && channel->accessHash()) {
			channels.push_back(channel);
		}
	}
	return {
		.channels = std::move(channels),
		.nextOffset = qs(data.vnext_offset()),
		.total = data.vcount().v,
	};
}

} // namespace

mtpRequestId RequestNewsHiddenChannels(
		not_null<Main::Session*> session,
		const QString &query,
		const QString &offset,
		int limit,
		Fn<void(NewsHiddenChannelsSlice&&)> done,
		Fn<void()> fail) {
	using Flag = MTPfeed_getHiddenChannels::Flag;
	return session->api().request(MTPfeed_GetHiddenChannels(
		MTP_flags(query.isEmpty() ? Flag() : Flag::f_query),
		MTP_string(query),
		MTP_string(offset),
		MTP_int(limit)
	)).done([=](const MTPfeed_HiddenChannels &result) {
		session->data().processUsers(result.data().vusers());
		session->data().processChats(result.data().vchats());
		const auto deliver = [=] { done(ParseSlice(session, result)); };
		auto missing = MissingChannels(session, result);
		if (missing.isEmpty()) {
			deliver();
			return;
		}
		session->api().request(MTPchannels_GetChannels(
			MTP_vector<MTPInputChannel>(std::move(missing))
		)).done([=](const MTPmessages_Chats &chats) {
			chats.match([&](const auto &data) {
				session->data().processChats(data.vchats());
			});
			deliver();
		}).fail(deliver).send();
	}).fail([=](const MTP::Error &error) {
		CloseNewsOnError(session, error);
		if (fail) {
			fail();
		}
	}).send();
}

void SetNewsChannelHidden(
		std::shared_ptr<Main::SessionShow> show,
		not_null<ChannelData*> channel,
		bool hidden,
		Fn<void()> done) {
	const auto session = &channel->session();
	const auto failed = [=](const MTP::Error &error) {
		if (CloseNewsOnError(session, error)) {
			return;
		} else if (error.type() == u"HIDDEN_CHANNELS_LIMIT"_q) {
			show->showToast(tr::lng_news_hidden_channels_limit(tr::now));
		} else {
			MTP::ShowErrorFallback(show, error);
		}
	};
	session->api().request(MTPfeed_SetChannelHidden(
		channel->inputChannel(),
		MTP_bool(hidden)
	)).done([=](const MTPBool &result) {
		if (!mtpIsTrue(result)) {
			failed(MTP::Error::Local(
				u"CHANNEL_HIDDEN_FALSE"_q,
				u"feed.setChannelHidden returned false"_q));
		} else if (done) {
			done();
		}
	}).fail(failed).send();
}

} // namespace Api
