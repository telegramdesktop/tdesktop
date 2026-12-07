/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/widgets/peer_picker_cell.h"
#include "ui/userpic_view.h"

class PeerData;
namespace Data {
class Thread;
} // namespace Data
namespace Info::Profile {
class TopicIconView;
} // namespace Info::Profile

struct ShareCommunityCell {
	explicit ShareCommunityCell(Fn<void()> update);

	Ui::PeerUserpicView avatar;
	Ui::PeerPickerCell cell;

};

[[nodiscard]] std::vector<not_null<PeerData*>> SelectedCommunityPeers(
	not_null<PeerData*> community,
	const std::vector<not_null<Data::Thread*>> &selected);

void PaintCommunitySelection(
	QPainter &p,
	const std::vector<not_null<PeerData*>> &members,
	base::flat_map<PeerId, Ui::PeerUserpicView> &views,
	QRect cell,
	int top);

void PaintCommunityRecipient(
	QPainter &p,
	not_null<PeerData*> peer,
	Data::Thread *selected,
	Info::Profile::TopicIconView *topicIcon,
	ShareCommunityCell &state,
	QRect cell,
	bool list);
