/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "chat_helpers/sticker_pack_undo.h"

#include "apiwrap.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/stickers/data_stickers.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "window/window_session_controller.h"
#include "window/window_undo_toast.h"

namespace ChatHelpers {
namespace {

using Type = Data::StickersType;
using Flag = Data::StickersSetFlag;
using Removal = Data::Stickers::Removal;
constexpr auto kPackUndoDuration = crl::time(2750);

struct Pack {
	uint64 id = 0;
	int index = 0;
};

struct Pending {
	std::vector<Pack> packs;
	rpl::event_stream<> empty;
};

[[nodiscard]] Data::StickersSetsOrder &InstalledOrder(
		Data::Stickers &stickers,
		Type type) {
	return (type == Type::Emoji)
		? stickers.emojiSetsOrderRef()
		: (type == Type::Masks)
		? stickers.maskSetsOrderRef()
		: stickers.setsOrderRef();
}

void RestorePacks(
		Data::Stickers &stickers,
		Type type,
		const std::vector<Pack> &packs) {
	auto &order = InstalledOrder(stickers, type);
	for (const auto &[id, index] : packs) {
		const auto i = stickers.sets().find(id);
		if (i == stickers.sets().end()
			|| (i->second->flags & (Flag::Installed | Flag::Archived))) {
			continue;
		}
		i->second->flags |= Flag::Installed;
		if (index >= 0 && !order.contains(id)) {
			order.insert(std::min(index, int(order.size())), id);
		}
	}
	stickers.notifyUpdated(type);
}

void CommitRemoval(
		not_null<Main::Session*> session,
		Type type,
		const std::vector<Pack> &packs,
		bool archive) {
	const auto stickers = &session->data().stickers();
	auto inputs = QVector<MTPInputStickerSet>();
	auto ids = Data::StickersSetsOrder();
	for (const auto &[id, index] : packs) {
		const auto i = stickers->sets().find(id);
		if (i != stickers->sets().end()
			&& !(i->second->flags & (Flag::Installed | Flag::Archived))) {
			inputs.push_back(i->second->mtpInput());
			ids.push_back(id);
		}
	}
	if (inputs.empty()) {
		return;
	}
	const auto done = [=] {
		auto removed = Data::StickersSetsOrder();
		for (const auto id : ids) {
			const auto i = stickers->sets().find(id);
			if (i == stickers->sets().end()
				|| (i->second->flags & Flag::Installed)) {
				continue;
			}
			if (archive) {
				i->second->flags |= Flag::Installed;
			}
			removed.push_back(id);
		}
		stickers->removeFromInstalled(
			type,
			removed,
			archive ? Removal::Archive : Removal::Uninstall);
	};
	const auto fail = [=](const MTP::Error &error) {
		RestorePacks(*stickers, type, packs);
		if (!session->windows().empty()) {
			const auto window = session->tryResolveWindow();
			MTP::ShowErrorFallback(window->uiShow(), error);
		}
	};
	const auto result = [=](const MTPBool &success) {
		if (mtpIsTrue(success)) {
			done();
		} else {
			RestorePacks(*stickers, type, packs);
		}
	};
	const auto api = &session->api();
	if (inputs.size() > 1) {
		using Toggle = MTPmessages_ToggleStickerSets::Flag;
		auto request = MTPmessages_ToggleStickerSets(
			MTP_flags(archive ? Toggle::f_archive : Toggle::f_uninstall),
			MTP_vector(std::move(inputs)));
		api->request(std::move(request)).done(result).fail(fail).send();
	} else if (!archive) {
		auto request = MTPmessages_UninstallStickerSet(inputs.front());
		api->request(std::move(request)).done(result).fail(fail).send();
	} else {
		auto request = MTPmessages_InstallStickerSet(
			inputs.front(),
			MTP_boolTrue());
		api->request(
			std::move(request)
		).done([=](const MTPmessages_StickerSetInstallResult &result) {
			done();
			using Archive = MTPDmessages_stickerSetInstallResultArchive;
			result.match([&](const Archive &data) {
				stickers->applyArchivedResult(data);
			}, [](const MTPDmessages_stickerSetInstallResultSuccess &) {
			});
		}).fail(fail).send();
	}
}

} // namespace

void RemoveStickerPacksWithUndo(
		not_null<Main::Session*> session,
		const QList<uint64> &ids,
		bool archive) {
	auto &stickers = session->data().stickers();
	const auto &sets = stickers.sets();
	const auto eligible = [&](uint64 id) {
		const auto i = sets.find(id);
		return i != end(sets)
			&& (i->second->flags & Flag::Installed)
			&& !(i->second->flags & (Flag::Special | Flag::Archived));
	};
	const auto first = ranges::find_if(ids, eligible);
	if (first == ids.end()) {
		return;
	}
	const auto set = sets.find(*first)->second.get();
	const auto type = set->type();
	const auto title = set->title;
	auto &order = InstalledOrder(stickers, type);
	const auto pending = std::make_shared<Pending>();
	auto &packs = pending->packs;
	for (const auto id : ids) {
		if (!eligible(id)) {
			continue;
		}
		const auto pack = sets.find(id)->second.get();
		if (pack->type() != type) {
			continue;
		}
		packs.push_back({ id, int(order.indexOf(id)) });
		pack->flags &= ~Flag::Installed;
	}
	ranges::sort(packs, ranges::less(), &Pack::index);
	for (const auto &pack : packs) {
		order.removeOne(pack.id);
		const auto undo = [=, &stickers] {
			auto &left = pending->packs;
			const auto i = ranges::find(left, pack.id, &Pack::id);
			const auto earlier = ranges::count_if(
				begin(left),
				i,
				[](const Pack &pack) { return pack.index >= 0; });
			const auto position = pack.index - int(earlier);
			left.erase(i);
			RestorePacks(stickers, type, { { pack.id, position } });
			if (left.empty()) {
				pending->empty.fire({});
			}
		};
		stickers.setRemovalUndo(pack.id, undo);
	}
	const auto take = [=, &stickers] {
		for (const auto &pack : pending->packs) {
			stickers.setRemovalUndo(pack.id, nullptr);
		}
		return base::take(pending->packs);
	};
	const auto single = archive
		? tr::lng_undo_pack_archived
		: tr::lng_undo_pack_removed;
	const auto many = archive
		? tr::lng_undo_packs_archived
		: tr::lng_undo_packs_removed;
	auto action = Window::UndoAction{
		.text = (packs.size() == 1)
			? single(tr::now, lt_name, tr::marked(title), tr::rich)
			: many(tr::now, lt_count, packs.size(), tr::marked),
		.commit = [=] { CommitRemoval(session, type, take(), archive); },
		.undo = [=, &stickers] { RestorePacks(stickers, type, take()); },
		.duration = kPackUndoDuration,
		.dismissRequests = pending->empty.events(),
	};
	stickers.notifyUpdated(type);
	const auto window = session->windows().empty()
		? nullptr
		: session->tryResolveWindow();
	Window::ShowUndoToast(
		session,
		std::move(action),
		window ? window->uiShow()->toastParent().get() : nullptr);
}

} // namespace ChatHelpers
