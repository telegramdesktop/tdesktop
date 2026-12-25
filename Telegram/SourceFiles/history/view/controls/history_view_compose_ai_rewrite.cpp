/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_compose_ai_rewrite.h"

#include "api/api_ai_compose_styles.h"
#include "api/api_compose_with_ai.h"
#include "apiwrap.h"
#include "boxes/compose_ai_box.h"
#include "boxes/compose_ai_box_chat_style.h"
#include "data/data_peer_values.h"
#include "data/data_premium_limits.h"
#include "history/view/controls/history_view_compose_ai_tooltip.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_session.h"
#include "menu/menu_send.h"
#include "mtproto/mtproto_response.h"
#include "ui/controls/compose_ai_button_factory.h"
#include "ui/controls/send_button.h"
#include "ui/effects/field_rewrite_animation.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/tooltip.h"
#include "window/themes/window_theme.h"

#include "styles/palette.h"

namespace HistoryView::Controls {
namespace {

constexpr auto kSweepDuration = crl::time(330);
constexpr auto kHoldDuration = crl::time(200);
constexpr auto kSendDelay = crl::time(120);

[[nodiscard]] bool RewritableText(const QString &text) {
	const auto prepared = TextUtilities::PrepareForSending(text);
	if (prepared.isEmpty()) {
		return false;
	}
	const auto command = TextUtilities::RegExpBotCommand().match(prepared);
	return !command.hasMatch()
		|| (command.capturedEnd(1) != 0)
		|| (command.capturedStart(3) != prepared.size());
}

} // namespace

ComposeAiRewrite::ComposeAiRewrite(ComposeAiRewriteDescriptor &&descriptor)
: _show(std::move(descriptor.show))
, _session(&_show->session())
, _field(descriptor.field)
, _button(descriptor.button)
, _eligible(std::move(descriptor.eligible))
, _menuEligible(std::move(descriptor.menuEligible))
, _apply(std::move(descriptor.apply))
, _changed(std::move(descriptor.changed))
, _timer([=] { advance(); }) {
}

ComposeAiRewrite::~ComposeAiRewrite() {
	if (const auto requestId = base::take(_requestId)) {
		_session->api().composeWithAi().cancel(requestId);
	}
}

void ComposeAiRewrite::setPeer(PeerData *peer) {
	if (_peer == peer) {
		return;
	}
	cancel();
	_button->resetAiStyleEffect();
	_tooltip = nullptr;
	_peer = peer;
	_styled = false;
	_styleLifetime.destroy();
	if (!peer) {
		return;
	}
	rpl::combine(
		_session->api().aiComposeStyles().value(peer),
		Data::AmPremiumValue(_session)
	) | rpl::on_next([=](
			const std::optional<Data::AiComposeStyle> &style,
			bool premium) {
		_styled = premium && style.has_value();
		refresh();
	}, _styleLifetime);
}

void ComposeAiRewrite::refresh() {
	_button->setAiStyleStars(starsShown());
}

bool ComposeAiRewrite::starsShown() const {
	using Type = Ui::SendButton::Type;
	if (_state != State::Idle
		|| !_styled
		|| _appliedFromEditor
		|| _field->isHidden()) {
		return false;
	}
	const auto type = _button->type();
	return ((type == Type::Send) || (type == Type::Schedule))
		&& _eligible()
		&& RewritableText(_field->getTextWithAppliedMarkdown().text);
}

bool ComposeAiRewrite::intercept(ComposeAiRewriteRequest &&request) {
	if (_sendingStashed) {
		return false;
	} else if (cancelActive()) {
		return true;
	} else if (_appliedFromEditor
		|| request.options.skipAiRewrite
		|| !_peer
		|| !_session->premium()
		|| !_eligible()
		|| !RewritableText(request.text.text)) {
		return false;
	}
	const auto style = _session->api().aiComposeStyles().lookup(_peer);
	if (!style) {
		return false;
	} else if (request.showSendError && request.showSendError()) {
		return true;
	}
	drop();
	const auto generation = _generation;
	_state = State::Requesting;
	_original = _field->getTextWithTags();
	_options = request.options;
	_send = std::move(request.send);
	_field->changes() | rpl::on_next([=] {
		if (!_applying) {
			drop();
			_changed();
		}
	}, _fieldLifetime);
	_button->startAiStyleProgress();
	_changed();
	_requestId = _session->api().composeWithAi().request(
		Api::ComposeWithAi::RequestFromStyle(
			std::move(request.text),
			*style),
		crl::guard(this, [=](Api::ComposeWithAi::Result &&result) {
			if (_generation == generation) {
				_requestId = 0;
				applyResult(std::move(result.resultText));
			}
		}),
		crl::guard(this, [=](const MTP::Error &error) {
			if (_generation == generation) {
				_requestId = 0;
				failed(error);
			}
		}));
	return true;
}

bool ComposeAiRewrite::active() const {
	if (_state == State::Idle) {
		return false;
	} else if (_applying) {
		return true;
	}
	return fieldUnchanged();
}

bool ComposeAiRewrite::fieldUnchanged() const {
	const auto &expected = _resultApplied ? _applied : _original;
	return (_field->getTextWithTags() == expected);
}

bool ComposeAiRewrite::cancelActive() {
	if (!active()) {
		return false;
	}
	cancel();
	return true;
}

void ComposeAiRewrite::cancel(bool restoreOriginal) {
	if (_state == State::Idle) {
		return;
	}
	const auto restore = restoreOriginal
		&& _resultApplied
		&& (_applied != _original)
		&& (_field->getTextWithTags() == _applied);
	auto original = base::take(_original);
	drop();
	if (restore) {
		_apply(std::move(original));
	}
	_changed();
}

void ComposeAiRewrite::sendStashed(FnMut<void()> send) {
	const auto weak = base::make_weak(this);
	const auto was = std::exchange(_sendingStashed, true);
	send();
	if (weak) {
		_sendingStashed = was;
	}
}

void ComposeAiRewrite::applyFromEditor(const TextWithEntities &result) {
	setAppliedFromEditor(true);
	cancel(false);
	_applying = true;
	_apply({
		result.text,
		TextUtilities::ConvertEntitiesToTextTags(result.entities),
	});
	_applying = false;
}

void ComposeAiRewrite::setAppliedFromEditor(bool applied) {
	if (_appliedFromEditor == applied) {
		return;
	}
	_appliedFromEditor = applied;
	refresh();
}

void ComposeAiRewrite::clearAppliedFromEditor() {
	if (!_applying) {
		_appliedFromEditor = false;
	}
}

bool ComposeAiRewrite::appliedFromEditor() const {
	return _appliedFromEditor;
}

SendMenu::AiComposeState ComposeAiRewrite::menuState() const {
	using AiState = SendMenu::AiComposeState;
	if (!_peer
		|| _field->isHidden()
		|| !_menuEligible()
		|| !Ui::CanComposeWithAi(_session, _field)) {
		return AiState::None;
	} else if (_styled) {
		return AiState::AutoRewrite;
	}
	const auto limit = Data::PremiumLimits(_session).messageLengthCurrent();
	return (_field->getLastText().size() <= limit)
		? AiState::Available
		: AiState::None;
}

bool ComposeAiRewrite::handleMenuAction(
		const SendMenu::Action &action,
		const SendMenu::Details &details,
		not_null<QWidget*> tooltipParent,
		Fn<void()> showBox) {
	using AiState = SendMenu::AiComposeState;
	const auto asWritten = action.options.skipAiRewrite;
	if (!asWritten && (action.type != SendMenu::ActionType::AiCompose)) {
		return false;
	}
	const auto state = details.aiCompose;
	if (!_peer
		|| (_peer->id.value != details.barePeerId)
		|| (state != menuState())) {
		return true;
	} else if (asWritten) {
		cancel(false);
		return false;
	} else if (state == AiState::Available) {
		showBox();
	} else if (state == AiState::AutoRewrite) {
		turnOffStyle(tooltipParent);
	}
	return true;
}

void ComposeAiRewrite::turnOffStyle(not_null<QWidget*> tooltipParent) {
	const auto peer = _peer;
	_session->api().aiComposeStyles().save(
		peer,
		std::nullopt,
		crl::guard(this, [=](bool current) {
			if (!current || (_peer != peer) || _button->isHidden()) {
				return;
			}
			_tooltip = ShowComposeTooltip(
				tooltipParent,
				_button,
				tr::lng_ai_compose_auto_rewrite_off(
					tr::now,
					tr::bold
				).append('\n').append(
					tr::lng_ai_compose_auto_rewrite_off_about(tr::now)));
		}),
		crl::guard(this, [=](const MTP::Error &error, bool current) {
			if (current && (_peer == peer)) {
				ShowComposeAiChatStyleError(_show, error);
			}
		}));
}

void ComposeAiRewrite::applyResult(TextWithEntities result) {
	if (!_eligible() || (_field->getTextWithTags() != _original)) {
		drop();
		_changed();
		return;
	} else if (TextUtilities::PrepareForSending(result.text).isEmpty()) {
		drop();
		_changed();
		ShowComposeAiError(_show, QString());
		return;
	}
	auto served = TextWithTags{
		std::move(result.text),
		TextUtilities::ConvertEntitiesToTextTags(result.entities),
	};
	if (served.text.trimmed().startsWith('@')) {
		// Kept out of the field, which could read it as an inline bot query.
		_applied = std::move(served);
		finishProgress();
		return;
	}
	const auto generation = _generation;
	auto animation = std::make_unique<Ui::FieldRewriteAnimation>(_field);
	_state = State::Replacing;
	_applied = served;
	_resultApplied = true;
	_applying = true;
	_apply(served);
	_applying = false;
	if (_generation != generation) {
		return;
	}
	auto accepted = _field->getTextWithTags();
	if (accepted.text != served.text) {
		auto original = base::take(_original);
		drop();
		_apply(std::move(original));
		_changed();
		ShowComposeAiError(_show, QString());
		return;
	}
	_applied = std::move(accepted);
	_animation = std::move(animation);
	const auto accent = st::historyLinkInFg->c;
	if (_animation->start(accent, Window::Theme::IsNightMode())) {
		_timer.callOnce(kSweepDuration + kHoldDuration);
	} else {
		_animation = nullptr;
		finishProgress();
	}
}

void ComposeAiRewrite::failed(const MTP::Error &error) {
	drop();
	_changed();
	if (!MTP::IgnoreError(error)) {
		ShowComposeAiError(_show, error.type());
	}
}

void ComposeAiRewrite::advance() {
	if (_state == State::Replacing) {
		finishProgress();
	} else if (_state == State::Finishing) {
		handoff();
	}
}

void ComposeAiRewrite::finishProgress() {
	_state = State::Finishing;
	_timer.callOnce(_button->stopAiStyleProgress() + kSendDelay);
}

void ComposeAiRewrite::handoff() {
	if (!_eligible() || !fieldUnchanged()) {
		drop();
		_changed();
		return;
	}
	auto send = base::take(_send);
	auto text = base::take(_applied);
	const auto options = _options;
	drop();
	const auto weak = base::make_weak(this);
	send(std::move(text), options);
	if (weak) {
		_changed();
	}
}

void ComposeAiRewrite::drop() {
	const auto wasActive = (_state != State::Idle);
	++_generation;
	_state = State::Idle;
	if (const auto requestId = base::take(_requestId)) {
		_session->api().composeWithAi().cancel(requestId);
	}
	_timer.cancel();
	_fieldLifetime.destroy();
	_animation = nullptr;
	_send = nullptr;
	_options = Api::SendOptions();
	_original = TextWithTags();
	_applied = TextWithTags();
	_resultApplied = false;
	if (wasActive) {
		_button->stopAiStyleProgress();
	}
}

} // namespace HistoryView::Controls
