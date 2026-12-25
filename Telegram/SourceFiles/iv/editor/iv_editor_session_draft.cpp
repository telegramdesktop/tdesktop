/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "iv/editor/iv_editor_session_draft.h"

#include "api/api_common.h"
#include "chat_helpers/message_field.h"
#include "data/data_changes.h"
#include "data/data_drafts.h"
#include "history/history.h"
#include "iv/editor/iv_editor_page_blocks.h"
#include "iv/editor/iv_editor_state.h"
#include "iv/editor/iv_editor_widget.h"
#include "iv/iv_rich_message_serializer.h"
#include "iv/iv_rich_page.h"
#include "main/main_session.h"

namespace Iv::Editor {
namespace {

[[nodiscard]] bool SameDraft(
		const ::Data::Draft *draft,
		const std::optional<::Data::Draft> &submitted) {
	return submitted
		&& (draft->richMessage == submitted->richMessage)
		&& ::Data::DraftsAreEqual(draft, &*submitted);
}

} // namespace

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

std::optional<::Data::Draft> SavedDraft(const Api::SendAction &action) {
	const auto draft = action.history->cloudDraft(
		action.replyTo.topicRootId,
		action.replyTo.monoforumPeerId);
	return draft ? std::make_optional(*draft) : std::nullopt;
}

void SendFromEditor(
		Api::SendAction action,
		const std::optional<::Data::Draft> &submitted,
		bool windowOpen,
		Fn<void(const Api::SendAction&)> send) {
	if (!action.clearDraft) {
		send(action);
		return;
	}
	const auto history = action.history;
	const auto topicRootId = action.replyTo.topicRootId;
	const auto monoforumPeerId = action.replyTo.monoforumPeerId;
	const auto draft = history->cloudDraft(topicRootId, monoforumPeerId);
	if (!windowOpen
		&& !::Data::DraftIsNull(draft)
		&& !SameDraft(draft, submitted)) {
		action.clearDraft = false;
		action.keepReply = true;
		send(action);
		return;
	}
	const auto uncovers = !windowOpen && draft && draft->hasRichMessage();
	history->clearCloudDraft(topicRootId, monoforumPeerId);

	const auto key = ::Data::DraftKey::Local(topicRootId, monoforumPeerId);
	const auto local = (windowOpen || uncovers)
		? history->draft(key)
		: nullptr;
	auto waiting = (local && !local->textWithTags.text.isEmpty())
		? std::make_unique<::Data::Draft>(*local)
		: nullptr;
	if (waiting) {
		history->clearDraft(key);
	}
	send(action);
	if (waiting) {
		history->setDraft(key, std::move(waiting));
	}
	if (uncovers) {
		ShowWaitingDraft(action);
	}
}

void ShowWaitingDraft(const Api::SendAction &action) {
	const auto history = action.history;
	const auto topicRootId = action.replyTo.topicRootId;
	const auto monoforumPeerId = action.replyTo.monoforumPeerId;
	const auto thread = history->threadFor(topicRootId, monoforumPeerId);
	const auto key = ::Data::DraftKey::Local(topicRootId, monoforumPeerId);
	const auto draft = history->draft(key);
	if (!thread
		|| !draft
		|| draft->textWithTags.text.isEmpty()
		|| history->cloudDraft(topicRootId, monoforumPeerId)) {
		return;
	}
	const auto append = [=, waiting = draft->textWithTags] {
		const auto saved = history->draft(key);
		if (!saved || saved->textWithTags == waiting) {
			return;
		}
		saved->textWithTags = JoinDraftTexts(saved->textWithTags, waiting);
		const auto length = int(saved->textWithTags.text.size());
		saved->cursor = MessageCursor(length, length, Ui::kQFixedMax);
	};
	history->session().changes().localDraftAdded(thread, append);
}

} // namespace Iv::Editor
