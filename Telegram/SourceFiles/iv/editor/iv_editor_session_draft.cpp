/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "iv/editor/iv_editor_session_draft.h"

#include "data/data_drafts.h"
#include "iv/editor/iv_editor_page_blocks.h"
#include "iv/editor/iv_editor_state.h"
#include "iv/editor/iv_editor_widget.h"
#include "iv/iv_rich_message_serializer.h"
#include "iv/iv_rich_page.h"

namespace Iv::Editor {

std::optional<::Data::Draft> PrepareRichDraft(
		not_null<Main::Session*> session,
		::Data::Draft draft,
		const State &state,
		Widget *editor) {
	auto page = std::shared_ptr<RichPage>();
	auto candidate = std::optional<State>();
	if (editor && editor->inlineFieldHasPendingEdit()) {
		page = std::make_shared<RichPage>(state.richPage());
		candidate.emplace(page, nullptr, state.limits(), true);
		if (!candidate->setActiveTextByOrdinal(state.activeTextOrdinal())
			|| (editor->applyFieldTextToState(*candidate)
				== State::ApplyResult::Failed)) {
			return std::nullopt;
		}
	}
	const auto &source = candidate ? *candidate : state;
	draft.textWithTags = TextWithTags();
	draft.cursor = MessageCursor();
	draft.webpage = ::Data::WebPageDraft();
	draft.richMessage = nullptr;
	draft.richMessageSummary = {};
	if (source.articleEmpty()) {
		return draft;
	} else if (auto simple = SerializeAsSimple(source.richPage(), session)) {
		draft.textWithTags = {
			simple->text,
			TextUtilities::ConvertEntitiesToTextTags(simple->entities),
		};
		draft.cursor = MessageCursor(
			int(simple->text.size()),
			int(simple->text.size()),
			Ui::kQFixedMax);
		return draft;
	}
	if (!page) {
		page = std::make_shared<RichPage>(state.richPage());
	}
	SplitLongParagraphs(*page, state.limits());
	const auto serialized = SerializeInputRichMessage(
		session,
		*page,
		SerializeInputRichMessageMode::Draft);
	if (serialized.status != SerializeInputRichMessageStatus::Success) {
		return std::nullopt;
	}
	draft.richMessage = std::move(page);
	draft.richMessageSummary = FlattenRichPageSummary(*draft.richMessage);
	return draft;
}

} // namespace Iv::Editor
