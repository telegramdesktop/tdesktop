/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_voice_live_text.h"

#include "api/api_compose_with_ai.h"
#include "boxes/compose_ai_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "chat_helpers/message_field.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/ui_integration.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_ai_compose_tones.h"
#include "data/data_chat_participant_status.h"
#include "data/data_drafts.h"
#include "data/data_session.h"
#include "history/history.h"
#include "info/channel_statistics/boosts/giveaway/boost_badge.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"
#include "speech/speech_catalog.h"
#include "speech/speech_recognizer.h"
#include "speech/speech_settings.h"
#include "support/support_helper.h"
#include "ui/effects/animation_value.h"
#include "ui/layers/generic_box.h"
#include "ui/text/format_values.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/menu/menu_action.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/popup_menu.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "apiwrap.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_history_view_voice_record_bar.h"
#include "styles/style_media_player.h"

#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>

namespace HistoryView::Controls {
namespace {

constexpr auto kMaxLines = 6;
constexpr auto kDraftOpacity = 0.5;
constexpr auto kStyleMinBusy = crl::time(900);
constexpr auto kStyleTimeout = crl::time(25000);
constexpr auto kDraftColor = 1;
constexpr auto kMarkColor = 2;

constexpr auto kTextOptions = TextParseOptions{
	TextParseMultiline | TextParseMarkdown | TextParseColorized,
	0,
	0,
	Qt::LayoutDirectionAuto,
};

using Unit = Speech::Recognizer::Unit;

[[nodiscard]] bool Kept(VoiceLiveText::Trim trim, float64 middle) {
	return (middle >= trim.from) && (middle <= trim.till);
}

[[nodiscard]] bool Full(VoiceLiveText::Trim trim) {
	return (trim.from <= 0.) && std::isinf(trim.till);
}

[[nodiscard]] bool NeedsSpace(const QString &text, bool join) {
	return !join && !text.isEmpty() && !text.back().isSpace();
}

[[nodiscard]] bool IsOccupationMarker(
		not_null<History*> history,
		Data::DraftKey key) {
	const auto session = &history->session();
	if (!session->supportMode()
		|| key != Data::DraftKey::Local(MsgId(), PeerId())) {
		return false;
	}
	const auto &helper = session->supportHelper();
	return helper.isOccupiedByMe(history)
		|| helper.isOccupiedBySomeone(history);
}

} // namespace

bool CanSendLiveText(
		std::shared_ptr<ChatHelpers::Show> show,
		History *history,
		Data::DraftKey key,
		not_null<const Ui::InputField*> field) {
	if (!history || HasSendText(field)) {
		return false;
	}
	const auto draft = history->draft(key);
	const auto cloud = key.isLocal()
		? history->cloudDraft(key.topicRootId(), key.monoforumPeerId())
		: nullptr;
	if ((draft && !Data::DraftStringIsEmpty(draft->textWithTags.text))
		|| (cloud && cloud->hasRichMessage())
		|| (cloud
			&& !Data::DraftStringIsEmpty(cloud->textWithTags.text)
			&& !IsOccupationMarker(history, key))) {
		return false;
	} else if (const auto error = Data::RestrictionError(
			history->peer,
			ChatRestriction::SendOther)) {
		Data::ShowSendErrorToast(std::move(show), history->peer, error);
		return false;
	}
	return true;
}

void DropSentDraft(
		not_null<History*> history,
		Data::DraftKey key,
		not_null<const Ui::InputField*> field,
		const TextWithTags *sent) {
	const auto draft = history->draft(key);
	if (!sent
		|| !draft
		|| Data::DraftStringIsEmpty(draft->textWithTags.text)
		|| draft->textWithTags != field->getTextWithTags()
		|| *sent != field->getTextWithAppliedMarkdown()) {
		return;
	} else if (!draft->reply.messageId && !draft->suggest.exists) {
		history->clearDraft(key);
		return;
	}
	draft->textWithTags = TextWithTags();
	draft->cursor = MessageCursor();
	draft->webpage = Data::WebPageDraft();
}

VoiceLiveText::VoiceLiveText(
	not_null<Ui::RpWidget*> parent,
	std::shared_ptr<ChatHelpers::Show> show,
	const style::RecordBar &st,
	not_null<Speech::Recognizer*> recognizer,
	Fn<void()> settings,
	Fn<void(QString)> send)
: RpWidget(parent)
, _show(std::move(show))
, _st(st)
, _recognizer(recognizer)
, _submit(std::move(send))
, _settings(Ui::CreateChild<Ui::IconButton>(this, st.live.settings))
, _language(Ui::CreateChild<Ui::RoundButton>(
	this,
	rpl::single(QString()),
	st.live.language))
, _send(Ui::CreateChild<Ui::RoundButton>(
	this,
	rpl::single(QString()),
	st.live.send))
, _fieldSend(Ui::CreateChild<Ui::IconButton>(this, st.live.fieldSend))
, _enhance(Ui::CreateChild<Ui::RoundButton>(
	this,
	rpl::single(QString()),
	st.live.enhance))
, _styles(Ui::CreateChild<Ui::RoundButton>(
	this,
	rpl::single(QString()),
	st.live.styles))
, _reset(Ui::CreateChild<Ui::IconButton>(this, st.live.reset))
, _loading(Info::Statistics::InfiniteRadialAnimationWidget(
	this,
	st.live.fieldSend.height / 2,
	&st.live.loading)) {
	_settings->setAccessibleName(tr::lng_settings_dictation(tr::now));
	_settings->setClickedCallback(std::move(settings));
	_language->setClickedCallback([=] {
		showMenu();
	});
	const auto sendClicked = [=] {
		sendText();
	};
	_send->setAccessibleName(tr::lng_send_button(tr::now));
	_send->setClickedCallback(sendClicked);
	_fieldSend->setAccessibleName(tr::lng_send_button(tr::now));
	_fieldSend->setClickedCallback(sendClicked);
	_enhance->setClickedCallback([=] {
		applyStyle(nullptr);
	});
	const auto radius = _enhance->height() / 2;
	_enhance->setFullRadius(false);
	_enhance->setCornerRadii(radius, 0, radius, 0);
	_styles->setFullRadius(false);
	_styles->setCornerRadii(0, radius, 0, radius);
	_styles->setAccessibleName(tr::lng_ai_compose_style_tooltip(tr::now));
	_styles->setClickedCallback([=] {
		showStyles();
	});
	_reset->setAccessibleName(tr::lng_dictation_original(tr::now));
	_reset->setClickedCallback([=] {
		reset();
	});
	_loading->hide();
	rpl::combine(
		tr::lng_send_button(),
		tr::lng_dictation_enhance(),
		tr::lng_dictation_enhancing()
	) | rpl::on_next([=](QString send, QString enhance, QString enhancing) {
		_sendText = std::move(send);
		_enhanceText = std::move(enhance);
		_enhancingText = std::move(enhancing);
		layout();
	}, lifetime());
	_recognizer->updates() | rpl::on_next([=] {
		refresh();
	}, lifetime());
	refresh();
}

VoiceLiveText::~VoiceLiveText() {
	cancelStyle();
}

void VoiceLiveText::place(QRect bar, int trailing) {
	_bar = bar;
	_trailing = trailing;
	layout();
}

void VoiceLiveText::pause() {
	_paused = true;
	_menu = nullptr;
	_trim = Trim();
	_drag = std::nullopt;
	refresh();
}

void VoiceLiveText::resume(float64 shift) {
	cancelStyle();
	_menu = nullptr;
	_box = Ui::BoxPointer();
	_original = std::nullopt;
	if (_fixed || _head) {
		_head = _shown;
		_kept.clear();
	} else {
		auto kept = std::vector<Unit>();
		const auto fold = [&](const Unit &unit, float64 start) {
			const auto from = start + unit.start;
			const auto till = start + unit.end;
			if (Kept(_trim, (from + till) / 2.)) {
				kept.push_back({
					.text = unit.text,
					.start = std::max(from, _trim.from) - _trim.from,
					.end = std::min(till, _trim.till) - _trim.from,
					.join = unit.join,
				});
			}
		};
		for (const auto &unit : _kept) {
			fold(unit, 0.);
		}
		for (const auto &unit : _recognizer->units()) {
			fold(unit, _start);
		}
		_kept = std::move(kept);
	}
	_fixed = std::nullopt;
	_field = nullptr;
	_paused = false;
	_start = _recognizer->resume() + shift;
	refresh();
}

void VoiceLiveText::setTrim(Trim trim, bool dragging) {
	const auto closed = dragging && _field && !_fixed;
	if (closed) {
		_field = nullptr;
	}
	if (dragging) {
		_drag = trim;
	} else {
		_trim = trim;
		_drag = std::nullopt;
	}
	auto value = composed();
	if (!closed && value.marked == _marked && value.text == _shown) {
		return;
	} else if (_styling && value.text != _shown) {
		cancelStyle();
	}
	refresh(std::move(value));
}

bool VoiceLiveText::handlesKeys() const {
	return _menu
		|| _box
		|| (_field && _field->menuShown())
		|| isAncestorOf(QApplication::focusWidget());
}

VoiceLiveText::Composed VoiceLiveText::composed() const {
	if (_fixed) {
		return { tr::marked(*_fixed), *_fixed };
	}
	const auto head = _head.value_or(QString());
	auto result = Composed{ tr::marked(head), head };
	auto runColor = 0;
	auto runStart = 0;
	const auto closeRun = [&] {
		const auto till = int(result.marked.text.size());
		if (runColor && (till > runStart)) {
			result.marked.entities.push_back({
				EntityType::Colorized,
				runStart,
				till - runStart,
				QString(QChar(runColor)),
			});
		}
	};
	const auto append = [&](const QString &text, bool join, int color) {
		if (NeedsSpace(result.marked.text, join)) {
			result.marked.text.append(QChar(' '));
		}
		if (color != runColor) {
			closeRun();
			runColor = color;
			runStart = int(result.marked.text.size());
		}
		result.marked.text.append(text);
	};
	const auto filter = _paused && !_head && (_drag || !Full(_trim));
	const auto add = [&](const Unit &unit, float64 start, int color) {
		const auto middle = start + (unit.start + unit.end) / 2.;
		const auto was = !filter || Kept(_trim, middle);
		const auto is = (filter && _drag) ? Kept(*_drag, middle) : was;
		if (!was && !is) {
			return;
		}
		append(unit.text, unit.join, (was != is) ? kMarkColor : color);
		if (was) {
			if (NeedsSpace(result.text, unit.join)) {
				result.text.append(QChar(' '));
			}
			result.text.append(unit.text);
		}
	};
	for (const auto &unit : _kept) {
		add(unit, 0., 0);
	}
	const auto &units = _recognizer->units();
	const auto stable = _recognizer->stableLength();
	if (filter) {
		auto length = 0;
		for (const auto &unit : units) {
			length += ((length && !unit.join) ? 1 : 0)
				+ int(unit.text.size());
			add(unit, _start, (length > stable) ? kDraftColor : 0);
		}
	} else if (!units.empty()) {
		const auto &text = _recognizer->text();
		const auto join = units.front().join;
		if (NeedsSpace(result.text, join)) {
			result.text.append(QChar(' '));
		}
		result.text.append(text);
		append(text.left(stable), join, 0);
		append(text.mid(stable), true, kDraftColor);
	}
	closeRun();
	return result;
}

void VoiceLiveText::refresh() {
	refresh(composed());
}

void VoiceLiveText::refresh(Composed value) {
	using State = Speech::Recognizer::State;
	const auto state = _recognizer->state();
	const auto downloading = (state == State::Downloading);
	_shown = std::move(value.text);
	_marked = std::move(value.marked);
	const auto content = _fixed
		|| (_head && !_head->isEmpty())
		|| !_kept.empty()
		|| !_recognizer->units().empty();
	if (!content
		&& (state == State::Unavailable || (_paused && !downloading))) {
		_menu = nullptr;
		hide();
		return;
	}
	if (content) {
		_text.setMarkedText(st::historyTextStyle, _marked, kTextOptions);
	} else if (downloading) {
		const auto progress = _recognizer->progress();
		_text.setText(
			st::historyTextStyle,
			tr::lng_dictation_downloading(
				tr::now,
				lt_progress,
				Ui::FormatDownloadText(progress.ready, progress.total)),
			kTextOptions);
	} else {
		_text.setText(
			st::historyTextStyle,
			tr::lng_dictation_listening(tr::now),
			kTextOptions);
	}
	if (_field && !_fixed && _field->getLastText() != _shown) {
		const auto position = _field->textCursor().position();
		_field->setTextWithTags(
			{ _shown },
			Ui::InputField::HistoryAction::Clear);
		_field->setCursorPosition(std::min(position, int(_shown.size())));
	}
	const auto base = _recognizer->language();
	_languageName = base.isEmpty()
		? tr::lng_dictation_detecting(tr::now)
		: (Core::App().speechCatalog().variants(base).size() > 1)
		? Speech::VariantName(_recognizer->variant())
		: Speech::LanguageName(base);
	const auto has = HasSendText(_shown);
	const auto enhance = _paused && (has || _original || _styling);
	_language->setVisible(!_paused);
	_send->setVisible(!_paused && has);
	_enhance->setVisible(enhance);
	_styles->setVisible(enhance);
	_reset->setVisible(_paused && _original && !_styling);
	_fieldSend->setVisible(_paused && has && !_styling);
	_loading->setVisible(_styling);
	layout();
	show();
}

void VoiceLiveText::layout() {
	if (_bar.isEmpty()) {
		return;
	}
	const auto skip = st::historyRecordLiveSkip;
	const auto buttonSkip = st::historyRecordLiveButtonSkip;
	const auto line = st::historyTextStyle.font->height;
	const auto padding = (_bar.height() - line) / 2;
	const auto width = _bar.width() - _trailing - 2 * skip;
	const auto row = _settings->height();
	const auto left = _settings->width() + buttonSkip;
	const auto inner = width
		- skip
		- (_paused ? _fieldSend->width() : skip);
	setRowText(width - left);
	_textHeight = _text.countHeight(inner);
	if (_field) {
		_field->resize(inner, _field->height());
	}
	const auto content = _field
		? _field->height()
		: std::clamp(_textHeight, line, kMaxLines * line);
	const auto field = std::max(
		content + 2 * padding,
		_paused ? _fieldSend->height() : 0);
	const auto top = row + skip;
	_textRect = QRect(skip, top + padding, inner, field - 2 * padding);
	resize(width, top + field);
	moveToRight(
		parentWidget()->width() - rect::right(_bar) + _trailing + skip,
		_bar.y() - skip - height());
	_settings->moveToLeft(0, 0);
	_language->moveToLeft(left, 0);
	_send->moveToLeft(left + _language->width() + buttonSkip, 0);
	_enhance->moveToLeft(left, 0);
	_styles->moveToLeft(left + _enhance->width(), 0);
	_reset->moveToLeft(
		left + _enhance->width() + _styles->width() + buttonSkip,
		0);
	_fieldSend->moveToRight(0, height() - _fieldSend->height());
	const auto send = _fieldSend->geometry();
	_loading->move(
		send.x() + (send.width() - _loading->width()) / 2,
		send.y() + (send.height() - _loading->height()) / 2);
	if (_field) {
		_field->moveToLeft(_textRect.x(), _textRect.y());
	}
	update();
}

void VoiceLiveText::setRowText(int available) {
	if (_paused) {
		// The button elides the full caption itself, keeping it as its name.
		_enhance->setText(
			rpl::single(_styling ? _enhancingText : _enhanceText));
		_enhance->setFullWidth(0);
		const auto reset = _reset->isHidden()
			? 0
			: (st::historyRecordLiveButtonSkip + _reset->width());
		const auto excess = _enhance->width()
			+ _styles->width()
			+ reset
			- available;
		if (excess > 0) {
			_enhance->setFullWidth(std::max(_enhance->width() - excess, 1));
		}
		return;
	}
	auto chevron = true;
	const auto language = [&](const QString &name) {
		auto text = tr::marked(name);
		if (chevron) {
			text.append(Ui::Text::IconEmoji(&st::historyRecordLiveChevron));
		}
		_language->setText(rpl::single(std::move(text)));
	};
	const auto excess = [&] {
		const auto send = _send->isHidden()
			? 0
			: (st::historyRecordLiveButtonSkip + _send->width());
		return _language->width() + send - available;
	};
	language(_languageName);
	_send->setText(rpl::single(_sendText));
	if (excess() > 0) {
		chevron = false;
		language(_languageName);
		_send->setText(rpl::single(QString()));
	}
	const auto left = excess();
	if (left > 0) {
		const auto &font = _language->st().style.font;
		language(font->elided(
			_languageName,
			font->width(_languageName) - left));
	}
}

void VoiceLiveText::showMenu() {
	if (_menu) {
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(this, _st.live.menu);
	const auto menu = _menu.get();
	const auto recognizer = _recognizer;
	const auto automatic = recognizer->automatic();
	const auto current = automatic ? QString() : recognizer->language();
	const auto variant = recognizer->variant();
	const auto check = [](bool checked) {
		return checked ? &st::mediaPlayerMenuCheck : nullptr;
	};
	const auto choose = [=](const QString &base) {
		Speech::SetEnabledLanguages({ base });
		recognizer->pick(base);
	};
	menu->addAction(tr::lng_dictation_auto_detect(tr::now), [=] {
		Speech::SetEnabledLanguages({});
		recognizer->detect();
	}, check(automatic));
	const auto add = Ui::Menu::CreateAddActionCallback(menu);
	const auto &catalog = Core::App().speechCatalog();
	for (const auto &row : catalog.list().rows) {
		const auto base = row.base;
		const auto variants = catalog.variants(base);
		if (!catalog.model(base)) {
			continue;
		} else if (variants.size() < 2) {
			menu->addAction(Speech::LanguageName(base), [=] {
				choose(base);
			}, check(base == current));
			continue;
		}
		add({
			.text = Speech::LanguageName(base),
			.handler = nullptr,
			.icon = check(base == current),
			.fillSubmenu = [&](not_null<Ui::PopupMenu*> submenu) {
				for (const auto &code : variants) {
					submenu->addAction(Speech::VariantName(code), [=] {
						Speech::SetPickedVariant(base, code);
						choose(base);
					}, check(base == current
						&& !code.compare(variant, Qt::CaseInsensitive)));
				}
			},
		});
	}
	popupMenu(_language);
}

void VoiceLiveText::popupMenu(not_null<QWidget*> anchor) {
	const auto menu = _menu.get();
	menu->setForcedOrigin(Ui::PanelAnimation::Origin::BottomLeft);
	if (menu->prepareGeometryFor(anchor->mapToGlobal(QPoint()))) {
		const auto shadow = Ui::BoxShadow::ExtendFor(menu->st().shadow);
		menu->move(menu->pos() - QPoint(shadow.left(), shadow.bottom()));
		menu->popupPrepared();
	}
}

void VoiceLiveText::sendText() {
	const auto text = _field ? _field->getLastText() : _shown;
	if (_styling || !HasSendText(text)) {
		return;
	}
	crl::on_main(this, [=, submit = _submit] {
		submit(text);
	});
}

void VoiceLiveText::startEditing(QPoint point) {
	const auto line = st::historyTextStyle.font->height;
	const auto scroll = std::max(_textHeight - _textRect.height(), 0);
	_field = base::make_unique_q<Ui::InputField>(
		this,
		_st.live.field,
		Ui::InputField::Mode::MultiLine,
		nullptr,
		_shown);
	const auto field = _field.get();
	field->setMinHeight(line);
	field->setMaxHeight(kMaxLines * line);
	field->setSubmitSettings(Core::App().settings().sendSubmitWay());
	field->changes() | rpl::on_next([=] {
		const auto text = field->getLastText();
		if (text != _shown) {
			_fixed = text;
			refresh();
		}
	}, field->lifetime());
	field->heightChanges() | rpl::on_next([=] {
		layout();
	}, field->lifetime());
	field->submits() | rpl::on_next([=] {
		sendText();
	}, field->lifetime());
	layout();
	field->show();
	field->scrollTo(scroll);
	const auto raw = field->rawTextEdit();
	field->setTextCursor(
		raw->cursorForPosition(raw->viewport()->mapFrom(this, point)));
	field->setFocusFast();
	update();
}

void VoiceLiveText::showStyles() {
	if (_menu || _styling) {
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(this, _st.live.menu);
	const auto menu = _menu.get();
	menu->addAction(tr::lng_dictation_all_styles(tr::now), [=] {
		showStylesBox();
	});
	const auto session = &_show->session();
	for (const auto &tone : session->data().aiComposeTones().list()) {
		if (tone.title.isEmpty()) {
			continue;
		}
		auto item = base::make_unique_q<Ui::Menu::Action>(
			menu->menu(),
			menu->st().menu,
			tone.title,
			[=, tone = tone] { applyStyle(&tone); },
			nullptr,
			nullptr);
		if (tone.emojiId) {
			auto text = Data::SingleCustomEmoji(tone.emojiId);
			text.append(QChar(' ')).append(tone.title);
			const auto context = Core::TextContext({
				.session = session,
				.repaint = [raw = item.get()] { raw->update(); },
			});
			item->setMarkedText(std::move(text), QString(), context);
		}
		menu->addAction(std::move(item));
	}
	menu->addAction(tr::lng_dictation_enhance(tr::now), [=] {
		applyStyle(nullptr);
	});
	popupMenu(_enhance);
}

void VoiceLiveText::showStylesBox() {
	_field = nullptr;
	const auto source = _shown;
	const auto fixed = _fixed || _head;
	_box = _show->show(Box(ComposeAiBox, ComposeAiBoxArgs{
		.session = &_show->session(),
		.text = tr::marked(source),
		.apply = crl::guard(this, [=](TextWithEntities result) {
			styled(result.text, source, fixed);
		}),
	}));
	refresh();
}

void VoiceLiveText::applyStyle(const Data::AiComposeTone *tone) {
	const auto source = _original.value_or(_shown);
	if (_styling || source.trimmed().isEmpty()) {
		return;
	}
	_field = nullptr;
	const auto fixed = _original ? _originalFixed : (_fixed || _head);
	auto request = Api::ComposeWithAi::Request{ .text = tr::marked(source) };
	if (!tone) {
		request.setDefaultTone(u"voice"_q);
	} else if (tone->isDefault) {
		request.setDefaultTone(tone->defaultType);
	} else {
		request.setCustomTone(tone->id, tone->accessHash);
	}
	const auto started = crl::now();
	const auto done = [=](Api::ComposeWithAi::Result &&result) {
		_styleRequestId = 0;
		const auto text = result.resultText.text;
		if (text.trimmed().isEmpty()) {
			styleFailed(QString());
			return;
		}
		_styleTimer.setCallback([=] {
			cancelStyle();
			styled(text, source, fixed);
		});
		_styleTimer.callOnce(
			std::max(started + kStyleMinBusy - crl::now(), crl::time(0)));
	};
	const auto fail = [=](const MTP::Error &error) {
		_styleRequestId = 0;
		if (MTP::IgnoreError(error)) {
			cancelStyle();
			refresh();
		} else {
			styleFailed(error.type());
		}
	};
	_styling = true;
	_styleTimer.setCallback([=] {
		styleFailed(QString());
	});
	_styleTimer.callOnce(kStyleTimeout);
	_styleRequestId = _show->session().api().composeWithAi().request(
		std::move(request),
		crl::guard(this, done),
		crl::guard(this, fail));
	refresh();
}

void VoiceLiveText::styled(
		const QString &text,
		const QString &source,
		bool fixed) {
	if (!_original) {
		_original = source;
		_originalFixed = fixed;
	}
	_field = nullptr;
	_fixed = text;
	refresh();
}

void VoiceLiveText::styleFailed(const QString &error) {
	cancelStyle();
	ShowComposeAiError(_show, error);
	refresh();
}

void VoiceLiveText::cancelStyle() {
	_styleTimer.cancel();
	if (const auto requestId = base::take(_styleRequestId)) {
		_show->session().api().composeWithAi().cancel(requestId);
	}
	_styling = false;
}

void VoiceLiveText::reset() {
	if (!_original || _styling) {
		return;
	}
	_field = nullptr;
	const auto original = base::take(_original);
	_fixed = _originalFixed ? original : std::nullopt;
	refresh();
}

void VoiceLiveText::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto top = _settings->height() + st::historyRecordLiveSkip;
	const auto field = QRect(0, top, width(), height() - top);
	const auto radius = _st.live.radius;
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(_st.bg);
		p.drawEllipse(_settings->geometry());
		if (!_reset->isHidden()) {
			p.drawEllipse(_reset->geometry());
		}
		p.drawRoundedRect(field, radius, radius);
	}
	if (_field) {
		return;
	}
	const auto draft = QPen(anim::with_alpha(_st.durationFg->c, kDraftOpacity));
	const auto mark = QPen(_st.cancelActive);
	auto colors = std::array{
		Ui::Text::SpecialColor{ &draft, &draft },
		Ui::Text::SpecialColor{ &mark, &mark },
	};
	p.setPen(_shown.isEmpty() ? _st.cancel : _st.durationFg);
	p.setClipRect(_textRect);
	_text.draw(p, {
		.position = QPoint(
			_textRect.x(),
			_textRect.y() - std::max(_textHeight - _textRect.height(), 0)),
		.outerWidth = width(),
		.availableWidth = _textRect.width(),
		.colors = colors,
		.useFullWidth = true,
	});
}

void VoiceLiveText::mousePressEvent(QMouseEvent *e) {
	if (_paused
		&& !_field
		&& !_styling
		&& !_shown.isEmpty()
		&& (e->button() == Qt::LeftButton)
		&& _textRect.contains(e->pos())) {
		startEditing(e->pos());
	} else {
		RpWidget::mousePressEvent(e);
	}
}

} // namespace HistoryView::Controls
