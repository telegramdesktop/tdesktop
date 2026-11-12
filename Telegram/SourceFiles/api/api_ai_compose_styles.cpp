/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_ai_compose_styles.h"

#include "api/api_compose_with_ai.h"
#include "apiwrap.h"
#include "data/data_peer.h"

namespace Api {
namespace {

[[nodiscard]] std::optional<Data::AiComposeStyleTone> ParseTone(
		const MTPInputAiComposeTone &tone) {
	using Result = std::optional<Data::AiComposeStyleTone>;
	return tone.match([](const MTPDinputAiComposeToneDefault &data) -> Result {
		return Data::AiComposeStyleTone{ .defaultType = qs(data.vtone()) };
	}, [](const MTPDinputAiComposeToneID &data) -> Result {
		return Data::AiComposeStyleTone{
			.id = data.vid().v,
			.accessHash = data.vaccess_hash().v,
		};
	}, [](const MTPDinputAiComposeToneSlug &data) -> Result {
		return Data::AiComposeStyleTone{ .slug = qs(data.vslug()) };
	}, [](const MTPDinputAiComposeToneSingleUse &) -> Result {
		LOG(("API Error: inputAiComposeToneSingleUse in ai_style."));
		return std::nullopt;
	});
}

[[nodiscard]] std::optional<Data::AiComposeStyle> ParseStyle(
		const MTPInputAiComposeStyle &style) {
	const auto &data = style.data();
	auto result = Data::AiComposeStyle{
		.toLang = qs(data.vto_lang().value_or_empty()),
		.emojify = data.is_emojify(),
		.proofread = data.is_proofread(),
	};
	if (const auto tone = data.vtone()) {
		result.tone = ParseTone(*tone);
	}
	if (result.empty()) {
		return std::nullopt;
	}
	return result;
}

[[nodiscard]] MTPInputAiComposeStyle SerializeStyle(
		const Data::AiComposeStyle &style) {
	using Flag = MTPDinputAiComposeStyle::Flag;
	const auto flags = (style.tone ? Flag::f_tone : Flag())
		| (style.toLang.isEmpty() ? Flag() : Flag::f_to_lang)
		| (style.emojify ? Flag::f_emojify : Flag())
		| (style.proofread ? Flag::f_proofread : Flag());
	return MTP_inputAiComposeStyle(
		MTP_flags(flags),
		ComposeWithAi::SerializeTone(ComposeWithAi::ToneFromStyle(style)),
		MTP_string(style.toLang));
}

} // namespace

AiComposeStyles::AiComposeStyles(not_null<ApiWrap*> api)
: _api(&api->instance()) {
}

void AiComposeStyles::apply(
		not_null<PeerData*> peer,
		const MTPDraftMessage *draft) {
	auto style = std::optional<Data::AiComposeStyle>();
	if (draft) {
		draft->match([&](const auto &data) {
			if (const auto served = data.vai_style()) {
				style = ParseStyle(*served);
			}
		});
	}
	set(peer, std::move(style));
}

std::optional<Data::AiComposeStyle> AiComposeStyles::lookup(
		not_null<PeerData*> peer) const {
	const auto i = _styles.find(peer);
	if (i == end(_styles)) {
		return std::nullopt;
	}
	return i->second;
}

rpl::producer<std::optional<Data::AiComposeStyle>> AiComposeStyles::value(
		not_null<PeerData*> peer) const {
	return rpl::single(peer) | rpl::then(
		updates() | rpl::filter(rpl::mappers::_1 == peer)
	) | rpl::map([=] {
		return lookup(peer);
	});
}

rpl::producer<not_null<PeerData*>> AiComposeStyles::updates() const {
	return _updates.events();
}

void AiComposeStyles::save(
		not_null<PeerData*> peer,
		std::optional<Data::AiComposeStyle> style,
		Fn<void(bool current)> done,
		Fn<void(const MTP::Error &error, bool current)> fail) {
	using Flag = MTPaicompose_setChatStyle::Flag;
	if (style && style->empty()) {
		style = std::nullopt;
	}
	const auto i = _saveRequests.find(peer);
	const auto after = (i != end(_saveRequests)) ? i->second : mtpRequestId();
	_saveRequests[peer] = _api.request(MTPaicompose_SetChatStyle(
		MTP_flags(style ? Flag::f_style : Flag()),
		peer->input(),
		style ? SerializeStyle(*style) : MTPInputAiComposeStyle()
	)).done([=](const MTPBool &, mtpRequestId requestId) {
		const auto current = finishSave(peer, requestId);
		if (current) {
			set(peer, style);
		}
		if (done) {
			done(current);
		}
	}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
		const auto current = finishSave(peer, requestId);
		if (fail) {
			fail(error, current);
		}
	}).afterRequest(after).send();
}

void AiComposeStyles::set(
		not_null<PeerData*> peer,
		std::optional<Data::AiComposeStyle> style) {
	const auto i = _styles.find(peer);
	if (!style) {
		if (i == end(_styles)) {
			return;
		}
		_styles.erase(i);
	} else if (i == end(_styles)) {
		_styles.emplace(peer, std::move(*style));
	} else if (i->second == *style) {
		return;
	} else {
		i->second = std::move(*style);
	}
	_updates.fire_copy(peer);
}

bool AiComposeStyles::finishSave(
		not_null<PeerData*> peer,
		mtpRequestId requestId) {
	const auto i = _saveRequests.find(peer);
	if (i == end(_saveRequests) || i->second != requestId) {
		return false;
	}
	_saveRequests.erase(i);
	return true;
}

} // namespace Api
