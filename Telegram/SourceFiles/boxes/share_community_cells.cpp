/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/share_community_cells.h"

#include "data/data_channel.h"
#include "data/data_community.h"
#include "data/data_forum_topic.h"
#include "data/data_peer.h"
#include "data/data_saved_sublist.h"
#include "info/profile/info_profile_cover.h"
#include "lang/lang_keys.h"
#include "ui/painter.h"
#include "ui/userpic_view.h"

#include "styles/style_info.h"
#include "styles/style_share_box.h"

ShareCommunityCell::ShareCommunityCell(Fn<void()> update)
: cell(st::sharePickerCell, std::move(update)) {
}

std::vector<not_null<PeerData*>> SelectedCommunityPeers(
		not_null<PeerData*> community,
		const std::vector<not_null<Data::Thread*>> &selected) {
	auto result = std::vector<not_null<PeerData*>>();
	const auto id = peerToChannel(community->id);
	for (const auto &thread : selected) {
		if (Data::PeerLinkedCommunityId(thread->peer()) == id) {
			result.push_back(thread->peer());
		}
	}
	return result;
}

void PaintCommunitySelection(
		QPainter &p,
		const std::vector<not_null<PeerData*>> &members,
		base::flat_map<PeerId, Ui::PeerUserpicView> &views,
		QRect cell,
		int top) {
	const auto title = (members.size() == 1)
		? members.front()->shortName()
		: tr::lng_community_chats(tr::now, lt_count, members.size());
	Ui::PaintAvatarStackLabel(
		p,
		st::sharePickerCell,
		cell,
		top,
		title,
		std::min(int(members.size()), 3),
		[&](int index, QRect rect) {
			const auto peer = members[index];
			peer->paintUserpic(
				p,
				views[peer->id],
				rect.x(),
				rect.y(),
				rect.width());
		});
}

void PaintCommunityRecipient(
		QPainter &p,
		not_null<PeerData*> peer,
		Data::Thread *selected,
		Info::Profile::TopicIconView *topicIcon,
		ShareCommunityCell &state,
		QRect cell,
		bool list) {
	const auto topic = selected ? selected->asTopic() : nullptr;
	const auto sub = selected ? selected->asSublist() : nullptr;
	const auto rounded = peer->isForum() || peer->isMonoforum();
	const auto title = (!list && topic) ? topic->title()
		: (!list && sub) ? sub->sublistPeer()->name() : peer->name();
	const auto channel = peer->asChannel();
	const auto count = (list && channel && channel->membersCountKnown())
		? channel->membersCount()
		: 0;
	auto icon = Fn<void(QPainter &, QRect)>();
	if (topicIcon) {
		icon = [=](QPainter &p, QRect rect) {
			const auto source = st::infoTopicCover.photo.size;
			p.save();
			p.translate(rect.topLeft());
			const auto factor = rect.width() / float64(source.width());
			p.scale(factor, factor);
			topicIcon->paintInRect(p, QRect(QPoint(), source));
			p.restore();
		};
	} else if (sub) {
		icon = [=](QPainter &p, QRect rect) {
			auto view = Ui::PeerUserpicView();
			const auto peer = sub->sublistPeer();
			peer->paintUserpic(p, view, rect.x(), rect.y(), rect.width());
		};
	}
	auto content = Ui::PeerPickerContent{
		.title = title,
		.subtitle = count
			? tr::lng_chat_status_members(tr::now, lt_count_decimal, count)
			: QString(),
		.paintAvatar = [&](QPainter &p, QRect rect) {
			peer->paintUserpic(
				p,
				state.avatar,
				rect.x(),
				rect.y(),
				rect.width());
		},
		.paintTitleIcon = std::move(icon),
		.selected = (selected != nullptr),
		.rounded = rounded,
		.opensPage = rounded,
	};
	state.cell.paint(p, cell, list, content);
}
