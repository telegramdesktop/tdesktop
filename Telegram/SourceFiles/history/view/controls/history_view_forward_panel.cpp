/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_forward_panel.h"

#include "apiwrap.h"
#include "boxes/peer_list_controllers.h"
#include "core/ui_integration.h"
#include "data/data_changes.h"
#include "data/data_forum_topic.h"
#include "data/data_media_types.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/view/history_view_item_preview.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "iv/editor/iv_editor_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/effects/spoiler_mess.h"
#include "ui/text/text_options.h"
#include "ui/text/text_utilities.h"
#include "ui/power_saving.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"

#include <QtGui/QPainter>

namespace HistoryView::Controls {
namespace {

constexpr auto kUnknownVersion = -1;
constexpr auto kNameWithCaptionsVersion = -2;
constexpr auto kNameNoCaptionsVersion = -3;

} // namespace

ForwardPanel::ForwardPanel(Fn<void()> repaint)
: _repaint(std::move(repaint)) {
}

void ForwardPanel::update(
		Data::Thread *to,
		Data::ResolvedForwardDraft draft) {
	if (_to == to
		&& _data.items == draft.items
		&& _data.options == draft.options) {
		return;
	}
	_dataLifetime.destroy();
	_data = std::move(draft);
	_to = to;
	if (!empty()) {
		Assert(to != nullptr);

		_data.items.front()->history()->owner().itemRemoved(
		) | rpl::on_next([=](not_null<const HistoryItem*> item) {
			itemRemoved(item);
		}, _dataLifetime);

		if (const auto topic = _to->asTopic()) {
			topic->destroyed(
			) | rpl::on_next([=] {
				update(nullptr, {});
			}, _dataLifetime);
		} else if (const auto sublist = _to->asSublist()) {
			sublist->destroyed(
			) | rpl::on_next([=] {
				update(nullptr, {});
			}, _dataLifetime);
		}

		updateTexts();
	}
	_itemsUpdated.fire({});
}

rpl::producer<> ForwardPanel::itemsUpdated() const {
	return _itemsUpdated.events();
}

void ForwardPanel::checkTexts() {
	if (empty()) {
		return;
	}
	const auto keepNames = (_data.options
		== Data::ForwardOptions::PreserveInfo);
	const auto keepCaptions = (_data.options
		!= Data::ForwardOptions::NoNamesAndCaptions);
	auto version = keepNames
		? 0
		: keepCaptions
		? kNameWithCaptionsVersion
		: kNameNoCaptionsVersion;
	if (keepNames) {
		for (const auto &item : _data.items) {
			if (const auto from = item->originalSender()) {
				version += from->nameVersion();
			} else if (item->originalHiddenSenderInfo()) {
				++version;
			} else {
				Unexpected("Corrupt forwarded information in message.");
			}
		}
	}
	if (_nameVersion != version) {
		_nameVersion = version;
		updateTexts();
	}
}

void ForwardPanel::updateTexts() {
	const auto repainter = gsl::finally([&] {
		_repaint();
	});
	if (empty()) {
		_from.clear();
		_text.clear();
		return;
	}
	QString from;
	TextWithEntities text;
	const auto keepNames = (_data.options
		== Data::ForwardOptions::PreserveInfo);
	const auto keepCaptions = (_data.options
		!= Data::ForwardOptions::NoNamesAndCaptions);
	if (const auto count = int(_data.items.size())) {
		auto insertedPeers = base::flat_set<not_null<PeerData*>>();
		auto insertedNames = base::flat_set<QString>();
		auto fullname = QString();
		auto names = std::vector<QString>();
		names.reserve(_data.items.size());
		for (const auto &item : _data.items) {
			if (const auto from = item->originalSender()) {
				if (!insertedPeers.contains(from)) {
					insertedPeers.emplace(from);
					names.push_back(from->shortName());
					fullname = from->name();
				}
			} else if (const auto info = item->originalHiddenSenderInfo()) {
				if (!insertedNames.contains(info->name)) {
					insertedNames.emplace(info->name);
					names.push_back(info->firstName);
					fullname = info->name;
				}
			} else {
				Unexpected("Corrupt forwarded information in message.");
			}
		}
		if (!keepNames || HasOnlyDroppedForwardedInfo(_data.items)) {
			from = tr::lng_forward_sender_names_removed(tr::now);
		} else if (names.size() > 2) {
			from = tr::lng_forwarding_from(
				tr::now,
				lt_count,
				names.size() - 1,
				lt_user,
				names[0]);
		} else if (names.size() < 2) {
			from = fullname;
		} else {
			from = tr::lng_forwarding_from_two(
				tr::now,
				lt_user,
				names[0],
				lt_second_user,
				names[1]);
		}

		if (count < 2) {
			const auto item = _data.items.front();
			text = item->toPreview({
				.hideSender = true,
				.hideCaption = !keepCaptions,
				.generateImages = false,
				.ignoreGroup = true,
			}).text;
			if (item->computeDropForwardedInfo() || !keepNames) {
				text = DropDisallowedCustomEmoji(_to->peer(), std::move(text));
			}
		} else {
			text = Ui::Text::Colorized(
				tr::lng_forward_messages(tr::now, lt_count, count));
		}
	}
	_from.setText(st::msgNameStyle, from, Ui::NameTextOptions());
	const auto context = Core::TextContext({
		.session = &_to->session(),
		.repaint = _repaint,
	});
	_text.setMarkedText(
		st::defaultTextStyle,
		text,
		Ui::DialogTextOptions(),
		context);
}

void ForwardPanel::refreshTexts() {
	_nameVersion = kUnknownVersion;
	checkTexts();
}

void ForwardPanel::itemRemoved(not_null<const HistoryItem*> item) {
	const auto i = ranges::find(_data.items, item);
	if (i != end(_data.items)) {
		_data.items.erase(i);
		refreshTexts();
		_itemsUpdated.fire({});
	}
}

const Data::ResolvedForwardDraft &ForwardPanel::draft() const {
	return _data;
}

const HistoryItemsList &ForwardPanel::items() const {
	return _data.items;
}

bool ForwardPanel::empty() const {
	return _data.items.empty();
}

void ForwardPanel::applyOptions(Data::ForwardOptions options) {
	if (_data.items.empty()) {
		return;
	}
	if (_to->peer()->isSecretChat()) {
		if (options == Data::ForwardOptions::PreserveInfo) {
			options = Data::ForwardOptions::NoSenderNames;
		}
	} else {
		options = NormalizeForwardOptions(
			&_to->session(),
			_data.items,
			options);
	}
	if (_data.options != options) {
		const auto topicRootId = _to->topicRootId();
		const auto monoforumPeerId = _to->monoforumPeerId();
		_data.options = options;
		_to->owningHistory()->setForwardDraft(topicRootId, monoforumPeerId, {
			.ids = _to->owner().itemsToIds(_data.items),
			.options = options,
		});
		_repaint();
	}
}

void ForwardPanel::editToNextOption() {
	using Options = Data::ForwardOptions;
	if (_data.items.empty()) {
		return;
	}
	const auto captionsCount = ItemsForwardCaptionsCount(_data.items);
	const auto now = NormalizeForwardOptions(
		&_to->session(),
		_data.items,
		_data.options);
	const auto next = (now == Options::PreserveInfo)
		? Options::NoSenderNames
		: ((now == Options::NoSenderNames) && captionsCount)
		? Options::NoNamesAndCaptions
		: Options::PreserveInfo;
	applyOptions(next);
}

void ForwardPanel::paint(
		QPainter &p,
		int x,
		int y,
		int available,
		int outerWidth,
		bool paused) const {
	if (empty()) {
		return;
	}
	const_cast<ForwardPanel*>(this)->checkTexts();
	const auto now = crl::now();
	const auto pausedSpoiler = paused || On(PowerSaving::kChatSpoiler);
	const auto firstItem = _data.items.front();
	const auto firstMedia = firstItem->media();
	const auto hasPreview = (_data.items.size() < 2)
		&& firstMedia
		&& firstMedia->hasReplyPreview()
		&& firstItem->computeUnavailableReason().isEmpty();
	const auto preview = hasPreview ? firstMedia->replyPreview() : nullptr;
	const auto spoiler = preview && firstMedia->hasSpoiler();
	if (!spoiler) {
		_spoiler = nullptr;
	} else if (!_spoiler) {
		_spoiler = std::make_unique<Ui::SpoilerAnimation>(_repaint);
	}
	if (preview) {
		auto to = QRect(
			x,
			y + (st::historyReplyHeight - st::historyReplyPreview) / 2,
			st::historyReplyPreview,
			st::historyReplyPreview);
		p.drawPixmap(to.x(), to.y(), preview->pixSingle(
			preview->size() / style::DevicePixelRatio(),
			{
				.options = Images::Option::RoundSmall,
				.outer = to.size(),
			}));
		if (_spoiler) {
			Ui::FillSpoilerRect(p, to, Ui::DefaultImageSpoiler().frame(
				_spoiler->index(now, pausedSpoiler)));
		}
		const auto skip = st::historyReplyPreview + st::msgReplyBarSkip;
		x += skip;
		available -= skip;
	}
	p.setPen(st::historyReplyNameFg);
	_from.draw(
		p,
		{
			.position = { x, y + st::msgReplyPadding.top() },
			.availableWidth = available,
			.paused = paused,
			.elisionLines = 1,
		});
	p.setPen(st::historyComposeAreaFg);
	_text.draw(p, {
		.position = QPoint(
			x,
			y + st::msgReplyPadding.top() + st::msgServiceNameFont->height),
		.availableWidth = available,
		.palette = &st::historyComposeAreaPalette,
		.spoiler = Ui::Text::DefaultSpoilerCache(),
		.now = now,
		.pausedEmoji = paused || On(PowerSaving::kEmojiChat),
		.pausedSpoiler = pausedSpoiler,
		.elisionLines = 1,
	});
}

void ClearDraftReplyTo(
		not_null<History*> history,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		FullMsgId equalTo) {
	const auto local = history->localDraft(topicRootId, monoforumPeerId);
	if (!local || (equalTo && local->reply.messageId != equalTo)) {
		return;
	}
	auto draft = *local;
	draft.reply = {
		.topicRootId = topicRootId,
		.monoforumPeerId = monoforumPeerId,
	};
	draft.suggest = SuggestOptions();
	if (Data::DraftIsNull(&draft)) {
		history->clearLocalDraft(topicRootId, monoforumPeerId);
	} else {
		history->setLocalDraft(
			std::make_unique<Data::Draft>(std::move(draft)));
	}
	const auto thread = history->threadFor(topicRootId, monoforumPeerId);
	if (thread) {
		history->session().api().saveDraftToCloudDelayed(thread);
	}
}

bool HasOnlyForcedForwardedInfo(const HistoryItemsList &list) {
	for (const auto &item : list) {
		if (const auto media = item->media()) {
			if (!media->forceForwardedInfo()) {
				return false;
			}
		} else {
			return false;
		}
	}
	return true;
}

bool HasOnlyDroppedForwardedInfo(const HistoryItemsList &list) {
	for (const auto &item : list) {
		if (item->isSavedMusicItem() || !item->computeDropForwardedInfo()) {
			return false;
		}
	}
	return true;
}

bool HasDropForwardedInfoSetting(const HistoryItemsList &list) {
	for (const auto &item : list) {
		if (!item->computeDropForwardedInfo()) {
			return true;
		}
	}
	return false;
}

bool HasRichPage(const HistoryItemsList &list) {
	for (const auto &item : list) {
		if (item->richPage()) {
			return true;
		}
	}
	return false;
}

bool CanHideForwardAuthor(
		not_null<Main::Session*> session,
		const HistoryItemsList &list) {
	if (list.empty()) {
		return true;
	}
	if (HasOnlyForcedForwardedInfo(list)) {
		return false;
	}
	if (!Iv::Editor::CanAuthorRichMessages(session) && HasRichPage(list)) {
		return false;
	}
	return session->premium() || !HasRichPage(list);
}

bool HideForwardAuthorPremiumRequired(
		not_null<Main::Session*> session,
		const HistoryItemsList &list) {
	return Iv::Editor::CanAuthorRichMessages(session)
		&& !list.empty()
		&& !session->premium()
		&& !HasOnlyForcedForwardedInfo(list)
		&& HasRichPage(list)
		&& HasDropForwardedInfoSetting(list);
}

Data::ForwardOptions NormalizeForwardOptions(
		not_null<Main::Session*> session,
		const HistoryItemsList &list,
		Data::ForwardOptions options) {
	return CanHideForwardAuthor(session, list)
		? options
		: Data::ForwardOptions::PreserveInfo;
}

} // namespace HistoryView::Controls
