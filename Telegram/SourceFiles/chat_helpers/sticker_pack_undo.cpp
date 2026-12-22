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
	const auto first = ids.empty() ? end(sets) : sets.find(ids.front());
	if (first == end(sets)) {
		return;
	}
	const auto type = first->second->type();
	const auto title = first->second->title;
	auto &order = InstalledOrder(stickers, type);
	auto packs = std::vector<Pack>();
	for (const auto id : ids) {
		const auto i = sets.find(id);
		if (i == end(sets)
			|| i->second->type() != type
			|| !(i->second->flags & Flag::Installed)
			|| (i->second->flags & (Flag::Special | Flag::Archived))) {
			continue;
		}
		packs.push_back({ id, int(order.indexOf(id)) });
		i->second->flags &= ~Flag::Installed;
	}
	if (packs.empty()) {
		return;
	}
	ranges::sort(packs, ranges::less(), &Pack::index);
	for (const auto &pack : packs) {
		order.removeOne(pack.id);
	}
	stickers.notifyUpdated(type);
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
		.commit = [=] { CommitRemoval(session, type, packs, archive); },
		.undo = [=, &stickers] { RestorePacks(stickers, type, packs); },
		.duration = kPackUndoDuration,
	};
	const auto window = session->tryResolveWindow();
	Window::ShowUndoToast(
		session,
		std::move(action),
		window ? window->uiShow()->toastParent().get() : nullptr);
}

} // namespace ChatHelpers
