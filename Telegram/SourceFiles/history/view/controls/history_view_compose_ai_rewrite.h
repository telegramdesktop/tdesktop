/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_common.h"
#include "base/timer.h"
#include "base/unique_qptr.h"
#include "base/weak_ptr.h"
#include "menu/menu_send_details.h"
#include "ui/text/text_entity.h"

class PeerData;

namespace Main {
class Session;
class SessionShow;
} // namespace Main

namespace MTP {
class Error;
} // namespace MTP

namespace SendMenu {
struct Action;
} // namespace SendMenu

namespace Ui {
class FieldRewriteAnimation;
class ImportantTooltip;
class InputField;
class SendButton;
} // namespace Ui

namespace HistoryView::Controls {

struct ComposeAiRewriteDescriptor {
	std::shared_ptr<Main::SessionShow> show;
	not_null<Ui::InputField*> field;
	not_null<Ui::SendButton*> button;
	Fn<bool()> eligible;
	Fn<bool()> menuEligible;
	Fn<void(TextWithTags)> apply;
	Fn<void()> changed;
};

struct ComposeAiRewriteRequest {
	TextWithEntities text;
	Api::SendOptions options;
	Fn<bool()> showSendError;
	Fn<void(TextWithTags, Api::SendOptions)> send;
};

class ComposeAiRewrite final : public base::has_weak_ptr {
public:
	explicit ComposeAiRewrite(ComposeAiRewriteDescriptor &&descriptor);
	~ComposeAiRewrite();

	void setPeer(PeerData *peer);
	void refresh();

	[[nodiscard]] bool intercept(ComposeAiRewriteRequest &&request);
	[[nodiscard]] bool active() const;
	[[nodiscard]] bool cancelActive();
	void cancel(bool restoreOriginal = true);
	void sendStashed(FnMut<void()> send);

	void applyFromEditor(const TextWithEntities &result);
	void setAppliedFromEditor(bool applied);
	void clearAppliedFromEditor();
	[[nodiscard]] bool appliedFromEditor() const;

	[[nodiscard]] SendMenu::AiComposeState menuState() const;
	[[nodiscard]] bool handleMenuAction(
		const SendMenu::Action &action,
		const SendMenu::Details &details,
		not_null<QWidget*> tooltipParent,
		Fn<void()> showBox);

private:
	enum class State : uchar {
		Idle,
		Requesting,
		Replacing,
		Finishing,
	};

	[[nodiscard]] bool starsShown() const;
	[[nodiscard]] bool fieldUnchanged() const;
	void applyResult(TextWithEntities result);
	void failed(const MTP::Error &error);
	void advance();
	void finishProgress();
	void handoff();
	void drop();
	void turnOffStyle(not_null<QWidget*> tooltipParent);

	const std::shared_ptr<Main::SessionShow> _show;
	const not_null<Main::Session*> _session;
	const not_null<Ui::InputField*> _field;
	const not_null<Ui::SendButton*> _button;
	const Fn<bool()> _eligible;
	const Fn<bool()> _menuEligible;
	const Fn<void(TextWithTags)> _apply;
	const Fn<void()> _changed;

	PeerData *_peer = nullptr;
	TextWithTags _original;
	TextWithTags _applied;
	Api::SendOptions _options;
	Fn<void(TextWithTags, Api::SendOptions)> _send;
	std::unique_ptr<Ui::FieldRewriteAnimation> _animation;
	base::unique_qptr<Ui::ImportantTooltip> _tooltip;
	base::Timer _timer;
	mtpRequestId _requestId = 0;
	uint64 _generation = 0;
	State _state = State::Idle;
	bool _styled = false;
	bool _applying = false;
	bool _resultApplied = false;
	bool _appliedFromEditor = false;
	bool _sendingStashed = false;

	rpl::lifetime _styleLifetime;
	rpl::lifetime _fieldLifetime;

};

} // namespace HistoryView::Controls
