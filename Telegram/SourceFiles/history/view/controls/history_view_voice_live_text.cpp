/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_voice_live_text.h"

#include "api/api_compose_with_ai.h"
#include "api/api_transcribes.h"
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
#include "history/history_item_transcription.h"
#include "history/view/controls/history_view_voice_record_button.h"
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
#include "ui/text/text_utilities.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/menu/menu_action.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/fade_wrap.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"
#include "apiwrap.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_history_view_voice_record_bar.h"
#include "styles/style_media_player.h"

#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>

namespace HistoryView::Controls {
namespace {

constexpr auto kMaxLines = 6;
constexpr auto kStyleMinBusy = crl::time(900);
constexpr auto kStyleTimeout = crl::time(25000);
constexpr auto kAppearDuration = crl::time(210);
constexpr auto kAppearScale = 0.94;
constexpr auto kHeightDuration = crl::time(320);
constexpr auto kPillDuration = crl::time(140);
constexpr auto kSendDelay = crl::time(70);
constexpr auto kSendDuration = crl::time(100);
constexpr auto kSendScale = 0.6;
constexpr auto kEnhanceDelay = crl::time(170);
constexpr auto kEnhanceDuration = crl::time(100);
constexpr auto kRowDuration = kEnhanceDelay + kEnhanceDuration;
constexpr auto kShimmerDuration = crl::time(1000);
constexpr auto kFillDuration = crl::time(250);
constexpr auto kCompleteDuration = kFillDuration + kSendDuration;
constexpr auto kRebuildBase = crl::time(700);
constexpr auto kRebuildLine = crl::time(70);
constexpr auto kRebuildMin = crl::time(800);
constexpr auto kRebuildMax = crl::time(1200);
constexpr auto kGlowRest = 0.35;
constexpr auto kGlowStep = 0.02;
constexpr auto kGlowSteps = 4;
constexpr auto kMaxTranscriptionLength = 8192;
constexpr auto kMaxTranscriptionUnits = 2048;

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

[[nodiscard]] float64 Middle(const Unit &unit, float64 start) {
	return start + (unit.start + unit.end) / 2.;
}

void AppendKept(
		std::vector<Unit> &to,
		const std::vector<Unit> &units,
		float64 start,
		VoiceLiveText::Trim trim,
		float64 origin) {
	for (const auto &unit : units) {
		const auto from = start + unit.start;
		const auto till = std::min(start + unit.end, trim.till);
		if (Kept(trim, Middle(unit, start))) {
			to.push_back({
				.text = unit.text,
				.start = (from > trim.from) ? std::max(from - origin, 0.) : 0.,
				.end = std::max(till - origin, 0.),
				.join = unit.join,
			});
		}
	}
}

[[nodiscard]] crl::time RebuildDuration(int lines) {
	return std::clamp(
		kRebuildBase + kRebuildLine * lines,
		kRebuildMin,
		kRebuildMax);
}

void PaintGlow(
		QPainter &p,
		QRect field,
		int radius,
		const QColor &color,
		float64 strength) {
	auto hq = PainterHighQualityEnabler(p);
	const auto line = float64(st::lineWidth);
	p.setBrush(Qt::NoBrush);
	for (auto i = 0; i != kGlowSteps; ++i) {
		const auto inset = line * (i + 0.5);
		const auto alpha = strength * (kGlowSteps - i) / kGlowSteps;
		p.setPen(QPen(anim::with_alpha(color, alpha), line));
		p.drawRoundedRect(
			QRectF(field).marginsRemoved({ inset, inset, inset, inset }),
			radius - inset,
			radius - inset);
	}
}

[[nodiscard]] QImage CaptionInk(not_null<Ui::RoundButton*> button) {
	const auto ratio = style::DevicePixelRatio();
	const auto render = [&](QColor color) {
		auto result = QImage(
			button->size() * ratio,
			QImage::Format_ARGB32_Premultiplied);
		result.setDevicePixelRatio(ratio);
		result.fill(Qt::transparent);
		button->setTextFgOverride(color);
		auto p = QPainter(&result);
		button->render(&p, QPoint(), QRegion(), QWidget::RenderFlags());
		p.end();
		return result;
	};
	const auto dark = render(QColor(0, 0, 0));
	auto result = render(QColor(255, 255, 255));
	button->setTextFgOverride(std::nullopt);
	const auto ink = reinterpret_cast<QRgb*>(result.bits());
	const auto base = reinterpret_cast<const QRgb*>(dark.constBits());
	const auto count = result.width() * result.height();
	for (auto i = 0; i != count; ++i) {
		const auto alpha = std::max(qGreen(ink[i]) - qGreen(base[i]), 0);
		ink[i] = qRgba(alpha, alpha, alpha, alpha);
	}
	return result;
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

std::unique_ptr<Data::Draft> TakeHeldDraft(
		not_null<History*> history,
		Data::DraftKey key,
		not_null<const Ui::InputField*> field) {
	const auto draft = history->draft(key);
	auto result = (draft && !draft->textWithTags.text.isEmpty())
		? std::make_unique<Data::Draft>(*draft)
		: nullptr;
	history->clearDraft(key);
	if (result) {
		result->textWithTags = JoinDraftTexts(
			result->textWithTags,
			field->getTextWithTags());
	}
	return result;
}

HistoryTranscription ComposeTranscription(
		const VoiceLiveText::Dictation &dictation,
		not_null<const Speech::Recognizer*> recognizer) {
	if (!recognizer->succeeded() || recognizer->overflowed()) {
		return {};
	}
	const auto &trim = dictation.trim;
	const auto origin = dictation.origin;
	auto units = std::vector<Unit>();
	AppendKept(units, dictation.kept, 0., trim, origin);
	const auto prefix = int(units.size());
	AppendKept(units, recognizer->units(), dictation.start, trim, origin);
	const auto filtered = !Full(trim);
	auto result = HistoryTranscription();
	auto &text = result.text;
	auto time = 0;
	for (auto i = 0, count = int(units.size()); i != count; ++i) {
		const auto &unit = units[i];
		const auto space = (filtered || i <= prefix)
			? NeedsSpace(text, unit.join)
			: !unit.join;
		if (space) {
			text.append(QChar(' '));
		}
		auto range = Api::AppendTranscriptionUnit(
			text,
			unit.text,
			unit.start,
			unit.end);
		time = std::max(time, range.startMs);
		range.startMs = time;
		range.endMs = std::max(time, range.endMs);
		result.units.push_back(range);
	}
	if (!HasSendText(text)
		|| int(text.size()) > kMaxTranscriptionLength
		|| int(result.units.size()) > kMaxTranscriptionUnits) {
		return {};
	}
	return result;
}

VoiceLiveText::VoiceLiveText(
	not_null<Ui::RpWidget*> parent,
	std::shared_ptr<ChatHelpers::Show> show,
	const style::RecordBar &st,
	not_null<Speech::Recognizer*> recognizer,
	not_null<VoiceRecordButton*> level,
	Fn<void()> settings,
	Fn<void(QString)> send,
	bool allowAi)
: RpWidget(parent)
, _show(std::move(show))
, _st(st)
, _recognizer(recognizer)
, _submit(std::move(send))
, _settings(Ui::CreateChild<Ui::FadeWrap<Ui::IconButton>>(
	this,
	object_ptr<Ui::IconButton>(this, st.live.settings),
	kAppearScale))
, _language(Ui::CreateChild<Ui::FadeWrap<Ui::RoundButton>>(
	this,
	object_ptr<Ui::RoundButton>(
		this,
		rpl::single(QString()),
		st.live.language),
	kAppearScale))
, _send(Ui::CreateChild<Ui::FadeWrap<Ui::RoundButton>>(
	this,
	object_ptr<Ui::RoundButton>(
		this,
		rpl::single(QString()),
		st.live.send)))
, _fieldSend(Ui::CreateChild<Ui::FadeWrap<Ui::IconButton>>(
	this,
	object_ptr<Ui::IconButton>(this, st.live.fieldSend),
	kSendScale))
, _enhance(Ui::CreateChild<Ui::FadeWrap<Ui::RoundButton>>(
	this,
	object_ptr<Ui::RoundButton>(
		this,
		rpl::single(QString()),
		st.live.enhance)))
, _styles(Ui::CreateChild<Ui::FadeWrap<Ui::RoundButton>>(
	this,
	object_ptr<Ui::RoundButton>(
		this,
		rpl::single(QString()),
		st.live.styles)))
, _reset(Ui::CreateChild<Ui::IconButton>(this, st.live.reset))
, _loading(Info::Statistics::InfiniteRadialAnimationWidget(
	this,
	st.live.fieldSend.height / 2,
	&st.live.loading))
, _shimmer(Ui::CreateChild<Ui::RpWidget>(_enhance->entity()))
, _effects([=] { update(_textRect); })
, _glow(kGlowRest)
, _allowAi(allowAi) {
	const auto circle = [=](not_null<Ui::RpWidget*> button) {
		button->paintOn([=](QPainter &p) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(_st.bg);
			p.drawEllipse(button->rect());
		});
	};
	const auto gear = _settings->entity();
	circle(gear);
	gear->setAccessibleName(tr::lng_settings_transcription(tr::now));
	gear->setClickedCallback(std::move(settings));
	_settings->toggle(true, anim::type::instant);
	_language->entity()->setClickedCallback([=] {
		showMenu();
	});
	const auto sendClicked = [=] {
		sendText();
	};
	_send->setDuration(kPillDuration);
	_send->entity()->setAccessibleName(tr::lng_send_button(tr::now));
	_send->entity()->setClickedCallback(sendClicked);
	_fieldSend->setDuration(kSendDuration);
	_fieldSend->entity()->setAccessibleName(tr::lng_send_button(tr::now));
	_fieldSend->entity()->setClickedCallback(sendClicked);
	const auto left = _enhance->entity();
	left->setClickedCallback([=] {
		applyStyle(nullptr);
	});
	const auto radius = left->height() / 2;
	left->setFullRadius(false);
	left->setCornerRadii(radius, 0, radius, 0);
	const auto right = _styles->entity();
	right->setFullRadius(false);
	right->setCornerRadii(0, radius, 0, radius);
	right->setAccessibleName(tr::lng_ai_compose_style_tooltip(tr::now));
	right->setClickedCallback([=] {
		showStyles();
	});
	circle(_reset);
	_reset->setAccessibleName(tr::lng_dictation_original(tr::now));
	_reset->setClickedCallback([=] {
		reset();
	});
	_loading->hide();
	_shimmer->setAttribute(Qt::WA_TransparentForMouseEvents);
	_shimmer->hide();
	_shimmer->paintOn([=](QPainter &p) {
		paintShimmer(p);
	});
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
		animateText();
	}, lifetime());
	level->paintRequest() | rpl::to_empty | rpl::on_next([=] {
		updateGlow(level->currentLevel());
	}, lifetime());
	refresh();
	anim::Disables() | rpl::on_next([=](bool disabled) {
		if (disabled) {
			settle();
		}
		updateShimmer();
	}, lifetime());
}

VoiceLiveText::~VoiceLiveText() {
	cancelStyle();
}

void VoiceLiveText::place(QRect bar, int trailing) {
	const auto first = _bar.isEmpty();
	const auto measure = (bar.size() != _bar.size())
		|| (trailing != _trailing);
	_bar = bar;
	_trailing = trailing;
	if (measure) {
		layout();
	} else {
		updateGeometry();
	}
	if (first && !_bar.isEmpty() && !isHidden() && !anim::Disabled()) {
		_settings->setOpacity(0.);
		_language->setOpacity(0.);
		_appearAnimation.start([=](float64 value) {
			_settings->setOpacity(value);
			_language->setOpacity(value);
			updateGeometry();
		}, 0., 1., kAppearDuration, anim::sineInOut);
	}
}

void VoiceLiveText::pause() {
	settle();
	_paused = true;
	_menu = nullptr;
	_trim = Trim();
	_origin = 0.;
	_drag = std::nullopt;
	if (!anim::Disabled()) {
		_glowAnimation.start([=] {
			updateGlowArea();
		}, 1., 0., kPillDuration);
	}
	refresh();
}

void VoiceLiveText::resume(float64 shift) {
	settle();
	cancelStyle();
	_menu = nullptr;
	_box = Ui::BoxPointer();
	_original = std::nullopt;
	if (_fixed || _head) {
		_head = _shown;
		_kept.clear();
	} else {
		if (!_recognizer->succeeded()) {
			_uncertain = true;
		}
		auto kept = std::vector<Unit>();
		AppendKept(kept, _kept, 0., _trim, _origin);
		AppendKept(kept, _recognizer->units(), _start, _trim, _origin);
		_kept = std::move(kept);
	}
	_fixed = std::nullopt;
	_field = nullptr;
	_paused = false;
	_cut = false;
	_start = _recognizer->resume() + shift;
	if (!anim::Disabled()) {
		_glowAnimation.start([=] {
			updateGlowArea();
		}, 0., 1., kPillDuration);
	}
	refresh();
}

void VoiceLiveText::setTrim(Trim trim, bool dragging) {
	const auto closed = dragging && _field && !_fixed;
	if (closed) {
		_field = nullptr;
	}
	if (_cut) {
		_uncertain = true;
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
	_rebuild.clear();
	const auto fade = !closed
		&& !_field
		&& !isHidden()
		&& !anim::Disabled()
		&& (value.marked != _marked);
	if (fade) {
		_effects.capture(_text, extentWindow(currentExtent()), textPalette());
	}
	refresh(std::move(value));
	if (!fade) {
		_effects.clear();
		return;
	}
	_effects.blend(_text, extentWindow(_to), textPalette());
}

void VoiceLiveText::trimApplied(float64 origin) {
	if (_drag) {
		_uncertain = true;
	}
	_cut = true;
	_origin = origin;
}

std::optional<QString> VoiceLiveText::editedText() const {
	return (_fixed || _head) ? std::make_optional(_shown) : std::nullopt;
}

void VoiceLiveText::restoreEditedText(QString text) {
	_fixed = std::move(text);
	refresh();
}

rpl::producer<> VoiceLiveText::edits() const {
	return _edits.events();
}

std::optional<VoiceLiveText::Dictation> VoiceLiveText::dictation() const {
	if (_fixed
		|| _head
		|| _drag
		|| _uncertain
		|| !_recognizer->downloaded()) {
		return std::nullopt;
	}
	return Dictation{
		.kept = _kept,
		.trim = _paused ? _trim : Trim(),
		.origin = _paused ? _origin : 0.,
		.start = _start,
	};
}

bool VoiceLiveText::handlesKeys() const {
	return _menu
		|| _box
		|| (_field && _field->menuShown())
		|| isAncestorOf(QApplication::focusWidget());
}

base::unique_qptr<Ui::RpWidget> VoiceLiveText::createGhost() {
	if (isHidden() || anim::Disabled()) {
		return nullptr;
	}
	const auto skip = st::historyRecordLiveSkip;
	const auto image = Ui::GrabWidget(this);
	const auto origin = QPointF(width() / 2., height());
	auto result = base::make_unique_q<Ui::RpWidget>(parentWidget());
	const auto raw = result.get();
	raw->setAttribute(Qt::WA_TransparentForMouseEvents);
	raw->setGeometry(geometry().marginsAdded({ 0, 0, 0, skip }));
	raw->stackUnder(this);
	raw->show();
	const auto animation
		= raw->lifetime().make_state<Ui::Animations::Simple>();
	raw->paintOn([=](QPainter &p) {
		const auto shown = animation->value(0.);
		const auto scale = kAppearScale + (1. - kAppearScale) * shown;
		auto hq = PainterHighQualityEnabler(p);
		p.setOpacity(shown);
		p.translate(origin + QPointF(0., skip * (1. - shown)));
		p.scale(scale, scale);
		p.translate(-origin);
		p.drawPixmap(0, 0, image);
	});
	animation->start([=](float64 value) {
		if (value > 0.) {
			raw->update();
		} else {
			delete raw;
		}
	}, 1., 0., st::universalDuration, anim::sineInOut);
	return result;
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
	const auto add = [&](const Unit &unit, float64 start) {
		const auto middle = Middle(unit, start);
		const auto was = !filter || Kept(_trim, middle);
		const auto is = (filter && _drag) ? Kept(*_drag, middle) : was;
		if (!was && !is) {
			return;
		}
		append(
			unit.text,
			unit.join,
			(was != is) ? kLiveTextMarkColor : 0);
		if (was) {
			if (NeedsSpace(result.text, unit.join)) {
				result.text.append(QChar(' '));
			}
			result.text.append(unit.text);
		}
	};
	for (const auto &unit : _kept) {
		add(unit, 0.);
	}
	const auto &units = _recognizer->units();
	if (filter) {
		for (const auto &unit : units) {
			add(unit, _start);
		}
	} else if (!units.empty()) {
		const auto &text = _recognizer->text();
		const auto join = units.front().join;
		if (NeedsSpace(result.text, join)) {
			result.text.append(QChar(' '));
		}
		result.text.append(text);
		append(text, join, 0);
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
	_shown = std::move(value.text);
	_marked = std::move(value.marked);
	const auto content = _fixed
		|| (_head && !_head->isEmpty())
		|| !_kept.empty()
		|| !_recognizer->units().empty();
	if (!_recognizer->downloaded()
		|| (!content && (state == State::Unavailable || _paused))) {
		_menu = nullptr;
		hide();
		return;
	}
	if (content) {
		_text.setMarkedText(st::historyTextStyle, _marked, kTextOptions);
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
	_reset->setVisible(_paused && _original && !_styling);
	layout();
	updateRow();
	show();
}

void VoiceLiveText::animateText() {
	const auto arrived = crl::now();
	auto value = composed();
	if (value.marked == _marked) {
		refresh(std::move(value));
		return;
	}
	_rebuild.clear();
	const auto animated = [&] {
		return !_field
			&& !isHidden()
			&& !_textRect.isEmpty()
			&& !anim::Disabled();
	};
	const auto before = _marked.text;
	const auto after = value.marked.text;
	const auto replaced = !after.isEmpty()
		&& LiveTextEffects::Replaced(before, after);
	const auto captured = replaced && animated();
	if (captured) {
		_effects.captureShown(
			_text,
			extentWindow(currentExtent()),
			textPalette());
	}
	refresh(std::move(value));
	if (!animated()
		|| after.isEmpty()
		|| (after == before)
		|| (replaced && !captured)) {
		_effects.clear();
	} else if (replaced) {
		_effects.blend(_text, textWindow(), textPalette());
	} else {
		_effects.recognized(
			_text,
			before,
			after,
			arrived,
			textWindow(),
			textPalette());
	}
}

void VoiceLiveText::layout() {
	if (_bar.isEmpty()) {
		return;
	}
	const auto skip = st::historyRecordLiveSkip;
	const auto line = st::historyTextStyle.font->height;
	const auto padding = (_bar.height() - line) / 2;
	const auto width = _bar.width() - _trailing - 2 * skip;
	const auto inner = width
		- skip
		- (_paused ? _fieldSend->width() : skip);
	if (inner != _textRect.width()) {
		_effects.clear();
		_rebuild.clear();
	}
	setRowText(
		width - _settings->width() - st::historyRecordLiveButtonSkip);
	updateShimmer();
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
	const auto to = Extent{
		.height = field,
		.scroll = std::max(_textHeight - (field - 2 * padding), 0),
	};
	if (!_to.height || _field || isHidden() || anim::Disabled()) {
		_heightAnimation.stop();
		_from = _to = to;
	} else if (_to != to) {
		_from = currentExtent();
		_to = to;
		if (!extentWindow(_from).intersects(extentWindow(_to))) {
			_from.scroll = _to.scroll;
		}
		if (!_rebuildAnimation.animating()) {
			_heightAnimation.start([=] {
				updateGeometry();
			}, 0., 1., kHeightDuration, anim::easeOutCubic);
		}
	}
	updateGeometry();
}

void VoiceLiveText::updateGeometry() {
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
	const auto field = currentExtent().height;
	const auto top = row + skip;
	const auto rise = anim::interpolate(skip, 0, _appearAnimation.value(1.));
	_textRect = QRect(skip, top + padding, inner, field - 2 * padding);
	resize(width, top + field);
	moveToRight(
		parentWidget()->width() - rect::right(_bar) + _trailing + skip,
		_bar.y() - skip - height() + rise);
	const auto language = _language->entity()->width();
	const auto enhance = _enhance->entity()->width();
	_settings->moveToLeft(0, 0);
	_language->moveToLeft(left, 0);
	_send->moveToLeft(left + language + buttonSkip, 0);
	_enhance->moveToLeft(left, 0);
	_styles->moveToLeft(left + enhance, 0);
	_reset->moveToLeft(
		left + enhance + _styles->entity()->width() + buttonSkip,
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

VoiceLiveText::Extent VoiceLiveText::currentExtent() const {
	const auto progress = _rebuildAnimation.animating()
		? LiveTextRebuild::Curve(
			_rebuildAnimation.value(0.) / _rebuildDuration)
		: _heightAnimation.value(1.);
	return {
		.height = anim::interpolate(_from.height, _to.height, progress),
		.scroll = anim::interpolate(_from.scroll, _to.scroll, progress),
	};
}

QRect VoiceLiveText::fieldRect() const {
	const auto top = _settings->height() + st::historyRecordLiveSkip;
	return QRect(0, top, width(), height() - top);
}

QRect VoiceLiveText::textWindow() const {
	return extentWindow(currentExtent()).united(extentWindow(_to));
}

QRect VoiceLiveText::extentWindow(Extent extent) const {
	const auto line = st::historyTextStyle.font->height;
	const auto padding = (_bar.height() - line) / 2;
	return QRect(
		0,
		extent.scroll,
		_textRect.width(),
		extent.height - 2 * padding);
}

LiveTextPalette VoiceLiveText::textPalette() const {
	return {
		.text = (_shown.isEmpty() ? _st.cancel : _st.durationFg)->c,
		.accent = _st.cancelActive->c,
	};
}

void VoiceLiveText::updateGlow(float64 level) {
	const auto glow = kGlowRest + (1. - kGlowRest) * level;
	if (_paused
		|| isHidden()
		|| anim::Disabled()
		|| std::abs(glow - _glow) < kGlowStep) {
		return;
	}
	_glow = glow;
	updateGlowArea();
}

void VoiceLiveText::updateGlowArea() {
	const auto field = fieldRect();
	const auto band = kGlowSteps * st::lineWidth;
	const auto radius = _st.live.radius;
	update(QRegion(field)
		- QRegion(field.marginsRemoved({ radius, band, radius, band }))
		- QRegion(field.marginsRemoved({ band, radius, band, radius }))
		- QRegion(_textRect));
}

void VoiceLiveText::updateRow() {
	if (_rowAnimation.animating()) {
		return;
	} else if (_language->toggled() != _paused
		|| isHidden()
		|| anim::Disabled()) {
		toggleRow(false);
		return;
	}
	toggleRow(true);
	const auto from = _paused ? 0. : 1.;
	_rowAnimation.start([=](float64 value) {
		animateRow(value);
	}, from, 1. - from, kRowDuration);
	animateRow(from);
}

void VoiceLiveText::toggleRow(bool starting) {
	const auto has = HasSendText(_shown);
	const auto enhance = _allowAi
		&& _paused
		&& (has || _original || _styling);
	const auto instant = anim::type::instant;
	const auto fade = (_paused || starting || isHidden() || anim::Disabled())
		? instant
		: anim::type::normal;
	const auto toggle = [&](
			Ui::FadeWrap<Ui::RpWidget> *wrap,
			bool shown,
			anim::type animated) {
		if (shown || !starting) {
			wrap->toggle(shown, animated);
		}
	};
	toggle(_language, !_paused, instant);
	toggle(_send, !_paused && has, fade);
	toggle(_enhance, enhance, instant);
	toggle(_styles, enhance, instant);
	toggle(
		_fieldSend,
		_paused && has && !loadingShown(),
		((completionTime() < kCompleteDuration)
			? anim::type::normal
			: instant));
	_loading->setVisible(loadingShown());
}

void VoiceLiveText::animateRow(float64 paused) {
	const auto time = paused * kRowDuration;
	const auto part = [&](crl::time delay, crl::time duration) {
		return std::clamp((time - delay) / duration, 0., 1.);
	};
	const auto listening = 1. - part(0, kPillDuration);
	const auto enhance = part(kEnhanceDelay, kEnhanceDuration);
	_language->setOpacity(listening);
	_send->setOpacity(listening);
	_fieldSend->setOpacity(part(kSendDelay, kSendDuration));
	_enhance->setOpacity(enhance);
	_styles->setOpacity(enhance);
	if (!_rowAnimation.animating()) {
		finishRow();
	}
}

void VoiceLiveText::finishRow() {
	const auto wraps = std::array<Ui::FadeWrap<Ui::RpWidget>*, 6>{
		_settings,
		_language,
		_send,
		_fieldSend,
		_enhance,
		_styles,
	};
	for (const auto wrap : wraps) {
		wrap->finishAnimating()->setOpacity(1.);
	}
	toggleRow(false);
}

void VoiceLiveText::settle() {
	_appearAnimation.stop();
	_rowAnimation.stop();
	_heightAnimation.stop();
	_glowAnimation.stop();
	_rebuildAnimation.stop();
	_from = _to;
	_effects.clear();
	_rebuild.clear();
	finishRow();
	updateGeometry();
}

bool VoiceLiveText::loadingShown() const {
	return _styling || (completionTime() < kFillDuration);
}

float64 VoiceLiveText::completionTime() const {
	return _completing
		? _rebuildAnimation.value(kCompleteDuration)
		: kCompleteDuration;
}

void VoiceLiveText::paintCompletion(QPainter &p) {
	const auto time = completionTime();
	const auto fill = std::min(time / kFillDuration, 1.);
	const auto fade = std::clamp(
		(time - kFillDuration) / kSendDuration,
		0.,
		1.);
	const auto &spinner = _st.live.loading;
	const auto slot = QRectF(_loading->geometry());
	const auto radius = (slot.width() - spinner.thickness)
		/ 2.
		* anim::easeOutCubic(1., fill);
	const auto opacity = p.opacity();
	auto hq = PainterHighQualityEnabler(p);
	p.setOpacity(opacity * (1. - fade));
	p.setPen(Qt::NoPen);
	p.setBrush(spinner.color);
	p.drawEllipse(slot.center(), radius, radius);
	p.setOpacity(opacity);
}

void VoiceLiveText::updateShimmer() {
	if (!_styling || isHidden() || anim::Disabled()) {
		_glare.animation.stop();
		_glare.glare = {};
		_shimmerMask = QImage();
		_shimmerFrame = QImage();
		_shimmer->hide();
		return;
	}
	const auto button = _enhance->entity();
	if (!_glare.animation.animating()) {
		_glare.validate(
			_st.cancelActive->c,
			[=] { _shimmer->update(); },
			0,
			kShimmerDuration);
	}
	const auto ratio = style::DevicePixelRatio();
	if (_shimmerMask.size() != button->size() * ratio) {
		_shimmerMask = CaptionInk(button);
		_shimmerFrame = QImage(
			QSize(_glare.width, button->height()) * ratio,
			QImage::Format_ARGB32_Premultiplied);
		_shimmerFrame.setDevicePixelRatio(ratio);
		_shimmer->resize(button->size());
	}
	_shimmer->show();
}

void VoiceLiveText::paintShimmer(QPainter &p) {
	if (!_glare.glare.birthTime || _shimmerFrame.isNull()) {
		return;
	}
	const auto width = _glare.width;
	const auto x = anim::interpolate(
		-width,
		_shimmer->width() + width,
		_glare.progress(crl::now()));
	_shimmerFrame.fill(Qt::transparent);
	auto q = QPainter(&_shimmerFrame);
	q.drawTiledPixmap(0, 0, width, _shimmer->height(), _glare.pixmap);
	q.setCompositionMode(QPainter::CompositionMode_DestinationIn);
	q.drawImage(-x, 0, _shimmerMask);
	q.end();
	p.drawImage(x, 0, _shimmerFrame);
}

void VoiceLiveText::setRowText(int available) {
	if (_paused) {
		if (!_allowAi) {
			return;
		}
		// The button elides the full caption itself, keeping it as its name.
		const auto enhance = _enhance->entity();
		enhance->setText(
			rpl::single(_styling ? _enhancingText : _enhanceText));
		enhance->setFullWidth(0);
		const auto reset = _reset->isHidden()
			? 0
			: (st::historyRecordLiveButtonSkip + _reset->width());
		const auto excess = enhance->width()
			+ _styles->entity()->width()
			+ reset
			- available;
		if (excess > 0) {
			enhance->setFullWidth(std::max(enhance->width() - excess, 1));
		}
		return;
	}
	const auto pill = _language->entity();
	const auto send = _send->entity();
	auto chevron = true;
	const auto language = [&](const QString &name) {
		auto text = tr::marked(name);
		if (chevron) {
			text.append(Ui::Text::IconEmoji(&st::historyRecordLiveChevron));
		}
		pill->setText(rpl::single(std::move(text)));
	};
	const auto excess = [&] {
		const auto width = HasSendText(_shown)
			? (st::historyRecordLiveButtonSkip + send->width())
			: 0;
		return pill->width() + width - available;
	};
	language(_languageName);
	send->setText(rpl::single(_sendText));
	if (excess() > 0) {
		chevron = false;
		language(_languageName);
		send->setText(rpl::single(QString()));
	}
	const auto left = excess();
	if (left > 0) {
		const auto &font = pill->st().style.font;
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
	_effects.clear();
	_rebuild.clear();
	const auto line = st::historyTextStyle.font->height;
	const auto scroll = _to.scroll;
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
			_edits.fire({});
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
	if (!_allowAi || _menu || _styling || !_paused) {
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
	if (!_allowAi) {
		return;
	}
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
	if (!_allowAi || _styling || !_paused || source.trimmed().isEmpty()) {
		return;
	}
	_field = nullptr;
	_completing = false;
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
	swapText([&] {
		if (!_original) {
			_original = source;
			_originalFixed = fixed;
		}
		_fixed = text;
	});
	_edits.fire({});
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
	updateShimmer();
}

void VoiceLiveText::reset() {
	if (!_original || _styling) {
		return;
	}
	swapText([&] {
		const auto original = base::take(_original);
		_fixed = _originalFixed ? original : std::nullopt;
	});
	_edits.fire({});
}

void VoiceLiveText::swapText(Fn<void()> apply) {
	_field = nullptr;
	settle();
	const auto completing = _styling;
	cancelStyle();
	const auto animated = !isHidden()
		&& !_textRect.isEmpty()
		&& !anim::Disabled();
	const auto line = st::historyTextStyle.font->height;
	const auto lines = _textHeight / line;
	const auto height = _to.height;
	if (animated) {
		_rebuild.capture(_text, extentWindow(_to), textPalette());
		_completing = completing;
		_rebuildDuration = RebuildDuration(lines);
		_rebuildAnimation.start([=](float64 elapsed) {
			if (!loadingShown() && !_loading->isHidden()) {
				toggleRow(false);
			}
			const auto active = (elapsed < _rebuildDuration);
			if (!active) {
				_rebuild.clear();
			}
			updateGeometry();
			return active;
		}, 0., kRebuildMax, kRebuildMax);
	}
	apply();
	refresh();
	if (!animated) {
		return;
	}
	_rebuildDuration = RebuildDuration(std::max(lines, _textHeight / line));
	_rebuild.start(_text, extentWindow(_to), textPalette(), {
		.field = QSize(width(), std::max(height, _to.height)),
		.origin = _textRect.topLeft() - fieldRect().topLeft(),
		.radius = _st.live.radius,
		.duration = _rebuildDuration,
	});
}

void VoiceLiveText::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto field = fieldRect();
	const auto radius = _st.live.radius;
	const auto appear = _appearAnimation.value(1.);
	if (appear < 1.) {
		const auto scale = kAppearScale + (1. - kAppearScale) * appear;
		const auto origin = QPointF(
			field.x() + field.width() / 2.,
			rect::bottom(field));
		p.setOpacity(appear);
		p.translate(origin);
		p.scale(scale, scale);
		p.translate(-origin);
	}
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(_st.bg);
		p.drawRoundedRect(field, radius, radius);
	}
	const auto glow = anim::Disabled()
		? 0.
		: (_glow * _glowAnimation.value(_paused ? 0. : 1.));
	if (glow > 0.) {
		PaintGlow(p, field, radius, _st.cancelActive->c, glow);
	}
	if (completionTime() < kCompleteDuration) {
		paintCompletion(p);
	}
	if (_field) {
		return;
	}
	const auto elapsed = crl::time(_rebuildAnimation.value(0.));
	if (_rebuild.paint(p, field, _textRect, elapsed)
		|| !e->region().intersects(_textRect)) {
		return;
	}
	const auto origin = QPoint(
		_textRect.x(),
		_textRect.y() - currentExtent().scroll);
	p.setClipRect(_textRect);
	if (_heightAnimation.animating()) {
		_effects.hold(_text, textWindow(), textPalette());
	} else {
		_effects.unhold();
	}
	if (!_effects.paint(p, origin, _textRect)) {
		PaintLiveText(p, _text, origin, _textRect.width(), textPalette());
	}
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
