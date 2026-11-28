/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_compose_controls.h"

#include "chat_helpers/compose/compose_show.h"
#include "data/data_drafts.h"
#include "history/view/controls/history_view_compose_ai_rewrite.h"
#include "history/view/controls/history_view_voice_record_bar.h"
#include "ui/controls/send_button.h"

namespace HistoryView {

auto ComposeControls::createAiRewrite()
-> std::unique_ptr<Controls::ComposeAiRewrite> {
	return std::make_unique<Controls::ComposeAiRewrite>(
		Controls::ComposeAiRewriteDescriptor{
			.show = _show,
			.field = _field,
			.button = _send.get(),
			.eligible = [=] {
				return canRewriteWithAiStyle() && !suppressSendAction();
			},
			.menuEligible = [=] { return canRewriteWithAiStyle(); },
			.apply = [=](TextWithTags text) {
				setFieldText(
					text,
					TextUpdateEvent::SaveDraft,
					FieldHistoryAction::NewEntry);
			},
			.changed = [=] { updateSendButtonType(); },
		});
}

bool ComposeControls::canRewriteWithAiStyle() const {
	if (!_history
		|| !_regularWindow
		|| !_canSendTexts.current()
		|| isEditingMessage()
		|| shownRichMessage()
		|| _voiceRecordBar->isActive()) {
		return false;
	}
	const auto key = draftKey(DraftType::Normal);
	return (_mode == Mode::Scheduled)
		? (key == Data::DraftKey::Scheduled())
		: key.isLocal();
}

bool ComposeControls::interceptSendWithAiStyle(
		Api::SendOptions options,
		Fn<bool()> showSendError,
		Fn<void(TextWithTags, Api::SendOptions)> send) {
	return _aiRewrite->intercept({
		.text = prepareTextForEditMsg(),
		.options = options,
		.showSendError = std::move(showSendError),
		.send = std::move(send),
	});
}

void ComposeControls::cancelSendWithAiStyle() {
	_aiRewrite->cancel();
}

void ComposeControls::sendStashedWithoutAiStyle(FnMut<void()> send) {
	_aiRewrite->sendStashed(std::move(send));
}

void ComposeControls::cancelAiRewriteIfMoved(
		MsgId topicRootId,
		const Dialogs::EntryState &state) {
	if ((_topicRootId != topicRootId)
		|| (_currentDialogsEntryState.key != state.key)
		|| (_currentDialogsEntryState.section != state.section)) {
		_aiRewrite->cancel();
	}
}

} // namespace HistoryView
