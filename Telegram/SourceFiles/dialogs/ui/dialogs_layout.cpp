/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/ui/dialogs_layout.h"

#include "base/options.h"
#include "core/ui_integration.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_channel.h"
#include "data/data_drafts.h"
#include "data/data_folder.h"
#include "data/data_forum_topic.h"
#include "data/data_peer_values.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "data/data_thread.h"
#include "data/data_user.h"
#include "dialogs/ui/dialogs_video_userpic.h"
#include "dialogs/dialogs_list.h"
#include "dialogs/dialogs_quick_action.h"
#include "dialogs/dialogs_three_state_icon.h"
#include "history/view/history_view_item_preview.h"
#include "history/view/history_view_send_action.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "history/history_unread_things.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_file_access.h"
#include "storage/localstorage.h"
#include "support/support_helper.h"
#include "ui/text/text_options.h"
#include "ui/text/text_utilities.h"
#include "ui/empty_userpic.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "ui/unread_badge.h"
#include "ui/unread_badge_paint.h"
#include "ui/unread_counter_format.h"

#include "styles/style_dialogs.h"
#include "styles/style_dialogs_layout.h"
#include "styles/style_widgets.h"
#include "styles/style_window.h"

namespace Dialogs::Ui {

const char kOptionDialogsMuteIcon[] = "dialogs-mute-icon";

namespace {

base::options::toggle DialogsMuteIcon({
	.id = kOptionDialogsMuteIcon,
	.name = "Mute icon in dialogs",
	.description = "Show a small mute icon next to the chat name "
		"for muted chats.",
});

const auto kPsaBadgePrefix = "cloud_lng_badge_psa_";

[[nodiscard]] bool ShowUserBotIcon(not_null<UserData*> user) {
	return user->isBot()
		&& !user->isSupport()
		&& !user->isRepliesChat()
		&& !user->isVerifyCodes();
}

[[nodiscard]] bool ShowSendActionInDialogs(Data::Thread *thread) {
	const auto history = thread ? thread->owningHistory().get() : nullptr;
	if (!history || thread->asSublist()) {
		return false;
	} else if (const auto user = history->peer->asUser()) {
		return !user->lastseen().isHidden();
	}
	return !history->peer->displayAsForum()
		&& !history->amMonoforumAdmin();
}

void PaintRowTopRight(
		QPainter &p,
		const QString &text,
		QRect &rectForName,
		const PaintContext &context,
		int precomputedWidth = -1) {
	const auto width = (precomputedWidth >= 0)
		? precomputedWidth
		: st::dialogsDateFont->width(text);
	rectForName.setWidth(rectForName.width() - width - st::dialogsDateSkip);
	p.setFont(st::dialogsDateFont);
	p.setPen(context.active
		? st::dialogsDateFgActive
		: context.selected
		? st::dialogsDateFgOver
		: st::dialogsDateFg);
	p.drawText(
		rectForName.left() + rectForName.width() + st::dialogsDateSkip,
		rectForName.top() + st::semiboldFont->height - st::normalFont->descent,
		text);
}

int PaintRightButtonImpl(QPainter &p, const PaintContext &context) {
	if (context.width < st::columnMinimalWidthLeft) {
		return 0;
	}
	if (const auto rightButton = context.rightButton) {
		Assert(rightButton->st != nullptr);

		const auto size = rightButton->bg.size() / style::DevicePixelRatio();
		const auto left = context.width
			- size.width()
			- rightButton->st->margin.right();
		const auto top = rightButton->st->margin.top();
		p.drawImage(
			left,
			top,
			context.active
				? rightButton->activeBg
				: context.selected
				? rightButton->selectedBg
				: rightButton->bg);
		if (rightButton->ripple) {
			rightButton->ripple->paint(
				p,
				left,
				top,
				size.width() - size.height() / 2,
				(context.active
					? &st::universalRippleAnimation.color->c
					: &rightButton->st->button.ripple.color->c));
			if (rightButton->ripple->empty()) {
				rightButton->ripple.reset();
			}
		}
		p.setPen(context.active
			? rightButton->st->button.textBg
			: context.selected
			? rightButton->st->button.textFgOver
			: rightButton->st->button.textFg);
		rightButton->text.draw(p, {
			.position = QPoint(
				left + size.height() / 2,
				top + rightButton->st->button.textTop),
			.outerWidth = size.width() - size.height() / 2,
			.availableWidth = size.width() - size.height() / 2,
			.elisionLines = 1,
		});
		return size.width() + st::dialogsUnreadPadding;
	}
	return 0;
}

int PaintBadges(
		QPainter &p,
		const PaintContext &context,
		BadgesState badgesState,
		int right,
		int top,
		bool displayPinnedIcon,
		int pinnedIconTop,
		bool narrow) {
	const auto paintIconBadge = [&](
			const style::ThreeStateIcon &icons,
			bool muted,
			UnreadBadgeSize sizeId) {
		if (narrow) {
			auto st = UnreadBadgeStyle();
			st.sizeId = sizeId;
			st.active = context.active;
			st.selected = context.selected;
			st.muted = muted;
			st.padding = 0;
			st.textTop = 0;
			const auto badge = PaintUnreadBadge(p, QString(), right, top, st);
			ThreeStateIcon(icons, st.active, st.selected).paintInCenter(
				p,
				badge);
			right -= badge.width() + st.padding + st::dialogsUnreadPadding;
			return;
		}
		const auto &icon = ThreeStateIcon(
			icons,
			context.active,
			context.selected);
		icon.paint(p, right - icon.width(), top, context.width);
		right -= icon.width() + st::dialogsUnreadPadding;
	};
	auto initial = right;
	auto painted = 0;
	if (badgesState.unread
		&& !badgesState.unreadCounter
		&& context.st->unreadMarkDiameter > 0) {
		const auto d = context.st->unreadMarkDiameter;
		auto st = UnreadBadgeStyle();
		auto hq = PainterHighQualityEnabler(p);
		const auto rect = QRect(
			right - st.size + (st.size - d) / 2,
			top + (st.size - d) / 2,
			d,
			d);
		p.setPen(Qt::NoPen);
		p.setBrush(badgesState.unreadMuted
			? (context.active
				? st::dialogsUnreadBgMutedActive
				: context.selected
				? st::dialogsUnreadBgMutedOver
				: st::dialogsUnreadBgMuted)
			: (context.active
				? st::dialogsUnreadBgActive
				: context.selected
				? st::dialogsUnreadBgOver
				: st::dialogsUnreadBg));
		p.drawEllipse(rect);
		right -= st.size + st.padding;
		++painted;
	} else if (badgesState.unread) {
		UnreadBadgeStyle st;
		st.active = context.active;
		st.selected = context.selected;
		st.muted = badgesState.unreadMuted;
		const auto counter = FormatUnreadCounter(
			badgesState.unreadCounter,
			badgesState.mention || badgesState.reaction || badgesState.poll,
			narrow);
		const auto badge = PaintUnreadBadge(p, counter, right, top, st);
		right -= badge.width() + st.padding;
		++painted;
	} else if (const auto used = PaintRightButton(p, context)) {
		return used - st::dialogsUnreadPadding;
	} else if (displayPinnedIcon) {
		const auto &icon = ThreeStateIcon(
			st::dialogsPinnedIcon,
			context.active,
			context.selected);
		icon.paint(p, right - icon.width(), pinnedIconTop, context.width);
		right -= icon.width() + st::dialogsUnreadPadding;
	}
	if ((!narrow || (painted < 2))
		&& (badgesState.mention || badgesState.reaction)) {
		const auto muted = badgesState.mention
			? badgesState.mentionMuted
			: badgesState.reactionMuted;
		paintIconBadge(
			badgesState.mention
				? (narrow
					? (muted
						? st::dialogsUnreadMentionBadgeMuted
						: st::dialogsUnreadMentionBadge)
					: (muted
						? st::dialogsUnreadMentionMuted
						: st::dialogsUnreadMention))
				: (narrow
					? (muted
						? st::dialogsUnreadReactionBadgeMuted
						: st::dialogsUnreadReactionBadge)
					: (muted
						? st::dialogsUnreadReactionMuted
						: st::dialogsUnreadReaction)),
			muted,
			badgesState.mention
				? UnreadBadgeSize::Dialogs
				: UnreadBadgeSize::ReactionInDialogs);
		++painted;
	}
	if ((!narrow || (painted < 2)) && badgesState.poll) {
		paintIconBadge(
			narrow
				? (badgesState.pollMuted
					? st::dialogsUnreadPollBadgeMuted
					: st::dialogsUnreadPollBadge)
				: (badgesState.pollMuted
					? st::dialogsUnreadPollMuted
					: st::dialogsUnreadPoll),
			badgesState.pollMuted,
			UnreadBadgeSize::PollInDialogs);
		++painted;
	}
	return (initial - right);
}

void PaintExpandedTopicsBar(QPainter &p, float64 progress) {
	auto hq = PainterHighQualityEnabler(p);
	const auto radius = st::roundRadiusLarge;
	const auto width = st::forumDialogRow.padding.left() / 2;
	p.setPen(Qt::NoPen);
	p.setBrush(st::dialogsBgActive);
	p.drawRoundedRect(
		QRectF(
			-3. * radius - width * (1. - progress),
			st::forumDialogRow.padding.top(),
			3. * radius + width,
			st::forumDialogRow.photoSize),
		radius,
		radius);
}

void PaintNarrowCounter(
		QPainter &p,
		const PaintContext &context,
		BadgesState badgesState) {
	const auto top = context.st->padding.top()
		+ context.st->photoSize
		- st::dialogsUnreadHeight;
	PaintBadges(
		p,
		context,
		badgesState,
		context.st->padding.left() + context.st->photoSize,
		top,
		false,
		0,
		true);
}

int PaintWideCounter(
		QPainter &p,
		const PaintContext &context,
		BadgesState badgesState,
		int texttop,
		int availableWidth,
		bool displayPinnedIcon) {
	const auto top = texttop
		+ st::dialogsTextFont->ascent
		- st::dialogsUnreadFont->ascent
		- (st::dialogsUnreadHeight - st::dialogsUnreadFont->height) / 2;
	const auto used = PaintBadges(
		p,
		context,
		badgesState,
		context.width - context.st->padding.right(),
		top,
		displayPinnedIcon,
		texttop,
		false);
	return availableWidth - used;
}

void PaintFolderEntryText(
		QPainter &p,
		not_null<Data::Folder*> folder,
		const PaintContext &context,
		QRect rect) {
	if (rect.isEmpty()) {
		return;
	}
	folder->validateListEntryCache();
	p.setFont(st::dialogsTextFont);
	p.setPen(context.active
		? st::dialogsTextFgActive
		: context.selected
		? st::dialogsTextFgOver
		: st::dialogsTextFg);
	folder->listEntryCache().draw(p, {
		.position = rect.topLeft(),
		.availableWidth = rect.width(),
		.palette = &(context.active
			? st::dialogsTextPaletteArchiveActive
			: context.selected
			? st::dialogsTextPaletteArchiveOver
			: st::dialogsTextPaletteArchive),
		.spoiler = Text::DefaultSpoilerCache(),
		.now = context.now,
		.pausedEmoji = context.paused || On(PowerSaving::kEmojiChat),
		.pausedSpoiler = context.paused || On(PowerSaving::kChatSpoiler),
		.elisionHeight = rect.height(),
	});
}

[[nodiscard]] Data::CommunityInfo *CommunityListInfo(History *history) {
	const auto channel = history ? history->peer->asChannel() : nullptr;
	const auto info = (channel && channel->isCommunity())
		? channel->communityInfo()
		: nullptr;
	return (info && !info->lastHistories().empty()) ? info : nullptr;
}

void PaintCommunityEntryText(
		QPainter &p,
		not_null<Data::CommunityInfo*> info,
		const PaintContext &context,
		QRect rect) {
	if (rect.isEmpty()) {
		return;
	}
	info->validateListEntryCache();
	p.setFont(st::dialogsTextFont);
	p.setPen(context.active
		? st::dialogsTextFgActive
		: context.selected
		? st::dialogsTextFgOver
		: st::dialogsTextFg);
	info->listEntryCache().draw(p, {
		.position = rect.topLeft(),
		.availableWidth = rect.width(),
		.palette = &(context.active
			? st::dialogsTextPaletteArchiveActive
			: context.selected
			? st::dialogsTextPaletteArchiveOver
			: st::dialogsTextPaletteArchive),
		.spoiler = Text::DefaultSpoilerCache(),
		.now = context.now,
		.pausedEmoji = context.paused || On(PowerSaving::kEmojiChat),
		.pausedSpoiler = context.paused || On(PowerSaving::kChatSpoiler),
		.elisionHeight = rect.height(),
	});
}

[[nodiscard]] bool PreviewInCanonicalTopic(
		not_null<const HistoryItem*> preview,
		const HistoryItem *canonical,
		bool forum) {
	if (preview.get() == canonical) {
		return true;
	} else if (!canonical || preview->isFakeHistoryItem()) {
		return false;
	}
	return forum
		? (preview->topicRootId() == canonical->topicRootId())
		: (preview->sublistPeerId() == canonical->sublistPeerId());
}

enum class Flag {
	SavedMessages    = 0x008,
	RepliesMessages  = 0x010,
	VerifyCodes      = 0x020,
	AllowUserOnline  = 0x040,
	TopicJumpRipple  = 0x080,
	HiddenAuthor     = 0x100,
	MyNotes          = 0x200,
	VoiceDraft       = 0x400,
};
inline constexpr bool is_flag_type(Flag) { return true; }

void PaintDialogDate(
		QPainter &p,
		not_null<const Entry*> entry,
		const FakeRow *fakeRow,
		TimeId date,
		QRect &rectForName,
		const PaintContext &context) {
	const auto resolved = fakeRow
		? fakeRow->dateText(date, context.now)
		: entry->chatListTimestampText(date, context.now);
	PaintRowTopRight(p, resolved.text, rectForName, context, resolved.width);
}

template <typename PaintItemCallback>
void PaintRow(
		QPainter &p,
		not_null<const BasicRow*> row,
		QRect geometry,
		not_null<Entry*> entry,
		VideoUserpic *videoUserpic,
		PeerData *from,
		PeerBadge &rowBadge,
		Fn<void()> customEmojiRepaint,
		const Text::String &rowName,
		const HiddenSenderInfo *hiddenSenderInfo,
		HistoryItem *item,
		const Data::Draft *draft,
		TimeId date,
		const PaintContext &context,
		const FakeRow *fakeRow,
		BadgesState badgesState,
		base::flags<Flag> flags,
		PaintItemCallback &&paintItemCallback) {
	const auto supportMode = entry->session().supportMode();
	if (supportMode) {
		draft = nullptr;
	}
	const auto voiceDraft = !supportMode && (flags & Flag::VoiceDraft);
	const auto hasDraft = draft || voiceDraft;

	const auto history = entry->asHistory();
	const auto thread = entry->asThread();
	const auto sublist = entry->asSublist();

	auto bg = context.active
		? st::dialogsBgActive
		: context.selected
		? st::dialogsBgOver
		: context.currentBg;
	auto swipeTranslation = 0.;
	auto swipeMirrored = false;
	if (history
		&& context.quickActionContext
		&& !context.quickActionContext->ripple
		&& (history->peer->id.value
			== context.quickActionContext->data.msgBareId)) {
		swipeTranslation = context.quickActionContext->data.exactTranslation
			* -2;
		swipeMirrored = !context.quickActionContext->data.inverted;
	}
	if (swipeTranslation) {
		p.translate(swipeMirrored ? swipeTranslation : -swipeTranslation, 0);
	}
	p.fillRect(geometry, bg);
	if (!(flags & Flag::TopicJumpRipple)) {
		auto ripple = context.active
			? st::dialogsRippleBgActive
			: st::dialogsRippleBg;
		row->paintRipple(p, 0, 0, context.width, &ripple->c);
	}

	if (flags & Flag::SavedMessages) {
		EmptyUserpic::PaintSavedMessages(
			p,
			context.st->padding.left(),
			context.st->padding.top(),
			context.width,
			context.st->photoSize);
	} else if (flags & Flag::RepliesMessages) {
		EmptyUserpic::PaintRepliesMessages(
			p,
			context.st->padding.left(),
			context.st->padding.top(),
			context.width,
			context.st->photoSize);
	} else if (flags & Flag::HiddenAuthor) {
		EmptyUserpic::PaintHiddenAuthor(
			p,
			context.st->padding.left(),
			context.st->padding.top(),
			context.width,
			context.st->photoSize);
	} else if (flags & Flag::MyNotes) {
		EmptyUserpic::PaintMyNotes(
			p,
			context.st->padding.left(),
			context.st->padding.top(),
			context.width,
			context.st->photoSize);
	} else if (!from && hiddenSenderInfo) {
		hiddenSenderInfo->emptyUserpic.paintCircle(
			p,
			context.st->padding.left(),
			context.st->padding.top(),
			context.width,
			context.st->photoSize);
	} else if (!(flags & Flag::AllowUserOnline)) {
		PaintUserpic(
			p,
			entry,
			from,
			videoUserpic,
			row->userpicView(),
			context);
	} else {
		row->paintUserpic(
			p,
			entry,
			from,
			videoUserpic,
			context,
			(context.narrow
				&& !badgesState.empty()
				&& !hasDraft
				&& item
				&& !item->isEmpty()));
	}

	const auto nameleft = context.st->nameLeft;
	if (context.topicsExpanded > 0.) {
		PaintExpandedTopicsBar(p, context.topicsExpanded);
	}
	if (context.narrow) {
		if (!hasDraft && item && !item->isEmpty()) {
			PaintNarrowCounter(p, context, badgesState);
		}
		return;
	}

	auto namewidth = context.width - nameleft - context.st->padding.right();
	auto rectForName = QRect(
		nameleft,
		context.st->nameTop,
		namewidth,
		st::semiboldFont->height);

	const auto promoted = (history && history->useTopPromotion())
		&& !context.search;
	const auto hintDateShown = !fakeRow
		&& !promoted
		&& history
		&& history->topMessageHintDate();
	const auto verifyInfo = (from
		&& (!from->isSelf()
			|| (!(flags & Flag::SavedMessages) && !(flags & Flag::MyNotes))))
		? from->botVerifyDetails()
		: nullptr;
	if (promoted) {
		const auto type = history->topPromotionType();
		const auto custom = type.isEmpty()
			? QString()
			: Lang::GetNonDefaultValue(kPsaBadgePrefix + type.toUtf8());
		const auto text = type.isEmpty()
			? tr::lng_proxy_sponsor(tr::now)
			: custom.isEmpty()
			? tr::lng_badge_psa_default(tr::now)
			: custom;
		PaintRowTopRight(p, text, rectForName, context);
	} else if (verifyInfo) {
		if (!rowBadge.ready(verifyInfo)) {
			rowBadge.set(
				verifyInfo,
				from->owner().customEmojiManager().factory(
					Data::CustomEmojiSizeTag::Isolated),
				customEmojiRepaint);
		}
		const auto &st = Ui::VerifiedStyle(context);
		const auto position = rectForName.topLeft();
		const auto skip = rowBadge.drawVerified(p, position, st);
		rectForName.setLeft(position.x() + skip + st::dialogsChatTypeSkip);
	} else if (from) {
		const auto skip = PaintChatTypeIcon(
			p,
			from,
			rectForName.topLeft(),
			context.width,
			context.active,
			context.selected);
		rectForName.setLeft(rectForName.left() + skip);
	}
	auto texttop = context.st->textTop;
	if (const auto folder = entry->asFolder()) {
		const auto availableWidth = PaintWideCounter(
			p,
			context,
			badgesState,
			texttop,
			namewidth,
			false);
		const auto rect = QRect(
			nameleft,
			texttop,
			availableWidth,
			st::dialogsTextFont->height);
		PaintFolderEntryText(p, folder, context, rect);
	} else if (const auto info = CommunityListInfo(history)) {
		// Unlike the Archive folder (fixed on top), a collapsed community is
		// a movable pinned entry, so it shows the pinned icon when pinned and
		// without an unread counter, exactly like an ordinary chat.
		const auto displayPinnedIcon = entry->isPinnedDialog(context.filter)
			&& (context.filter || !entry->fixedOnTopIndex());
		const auto availableWidth = PaintWideCounter(
			p,
			context,
			badgesState,
			texttop,
			namewidth,
			displayPinnedIcon);
		const auto rect = QRect(
			nameleft,
			texttop,
			availableWidth,
			st::dialogsTextFont->height);
		PaintCommunityEntryText(p, info, context, rect);
	} else if (promoted && !history->topPromotionMessage().isEmpty()) {
		auto availableWidth = namewidth;
		p.setFont(st::dialogsTextFont);
		if (history->cloudDraftTextCache().isEmpty()) {
			history->cloudDraftTextCache().setText(
				st::dialogsTextStyle,
				history->topPromotionMessage(),
				DialogTextOptions());
		}
		p.setPen(context.active
			? st::dialogsTextFgActive
			: context.selected
			? st::dialogsTextFgOver
			: st::dialogsTextFg);
		history->cloudDraftTextCache().draw(p, {
			.position = { nameleft, texttop },
			.availableWidth = availableWidth,
			.spoiler = Text::DefaultSpoilerCache(),
			.now = context.now,
			.pausedEmoji = context.paused || On(PowerSaving::kEmojiChat),
			.pausedSpoiler = context.paused || On(PowerSaving::kChatSpoiler),
			.elisionLines = 1,
		});
	} else if (hasDraft
		|| (supportMode
			&& entry->session().supportHelper().isOccupiedBySomeone(history))) {
		if (!promoted) {
			PaintDialogDate(p, entry, fakeRow, date, rectForName, context);
		}

		auto availableWidth = namewidth;
		if (const auto used = PaintRightButton(p, context)) {
			availableWidth -= used;
		} else if (entry->isPinnedDialog(context.filter)
			&& (context.filter || !entry->fixedOnTopIndex())) {
			auto &icon = ThreeStateIcon(
				st::dialogsPinnedIcon,
				context.active,
				context.selected);
			icon.paint(
				p,
				context.width - context.st->padding.right() - icon.width(),
				texttop,
				context.width);
			availableWidth -= icon.width() + st::dialogsUnreadPadding;
		}

		p.setFont(st::dialogsTextFont);
		auto &color = context.active
			? st::dialogsTextFgServiceActive
			: context.selected
			? st::dialogsTextFgServiceOver
			: st::dialogsTextFgService;
		if (!ShowSendActionInDialogs(thread)
			|| !thread->sendActionPainter()->paint(
				p,
				nameleft,
				texttop,
				availableWidth,
				context.width,
				color,
				context.now)) {
			auto &cache = thread->cloudDraftTextCache();
			if (cache.isEmpty()) {
				using namespace TextUtilities;
				auto draftWrapped = Text::Colorized(
					tr::lng_dialogs_text_from_wrapped(
						tr::now,
						lt_from,
						tr::lng_from_draft(tr::now)));
				auto draftText = supportMode
					? Text::Colorized(
						Support::ChatOccupiedString(history))
					: tr::lng_dialogs_text_with_from(
						tr::now,
						lt_from_part,
						std::move(draftWrapped),
						lt_message,
						(voiceDraft
							? TextWithEntities::Simple(
								tr::lng_in_dlg_audio(tr::now))
							: draft->hasRichMessage()
							? DialogsPreviewText(draft->richMessageSummary)
							: DialogsPreviewText({
								.text = draft->textWithTags.text,
								.entities = ConvertTextTagsToEntities(
									draft->textWithTags.tags),
							})),
						tr::marked);
				if (draft && draft->reply) {
					draftText = Ui::Text::Colorized(
						Ui::Text::IconEmoji(&st::dialogsMiniReplyIcon)
					).append(std::move(draftText));
				}
				const auto context = Core::TextContext({
					.session = &thread->session(),
					.repaint = customEmojiRepaint,
				});
				cache.setMarkedText(
					st::dialogsTextStyle,
					std::move(draftText),
					DialogTextOptions(),
					context);
			}
			p.setPen(context.active
				? st::dialogsTextFgActive
				: context.selected
				? st::dialogsTextFgOver
				: st::dialogsTextFg);
			cache.draw(p, {
				.position = { nameleft, texttop },
				.availableWidth = availableWidth,
				.palette = &(supportMode
					? (context.active
						? st::dialogsTextPaletteTakenActive
						: context.selected
						? st::dialogsTextPaletteTakenOver
						: st::dialogsTextPaletteTaken)
					: (context.active
						? st::dialogsTextPaletteDraftActive
						: context.selected
						? st::dialogsTextPaletteDraftOver
						: st::dialogsTextPaletteDraft)),
				.spoiler = Text::DefaultSpoilerCache(),
				.now = context.now,
				.pausedEmoji = context.paused || On(PowerSaving::kEmojiChat),
				.pausedSpoiler = context.paused || On(PowerSaving::kChatSpoiler),
				.elisionLines = 1,
			});
		}
	} else if (!item) {
		if (hintDateShown) {
			PaintDialogDate(p, entry, fakeRow, date, rectForName, context);
		}

		auto availableWidth = namewidth;
		if (const auto used = PaintRightButton(p, context)) {
			availableWidth -= used;
		} else if (entry->isPinnedDialog(context.filter)
			&& (context.filter || !entry->fixedOnTopIndex())) {
			auto &icon = ThreeStateIcon(
				st::dialogsPinnedIcon,
				context.active,
				context.selected);
			icon.paint(p, context.width - context.st->padding.right() - icon.width(), texttop, context.width);
			availableWidth -= icon.width() + st::dialogsUnreadPadding;
		}

		auto &color = context.active
			? st::dialogsTextFgServiceActive
			: context.selected
			? st::dialogsTextFgServiceOver
			: st::dialogsTextFgService;
		p.setFont(st::dialogsTextFont);
		if (!ShowSendActionInDialogs(thread)
			|| !thread->sendActionPainter()->paint(
				p,
				nameleft,
				texttop,
				availableWidth,
				context.width,
				color,
				context.now)) {
			if (context.insideCommunity && !entry->chatListMessageKnown()) {
				p.setPen(color);
				Ui::DrawTextLeft(
					p,
					nameleft,
					texttop,
					context.width,
					tr::lng_community_chat_loading(tr::now));
			}
			if (const auto secretChat = history
				? history->peer->asSecretChat()
				: nullptr) {
				auto &view = history->lastItemDialogsView();
				view.prepare(secretChat, customEmojiRepaint);
				const auto rect = QRect(
					nameleft,
					texttop,
					availableWidth,
					st::dialogsTextFont->height);
				view.paint(p, rect, context);
			}
		}
	} else if (!item->isEmpty()) {
		if ((thread || sublist) && !promoted) {
			PaintDialogDate(p, entry, fakeRow, date, rectForName, context);
		}

		paintItemCallback(nameleft, namewidth);
	} else {
		if (hintDateShown) {
			PaintDialogDate(p, entry, fakeRow, date, rectForName, context);
		}
		if (entry->isPinnedDialog(context.filter)
			&& (context.filter || !entry->fixedOnTopIndex())) {
			auto &icon = ThreeStateIcon(
				st::dialogsPinnedIcon,
				context.active,
				context.selected);
			icon.paint(
				p,
				context.width - context.st->padding.right() - icon.width(),
				texttop,
				context.width);
		}
	}
	const auto sendStateIcon = [&]() -> const style::icon* {
		if (!thread) {
			return nullptr;
		} else if (const auto topic = thread->asTopic()
			; !context.search && topic && topic->closed()) {
			return &ThreeStateIcon(
				st::dialogsLockIcon,
				context.active,
				context.selected);
		} else if (hasDraft) {
			if (draft && draft->saveRequestId) {
				return &ThreeStateIcon(
					st::dialogsSendingIcon,
					context.active,
					context.selected);
			}
		} else if (item && !item->isEmpty() && item->needCheck()) {
			if (!item->isSending() && !item->hasFailed()) {
				const auto unread = (history && !fakeRow)
					? history->chatListPreviewMessageUnread(item)
					: item->unread(thread);
				if (unread) {
					return &ThreeStateIcon(
						st::dialogsSentIcon,
						context.active,
						context.selected);
				}
				return &ThreeStateIcon(
					st::dialogsReceivedIcon,
					context.active,
					context.selected);
			}
			return &ThreeStateIcon(
				st::dialogsSendingIcon,
				context.active,
				context.selected);
		}
		return nullptr;
	}();
	if (sendStateIcon) {
		rectForName.setWidth(rectForName.width() - st::dialogsSendStateSkip);
		sendStateIcon->paint(p, rectForName.topLeft() + QPoint(rectForName.width(), 0), context.width);
	}

	p.setFont(st::semiboldFont);
	const auto paintPeerBadge = [&](int rowNameWidth) {
		const auto badgeWidth = rowBadge.drawGetWidth(p, {
			.peer = from,
			.rectForName = rectForName,
			.nameWidth = rowNameWidth,
			.outerWidth = context.width,
			.verified = (context.active
				? &st::dialogsVerifiedIconActive
				: context.selected
				? &st::dialogsVerifiedIconOver
				: &st::dialogsVerifiedIcon),
			.premium = &ThreeStateIcon(
				st::dialogsPremiumIcon,
				context.active,
				context.selected),
			.scam = (context.active
				? &st::dialogsScamFgActive
				: context.selected
				? &st::dialogsScamFgOver
				: &st::dialogsScamFg),
			.direct = (context.active
				? &st::dialogsDraftFgActive
				: context.selected
				? &st::windowSubTextFgOver
				: &st::windowSubTextFg),
			.premiumFg = (context.active
				? &st::dialogsVerifiedIconBgActive
				: context.selected
				? &st::dialogsVerifiedIconBgOver
				: &st::dialogsVerifiedIconBg),
			.customEmojiRepaint = customEmojiRepaint,
			.now = context.now,
			.paused = context.paused,
			.spam = (history && history->peer->isSpamMarked()),
		});
		rectForName.setWidth(rectForName.width() - badgeWidth);
	};
	if (flags
		& (Flag::SavedMessages
			| Flag::RepliesMessages
			| Flag::VerifyCodes
			| Flag::HiddenAuthor
			| Flag::MyNotes)) {
		auto text = (flags & Flag::SavedMessages)
			? tr::lng_saved_messages(tr::now)
			: (flags & Flag::RepliesMessages)
			? tr::lng_replies_messages(tr::now)
			: (flags & Flag::VerifyCodes)
			? tr::lng_verification_codes(tr::now)
			: (flags & Flag::MyNotes)
			? tr::lng_my_notes(tr::now)
			: tr::lng_hidden_author_messages(tr::now);
		const auto textWidth = st::semiboldFont->width(text);
		if (!context.search && (flags & Flag::VerifyCodes)) {
			paintPeerBadge(textWidth);
		}
		if (textWidth > rectForName.width()) {
			text = st::semiboldFont->elided(text, rectForName.width());
		}
		p.setPen(context.active
			? st::dialogsNameFgActive
			: context.selected
			? st::dialogsNameFgOver
			: st::dialogsNameFg);
		Ui::DrawTextLeft(
			p,
			rectForName.left(),
			rectForName.top(),
			context.width,
			text);
	} else if (from) {
		const auto drawMuteIcon = DialogsMuteIcon.value()
			&& thread
			&& thread->muted();
		if (drawMuteIcon) {
			const auto &muteIcon = ThreeStateIcon(
				st::dialogsMuteIcon,
				context.active,
				context.selected);
			rectForName.setWidth(
				rectForName.width()
					- muteIcon.width()
					- st::dialogsMuteIconSkip);
		}
		auto badgeWidth = 0;
		if ((history || sublist) && !context.search) {
			const auto widthBefore = rectForName.width();
			paintPeerBadge(rowName.maxWidth());
			badgeWidth = widthBefore - rectForName.width();
		}
		p.setPen(context.active
			? st::dialogsNameFgActive
			: from->isSecretChat()
			? st::secretChatFg
			: context.selected
			? st::dialogsNameFgOver
			: st::dialogsNameFg);
		rowName.draw(p, {
			.position = rectForName.topLeft(),
			.availableWidth = rectForName.width(),
			.elisionLines = 1,
		});
		if (drawMuteIcon) {
			const auto &muteIcon = ThreeStateIcon(
				st::dialogsMuteIcon,
				context.active,
				context.selected);
			const auto nameW = std::min(
				rowName.maxWidth(),
				rectForName.width());
			const auto muteLeft = rectForName.left()
				+ nameW
				+ badgeWidth
				+ st::dialogsMuteIconSkip;
			const auto muteTop = rectForName.top()
				+ (st::semiboldFont->height - muteIcon.height()) / 2;
			muteIcon.paint(p, muteLeft, muteTop, context.width);
		}
	} else if (hiddenSenderInfo) {
		p.setPen(context.active
			? st::dialogsNameFgActive
			: context.selected
			? st::dialogsNameFgOver
			: st::dialogsNameFg);
		hiddenSenderInfo->nameText().draw(p, {
			.position = rectForName.topLeft(),
			.availableWidth = rectForName.width(),
			.elisionLines = 1,
		});
	} else {
		p.setPen(context.active
			? st::dialogsNameFgActive
			: entry->folder()
			? (context.selected
				? st::dialogsArchiveFgOver
				: st::dialogsArchiveFg)
			: (context.selected
				? st::dialogsNameFgOver
				: st::dialogsNameFg));
		rowName.draw(p, {
			.position = rectForName.topLeft(),
			.availableWidth = rectForName.width(),
			.elisionLines = 1,
		});
	}

	if (const auto tags = context.chatsFilterTags) {
		auto left = nameleft;
		for (const auto &tag : *tags) {
			p.drawImage(left, context.st->tagTop, *tag);
			left += st::dialogRowFilterTagSkip
				+ (tag->width() / style::DevicePixelRatio());
		}
	}
	if (swipeTranslation) {
		p.translate(swipeMirrored ? -swipeTranslation : swipeTranslation, 0);
		const auto swipeActionRect = QRectF(
			swipeMirrored
				? geometry.x()
				: (rect::right(geometry) - swipeTranslation),
			geometry.y(),
			swipeTranslation,
			geometry.height());
		p.setClipRect(swipeActionRect);
		const auto labelType = context.quickActionContext->label;
		p.fillRect(swipeActionRect, ResolveQuickActionBg(labelType));
		if (context.quickActionContext->data.reachRatio) {
			p.setPen(Qt::NoPen);
			p.setBrush(ResolveQuickActionBgActive(labelType));
			const auto r = swipeTranslation
				* context.quickActionContext->data.reachRatio;
			const auto offset = st::dialogsQuickActionSize
				+ st::dialogsQuickActionSize / 2.;
			p.drawEllipse(
				QPointF(
					swipeMirrored
						? (geometry.x() + offset)
						: (geometry.width() - offset),
					offset),
				r,
				r);
		}
		const auto quickWidth = st::dialogsQuickActionSize * 3;
		if (context.quickActionContext->icon) {
			DrawQuickAction(
				p,
				QRect(
					swipeMirrored
						? geometry.x()
						: (rect::right(geometry) - quickWidth),
					geometry.y(),
					quickWidth,
					geometry.height()),
				context.quickActionContext->icon.get(),
				labelType);
		}
		p.setClipping(false);
	}
	const auto quick = context.quickActionContext;
	if (quick && quick->staticFeedback && quick->icon) {
		const auto size = st::dialogsQuickActionRippleSize;
		const auto x = style::RightToLeft()
			? 0
			: geometry.width() - size;
		const auto rect = QRect(x, 0, size, geometry.height());
		p.fillRect(rect, ResolveQuickActionBg(quick->label));
		DrawQuickAction(p, rect, quick->icon.get(), quick->label);
	} else if (quick && quick->ripple && quick->rippleFg) {
		const auto ripple = ResolveQuickActionBg(quick->label);
		const auto size = st::dialogsQuickActionRippleSize;
		const auto x = geometry.width() - size;
		quick->ripple->paint(p, x, 0, geometry.width(), &ripple->c);
		quick->rippleFg->paint(
			p,
			x,
			0,
			geometry.width(),
			&st::premiumButtonFg->c);
		if (quick->ripple->empty()) {
			quick->ripple.reset();
		}
		if (quick->rippleFg->empty()) {
			quick->rippleFg.reset();
		}
	}
}

[[nodiscard]] const style::ThreeStateIcon *ChatTypeIcon(
		not_null<PeerData*> peer) {
	if (const auto user = peer->asUser()) {
		return ShowUserBotIcon(user) ? &st::dialogsBotIcon : nullptr;
	} else if (peer->isSecretChat()) {
		return &st::dialogsSecretChatIcon;
	} else if (peer->isBroadcast()) {
		return &st::dialogsChannelIcon;
	} else if (peer->displayAsForum()
		|| (peer->isChannel() && peer->asChannel()->isCommunity())) {
		return &st::dialogsForumIcon;
	} else if (!peer->isMonoforum()) {
		return &st::dialogsChatIcon;
	}
	return nullptr;
}

} // namespace

int PaintChatTypeIcon(
		QPainter &p,
		not_null<PeerData*> peer,
		QPoint position,
		int outerWidth,
		bool active,
		bool selected) {
	const auto icons = ChatTypeIcon(peer);
	if (!icons) {
		return 0;
	}
	const auto &icon = ThreeStateIcon(*icons, active, selected);
	auto inset = 0;
	if (peer->isSecretChat()) {
		inset = st::dialogsSecretChatIconInset;
		position.rx() -= inset;
		position.ry() += (st::semiboldFont->height - icon.height()) / 2;
	}
	icon.paint(p, position, outerWidth);
	return icon.width() - 2 * inset + st::dialogsChatTypeSkip;
}

const style::VerifiedBadge &VerifiedStyle(const PaintContext &context) {
	return context.active
		? st::dialogsVerifiedColorsActive
		: context.selected
		? st::dialogsVerifiedColorsOver
		: st::dialogsVerifiedColors;
}

void RowPainter::Paint(
		QPainter &p,
		not_null<const Row*> row,
		VideoUserpic *videoUserpic,
		const PaintContext &context) {
	const auto entry = row->entry();
	const auto history = row->history();
	const auto thread = row->thread();
	const auto sublist = row->sublist();
	const auto peer = history ? history->peer.get() : nullptr;
	const auto cleared = entry->pendingClear();
	const auto badgesState = cleared
		? BadgesState()
		: entry->chatListBadgesState();
	entry->chatListPreloadData(); // Allow chat list message resolve.
	const auto canonicalItem = entry->chatListMessage();
	const auto preview = history
		? history->chatListPreviewMessage()
		: canonicalItem;
	const auto item = (preview && SecretChats::ExpiredItem(preview))
		? nullptr
		: preview;
	auto voiceDate = TimeId();
	const auto cloudDraft = [&]() -> const Data::Draft* {
		if (!thread) {
			return nullptr;
		}
		if ((!peer
				|| (!peer->displayAsForum() && !peer->amMonoforumAdmin()))
			&& (!item || !badgesState.unread)) {
			// Draw item, if there are unread messages.
			voiceDate = thread->voiceDraftDate();
			if (voiceDate) {
				return nullptr;
			}
			const auto draft = thread->owningHistory()->cloudDraft(
				thread->topicRootId(),
				thread->monoforumPeerId());
			if (!Data::DraftIsNull(draft)) {
				return draft;
			}
		}
		return nullptr;
	}();
	const auto displayDate = [&]() -> TimeId {
		const auto itemDate = item ? item->date() : TimeId(0);
		const auto draftDate = cloudDraft ? cloudDraft->date : voiceDate;
		const auto hintDate = (history && !cleared)
			? history->topMessageHintDate()
			: TimeId(0);
		return std::max({ itemDate, draftDate, hintDate });
	}();
	const auto displayPinnedIcon = badgesState.empty()
		&& entry->isPinnedDialog(context.filter)
		&& (context.filter || !entry->fixedOnTopIndex());

	const auto from = history
		? (history->peer->migrateTo()
			? history->peer->migrateTo()
			: history->peer.get())
		: sublist
		? sublist->sublistPeer().get()
		: nullptr;
	const auto allowUserOnline = true;// !context.narrow || badgesState.empty();
	const auto flags = (allowUserOnline ? Flag::AllowUserOnline : Flag(0))
		| ((sublist && !sublist->parentChat() && from->isSelf())
			? Flag::MyNotes
			: (peer && peer->isSelf())
			? Flag::SavedMessages
			: Flag(0))
		| ((from && from->isRepliesChat())
			? Flag::RepliesMessages
			: Flag(0))
		| ((from && from->isVerifyCodes())
			? Flag::VerifyCodes
			: Flag(0))
		| ((sublist && from->isSavedHiddenAuthor())
			? Flag::HiddenAuthor
			: Flag(0))
		| (voiceDate ? Flag::VoiceDraft : Flag(0))
		| (row->topicJumpRipple() ? Flag::TopicJumpRipple : Flag(0));
	const auto paintItemCallback = [&](int nameleft, int namewidth) {
		const auto texttop = context.st->textTop;
		const auto availableWidth = PaintWideCounter(
			p,
			context,
			badgesState,
			texttop,
			namewidth,
			displayPinnedIcon);
		const auto &color = context.active
			? st::dialogsTextFgServiceActive
			: context.selected
			? st::dialogsTextFgServiceOver
			: st::dialogsTextFgService;
		auto rect = QRect(
			nameleft,
			texttop,
			availableWidth,
			st::dialogsTextFont->height);
		const auto actionWasPainted = ShowSendActionInDialogs(thread)
			? thread->sendActionPainter()->paint(
				p,
				rect.x(),
				rect.y(),
				rect.width(),
				context.width,
				color,
				context.now)
			: false;
		const auto view = actionWasPainted
			? nullptr
			: thread
			? &thread->lastItemDialogsView()
			: nullptr;
		if (view) {
			const auto forum = (peer && context.st->topicsHeight)
				? peer->forum()
				: nullptr;
			const auto monoforum = (peer && context.st->topicsHeight)
				? peer->monoforum()
				: nullptr;
			const auto plain = (forum || monoforum)
				&& !PreviewInCanonicalTopic(
					item,
					canonicalItem,
					forum != nullptr);
			if (plain || !view->prepared(item, forum, monoforum)) {
				view->prepare(
					item,
					plain ? nullptr : forum,
					plain ? nullptr : monoforum,
					[=] { entry->updateChatListEntry(); },
					{});
			}
			if ((forum || monoforum) && !plain) {
				rect.setHeight(context.st->topicsHeight + rect.height());
			}
			view->paint(p, rect, context);
		}
	};
	PaintRow(
		p,
		row,
		QRect(0, 0, context.width, row->height()),
		entry,
		videoUserpic,
		from,
		entry->chatListPeerBadge(),
		[=] { entry->updateChatListEntry(); },
		entry->chatListNameText(),
		nullptr,
		item,
		cloudDraft,
		displayDate,
		context,
		nullptr,
		badgesState,
		flags,
		paintItemCallback);
}

void RowPainter::Paint(
		QPainter &p,
		not_null<const FakeRow*> row,
		const PaintContext &context) {
	const auto item = row->item();
	const auto topic = context.forum ? row->topic() : nullptr;
	const auto history = topic ? nullptr : item->history().get();
	const auto entry = topic ? (Entry*)topic : (Entry*)history;
	auto cloudDraft = nullptr;
	const auto from = [&] {
		const auto in = row->searchInChat();
		return (topic && (in.topic() != topic))
			? nullptr
			: in
			? item->displayFrom()
			: history->peer->migrateTo()
			? history->peer->migrateTo()
			: history->peer.get();
	}();
	const auto hiddenSenderInfo = [&]() -> const HiddenSenderInfo* {
		if (const auto searchChat = row->searchInChat()) {
			if (const auto peer = searchChat.peer()) {
				if (const auto forwarded = item->Get<HistoryMessageForwarded>()) {
					if (peer->isSelf() || forwarded->imported) {
						return forwarded->savedFromHiddenSenderInfo.get()
							? forwarded->savedFromHiddenSenderInfo.get()
							: forwarded->originalHiddenSenderInfo.get();
					}
				}
			}
		}
		return nullptr;
	}();
	auto previewOptions = [&]() -> HistoryView::ToPreviewOptions {
		if (topic) {
			return {};
		} else if (const auto searchChat = row->searchInChat()) {
			if (const auto peer = searchChat.peer()) {
				if (!peer->isChannel() || peer->isMegagroup()) {
					return { .hideSender = true };
				}
			}
		}
		return {};
	}();
	previewOptions.ignoreGroup = true;
	previewOptions.searchLowerText = context.searchLowerText;

	const auto badgesState = context.displayUnreadInfo
		? entry->chatListBadgesState()
		: BadgesState();
	const auto displayPinnedIcon = false;

	const auto paintItemCallback = [&](int nameleft, int namewidth) {
		const auto texttop = context.st->textTop;
		const auto availableWidth = PaintWideCounter(
			p,
			context,
			badgesState,
			texttop,
			namewidth,
			displayPinnedIcon);

		const auto itemRect = QRect(
			nameleft,
			texttop,
			availableWidth,
			st::dialogsTextFont->height);
		if (SecretChats::ExpiredItem(item)) {
			return;
		}
		auto &view = row->itemView();
		if (!view.prepared(item, nullptr, nullptr)) {
			view.prepare(
				item,
				nullptr,
				nullptr,
				row->repaint(),
				previewOptions);
		}
		view.paint(p, itemRect, context);
	};
	const auto showSavedMessages = history
		&& history->peer->isSelf()
		&& !row->searchInChat();
	const auto showRepliesMessages = history
		&& history->peer->isRepliesChat()
		&& !row->searchInChat();
	const auto showVerifyCodes = history
		&& history->peer->isVerifyCodes()
		&& !row->searchInChat();
	const auto flags = (showSavedMessages ? Flag::SavedMessages : Flag(0))
		| (showRepliesMessages ? Flag::RepliesMessages : Flag(0))
		| (showVerifyCodes ? Flag::VerifyCodes : Flag(0));
	PaintRow(
		p,
		row,
		QRect(0, 0, context.width, context.st->height),
		entry,
		nullptr,
		from,
		row->badge(),
		row->repaint(),
		row->name(),
		hiddenSenderInfo,
		item,
		cloudDraft,
		item->date(),
		context,
		row,
		badgesState,
		flags,
		paintItemCallback);
}

QRect RowPainter::SendActionAnimationRect(
		not_null<const Data::Thread*> thread,
		FilterId filterId,
		QRect rect,
		int fullWidth,
		bool textUpdated) {
	const auto &st = Row::ComputeSt(thread, filterId);
	const auto nameleft = st.nameLeft;
	const auto namewidth = fullWidth - nameleft - st.padding.right();
	const auto texttop = st.textTop;

	const auto add = st::lineWidth - Ui::Emoji::GetCustomSkipNormal();
	const auto height = std::max({
		add + rect.height() + add,
		add + st::normalFont->height + add,
		add + st::dialogsMiniPreviewTop + st::dialogsMiniPreview + add,
		st::lineWidth + Ui::Emoji::GetCustomSizeNormal() + st::lineWidth,
	});

	return QRect(
		nameleft + (textUpdated ? (-add) : rect.x()),
		texttop + rect.y() - add,
		textUpdated ? (add + namewidth + add) : rect.width(),
		height);
}

int CollapsedRowTextBaseline() {
	return (st::dialogsImportantBarHeight - st::dialogsUnreadHeight) / 2
		+ (st::dialogsUnreadHeight - st::dialogsUnreadFont->height) / 2
		+ st::dialogsUnreadFont->ascent;
}

void PaintCollapsedRow(
		QPainter &p,
		const BasicRow &row,
		Data::Folder *folder,
		const QString &text,
		int unread,
		const PaintContext &context) {
	p.fillRect(
		QRect{ 0, 0, context.width, st::dialogsImportantBarHeight },
		context.selected ? st::dialogsBgOver : context.currentBg);

	row.paintRipple(p, 0, 0, context.width);

	const auto unreadTop = (st::dialogsImportantBarHeight - st::dialogsUnreadHeight) / 2;
	if (!context.narrow || !folder) {
		p.setFont(st::semiboldFont);
		p.setPen(st::dialogsNameFg);

		const auto textBaseline = CollapsedRowTextBaseline();
		const auto left = context.narrow
			? ((context.width - st::semiboldFont->width(text)) / 2)
			: st::dialogsTopBarLeftPadding;
			// : context.st->padding.left();
		p.drawText(left, textBaseline, text);
	} else {
		folder->paintUserpic(
			p,
			(context.width - st::dialogsUnreadHeight) / 2,
			unreadTop,
			st::dialogsUnreadHeight);
	}
	if (!context.narrow && unread) {
		const auto unreadRight = context.width - context.st->padding.right();
		UnreadBadgeStyle st;
		st.muted = true;
		PaintUnreadBadge(
			p,
			QString::number(unread),
			unreadRight,
			unreadTop,
			st);
	}
}

int PaintRightButton(QPainter &p, const PaintContext &context) {
	return PaintRightButtonImpl(p, context);
}

} // namespace Dialogs::Ui
