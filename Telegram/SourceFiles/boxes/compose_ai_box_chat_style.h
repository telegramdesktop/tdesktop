/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_compose_with_ai.h"
#include "base/weak_ptr.h"
#include "data/data_ai_compose_tones.h"

class PeerData;
struct LanguageId;

namespace Main {
class Session;
} // namespace Main

namespace MTP {
class Error;
} // namespace MTP

namespace Ui {
class Show;
class VerticalLayout;
} // namespace Ui

namespace HistoryView::Controls {

enum class ComposeAiMode {
	Translate,
	Style,
	Fix,
};

struct ComposeAiChatStyleName {
	QString tone;
	QString language;
	bool emojify = false;
	bool proofread = false;
};

[[nodiscard]] ComposeAiMode ComposeAiChatStyleMode(
	const Data::AiComposeStyle &style);
[[nodiscard]] LanguageId ComposeAiChatStyleLanguage(const QString &toLang);
[[nodiscard]] std::optional<Data::AiComposeStyle> ComposeAiChatStyleChoice(
	ComposeAiMode mode,
	const Api::ComposeWithAi::Request &request);
[[nodiscard]] bool ComposeAiSameTone(
	const Data::AiComposeTone &a,
	const Data::AiComposeTone &b);

class ComposeAiChatStyle final : public base::has_weak_ptr {
public:
	ComposeAiChatStyle(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer);

	[[nodiscard]] not_null<PeerData*> peer() const;
	[[nodiscard]] std::optional<Data::AiComposeStyle> initial() const;

	[[nodiscard]] std::vector<Data::AiComposeTone> tones() const;
	[[nodiscard]] int takeInitialTone(
		const std::vector<Data::AiComposeTone> &tones);
	[[nodiscard]] rpl::producer<> tonesResolved() const;
	[[nodiscard]] ComposeAiChatStyleName name(
		const Data::AiComposeStyle &style) const;

	void setChoice(std::optional<Data::AiComposeStyle> choice, bool byUser);
	[[nodiscard]] std::optional<Data::AiComposeStyle> choice() const;
	[[nodiscard]] auto choiceValue() const
	-> rpl::producer<std::optional<Data::AiComposeStyle>>;
	[[nodiscard]] rpl::producer<Data::AiComposeStyle> userChoices() const;

private:
	struct ResolvedTone {
		Data::AiComposeStyleTone reference;
		Data::AiComposeTone tone;
	};

	[[nodiscard]] const Data::AiComposeTone *findTone(
		const Data::AiComposeStyleTone &reference) const;
	void resolve(const Data::AiComposeStyleTone &reference);

	const not_null<Main::Session*> _session;
	const not_null<PeerData*> _peer;
	const std::optional<Data::AiComposeStyle> _initial;
	std::optional<Data::AiComposeStyleTone> _initialTone;
	std::vector<ResolvedTone> _resolved;
	std::vector<Data::AiComposeStyleTone> _requested;
	rpl::event_stream<> _tonesResolved;
	rpl::variable<std::optional<Data::AiComposeStyle>> _choice;
	rpl::event_stream<Data::AiComposeStyle> _userChoices;
	rpl::lifetime _lifetime;

};

void AddComposeAiChatStyleRow(
	not_null<Ui::VerticalLayout*> container,
	std::shared_ptr<Ui::Show> show,
	not_null<ComposeAiChatStyle*> chatStyle);

void ShowComposeAiChatStyleError(
	std::shared_ptr<Ui::Show> show,
	const MTP::Error &error);

} // namespace HistoryView::Controls
