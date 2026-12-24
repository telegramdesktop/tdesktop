/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/layers/box_content.h"

enum class PaidPostType : uchar;

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class Checkbox;
class FlatLabel;
class LinkButton;
template <typename Widget>
class SlideWrap;
} // namespace Ui

class DeleteMessagesBox final : public Ui::BoxContent {
public:
	DeleteMessagesBox(
		QWidget*,
		not_null<HistoryItem*> item);
	DeleteMessagesBox(
		QWidget*,
		not_null<Main::Session*> session,
		MessageIdsList &&selected);
	DeleteMessagesBox(
		QWidget*,
		not_null<PeerData*> peer,
		QDate firstDayToDelete,
		QDate lastDayToDelete);
	DeleteMessagesBox(QWidget*, not_null<PeerData*> peer, bool justClear);

	void setUndoParent(not_null<QWidget*> parent) {
		_undoParent = parent.get();
	}
	void setDeleteConfirmedCallback(Fn<void()> callback) {
		_deleteConfirmedCallback = std::move(callback);
	}
	[[nodiscard]] crl::time layerAnimationDuration() const override;

protected:
	void prepare() override;

	void resizeEvent(QResizeEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	struct RevokeConfig {
		TextWithEntities checkbox;
		TextWithEntities description;
	};
	void deleteAndClear();
	[[nodiscard]] PeerData *checkFromSinglePeer() const;
	[[nodiscard]] bool hasScheduledMessages() const;
	[[nodiscard]] bool hasWelcomeTemplateMessages() const;
	[[nodiscard]] bool hasSavedMusicMessages() const;
	[[nodiscard]] std::optional<RevokeConfig> revokeText(
		not_null<PeerData*> peer) const;
	[[nodiscard]] PaidPostType paidPostType() const;

	const not_null<Main::Session*> _session;

	PeerData * const _wipeHistoryPeer = nullptr;
	const bool _wipeHistoryJustClear = false;
	const QDate _wipeHistoryFirstToDelete;
	const QDate _wipeHistoryLastToDelete;
	const MessageIdsList _ids;

	bool _revokeForBot = false;
	bool _revokeJustClearForChannel = false;

	object_ptr<Ui::FlatLabel> _text = { nullptr };
	object_ptr<Ui::Checkbox> _revoke = { nullptr };
	object_ptr<Ui::SlideWrap<Ui::Checkbox>> _revokeRemember = { nullptr };
	object_ptr<Ui::LinkButton> _autoDeleteSettings = { nullptr };

	int _fullHeight = 0;
	bool _confirmedDeletePaidSuggestedPosts = false;

	QPointer<QWidget> _undoParent;
	Fn<void()> _deleteConfirmedCallback;

};
