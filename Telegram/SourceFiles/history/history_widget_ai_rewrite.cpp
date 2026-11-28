/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history_widget.h"

#include "history/view/controls/history_view_compose_ai_rewrite.h"
#include "history/view/controls/history_view_voice_record_bar.h"
#include "ui/controls/send_button.h"

auto HistoryWidget::createAiRewrite()
-> std::unique_ptr<HistoryView::Controls::ComposeAiRewrite> {
	using namespace HistoryView::Controls;
	return std::make_unique<ComposeAiRewrite>(ComposeAiRewriteDescriptor{
		.show = controller()->uiShow(),
		.field = _field.data(),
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

bool HistoryWidget::canRewriteWithAiStyle() const {
	return _history
		&& _canSendTexts
		&& !_editMsgId
		&& !shownRichMessage()
		&& !_voiceRecordBar->isActive();
}

bool HistoryWidget::interceptSendWithAiStyle(Api::SendOptions options) {
	const auto text = _field->getTextWithAppliedMarkdown();
	return _aiRewrite->intercept({
		.text = prepareTextForEditMsg(),
		.options = options,
		.showSendError = [=] {
			return showSendMessageError(text, options.scheduled != 0);
		},
		.send = [=](TextWithTags result, Api::SendOptions chosen) {
			sendTextWithTags(std::move(result), true, chosen, nullptr);
		},
	});
}
