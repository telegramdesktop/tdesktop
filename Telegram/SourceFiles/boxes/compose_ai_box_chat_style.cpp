/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/compose_ai_box_chat_style.h"

#include "api/api_ai_compose_styles.h"
#include "apiwrap.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"
#include "spellcheck/spellcheck_types.h"
#include "ui/boxes/choose_language_box.h"
#include "ui/effects/ripple_animation.h"
#include "ui/layers/show.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/painter.h"

#include "styles/style_compose_ai_box.h"

namespace HistoryView::Controls {
namespace {

[[nodiscard]] bool IsCloudTone(const Data::AiComposeStyleTone &tone) {
	return tone.id || !tone.slug.isEmpty();
}

[[nodiscard]] bool ToneMatches(
		const Data::AiComposeTone &tone,
		const Data::AiComposeStyleTone &reference) {
	if (reference.id) {
		return !tone.isDefault && (tone.id == reference.id);
	} else if (!reference.slug.isEmpty()) {
		return !tone.isDefault && (tone.slug == reference.slug);
	}
	return tone.isDefault && (tone.defaultType == reference.defaultType);
}

[[nodiscard]] std::optional<Data::AiComposeStyleTone> SavableTone(
		const Api::ComposeWithAi::ToneRef &tone) {
	if (!tone.customPrompt.isEmpty()) {
		return std::nullopt;
	} else if (tone.id) {
		return Data::AiComposeStyleTone{
			.id = tone.id,
			.accessHash = tone.accessHash,
		};
	} else if (!tone.slug.isEmpty()) {
		return Data::AiComposeStyleTone{ .slug = tone.slug };
	} else if (!tone.defaultTone.isEmpty()) {
		return Data::AiComposeStyleTone{ .defaultType = tone.defaultTone };
	}
	return std::nullopt;
}

[[nodiscard]] QString ChatStyleText(
		const Data::AiComposeStyle &style,
		const ComposeAiChatStyleName &name) {
	if (style.proofread
		&& !style.tone
		&& style.toLang.isEmpty()
		&& !style.emojify) {
		return tr::lng_ai_compose_tab_fix(tr::now);
	}
	auto result = name.tone.isEmpty()
		? name.language
		: name.language.isEmpty()
		? name.tone
		: tr::lng_ai_compose_chat_style_tone_language(
			tr::now,
			lt_tone,
			name.tone,
			lt_language,
			name.language);
	const auto add = [&](const QString &option) {
		result = result.isEmpty()
			? option
			: tr::lng_ai_compose_chat_style_option(
				tr::now,
				lt_style,
				result,
				lt_option,
				option);
	};
	if (name.emojify) {
		add(tr::lng_ai_compose_emojify(tr::now));
	}
	if (name.proofread) {
		add(tr::lng_ai_compose_chat_style_proofread(tr::now));
	}
	return result;
}

class ChatStyleButton final : public Ui::SettingsButton {
public:
	ChatStyleButton(
		QWidget *parent,
		rpl::producer<QString> subtitle,
		rpl::producer<bool> toggled);

protected:
	void paintEvent(QPaintEvent *e) override;
	QImage prepareRippleMask() const override;

private:
	void updateSubtitleGeometry();

	const not_null<Ui::FlatLabel*> _subtitle;

};

class ChatStyleRow final : public base::has_weak_ptr {
public:
	ChatStyleRow(
		std::shared_ptr<Ui::Show> show,
		not_null<ComposeAiChatStyle*> chatStyle);

	[[nodiscard]] rpl::producer<bool> toggledValue() const;
	[[nodiscard]] rpl::producer<QString> subtitleValue() const;
	void toggle();

private:
	[[nodiscard]] bool toggled() const;
	void save(std::optional<Data::AiComposeStyle> style);
	[[nodiscard]] bool settle(int generation);
	void refresh();
	void showError(const MTP::Error &error) const;

	const std::shared_ptr<Ui::Show> _show;
	const not_null<ComposeAiChatStyle*> _chatStyle;
	const not_null<Api::AiComposeStyles*> _styles;
	std::optional<Data::AiComposeStyle> _pendingStyle;
	bool _pending = false;
	int _generation = 0;
	rpl::variable<bool> _toggled;
	rpl::variable<QString> _subtitle;
	rpl::lifetime _lifetime;

};

ChatStyleButton::ChatStyleButton(
	QWidget *parent,
	rpl::producer<QString> subtitle,
	rpl::producer<bool> toggled)
: SettingsButton(
	parent,
	tr::lng_ai_compose_chat_style_title(),
	st::aiComposeChatStyleButton)
, _subtitle(Ui::CreateChild<Ui::FlatLabel>(
	this,
	std::move(subtitle),
	st::aiComposeChatStyleSubtitle)) {
	toggleOn(std::move(toggled), true);
	_subtitle->setAttribute(Qt::WA_TransparentForMouseEvents);
	rpl::combine(
		widthValue(),
		_subtitle->heightValue()
	) | rpl::on_next([=] {
		updateSubtitleGeometry();
	}, lifetime());
}

void ChatStyleButton::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
	const auto over = (isOver() || isDown()) && !isDisabled();
	{
		auto hq = PainterHighQualityEnabler(p);
		const auto radius = st::aiComposeCardRadius;
		p.setPen(Qt::NoPen);
		p.setBrush(over ? st().textBgOver : st().textBg);
		p.drawRoundedRect(rect(), radius, radius);
	}
	paintRipple(p, 0, 0);
	paintText(p, over, width());
	paintToggle(p, width());
}

QImage ChatStyleButton::prepareRippleMask() const {
	return Ui::RippleAnimation::RoundRectMask(
		size(),
		st::aiComposeCardRadius);
}

void ChatStyleButton::updateSubtitleGeometry() {
	const auto &padding = st().padding;
	const auto toggle = maybeToggleRect();
	const auto right = toggle.isEmpty() ? width() : toggle.x();
	_subtitle->resizeToWidth(
		std::max(right - padding.left() - padding.right(), 0));
	_subtitle->moveToLeft(
		padding.left(),
		padding.top() + st().height - _subtitle->height());
}

ChatStyleRow::ChatStyleRow(
	std::shared_ptr<Ui::Show> show,
	not_null<ComposeAiChatStyle*> chatStyle)
: _show(std::move(show))
, _chatStyle(chatStyle)
, _styles(&chatStyle->peer()->session().api().aiComposeStyles()) {
	const auto peer = _chatStyle->peer();
	rpl::merge(
		_styles->value(peer) | rpl::to_empty,
		_chatStyle->choiceValue() | rpl::to_empty,
		_chatStyle->tonesResolved(),
		peer->session().data().aiComposeTones().updated(),
		Lang::Updated()
	) | rpl::on_next([=] {
		refresh();
	}, _lifetime);
	_chatStyle->userChoices(
	) | rpl::on_next([=](const Data::AiComposeStyle &style) {
		if (toggled()) {
			save(style);
		}
	}, _lifetime);
}

rpl::producer<bool> ChatStyleRow::toggledValue() const {
	return _toggled.value();
}

rpl::producer<QString> ChatStyleRow::subtitleValue() const {
	return _subtitle.value();
}

void ChatStyleRow::toggle() {
	if (toggled()) {
		save(std::nullopt);
	} else if (const auto choice = _chatStyle->choice()) {
		save(*choice);
	}
}

bool ChatStyleRow::toggled() const {
	return _pending
		? _pendingStyle.has_value()
		: _styles->lookup(_chatStyle->peer()).has_value();
}

void ChatStyleRow::save(std::optional<Data::AiComposeStyle> style) {
	const auto clear = !style;
	if (clear) {
		_chatStyle->clearStarted();
	} else {
		_chatStyle->saveStarted(*style);
	}
	const auto generation = ++_generation;
	_pending = true;
	_pendingStyle = style;
	refresh();
	_styles->save(
		_chatStyle->peer(),
		std::move(style),
		crl::guard(this, [=](bool) {
			if (!settle(generation)) {
				return;
			} else if (clear) {
				_chatStyle->clearConfirmed();
			}
			refresh();
		}),
		crl::guard(this, [=](const MTP::Error &error, bool current) {
			if (!settle(generation)) {
				return;
			} else if (clear && current) {
				_chatStyle->clearRefused();
			} else if (clear) {
				_chatStyle->clearConfirmed();
			} else {
				_chatStyle->saveRefused();
			}
			refresh();
			if (current) {
				showError(error);
			}
		}));
}

bool ChatStyleRow::settle(int generation) {
	if (_generation != generation) {
		return false;
	}
	_pending = false;
	_pendingStyle = std::nullopt;
	return true;
}

void ChatStyleRow::refresh() {
	const auto shown = _pending
		? _pendingStyle
		: _styles->lookup(_chatStyle->peer());
	_toggled = shown.has_value();
	const auto named = shown ? shown : _chatStyle->choice();
	const auto text = named
		? ChatStyleText(*named, _chatStyle->name(*named))
		: QString();
	_subtitle = text.isEmpty()
		? QString()
		: tr::lng_ai_compose_chat_style_subtitle(tr::now, lt_style, text);
}

void ChatStyleRow::showError(const MTP::Error &error) const {
	if (MTP::IgnoreError(error)) {
		return;
	}
	const auto type = error.type();
	_show->showToast((type == u"AICOMPOSE_TONE_INVALID"_q)
		? tr::lng_ai_compose_tone_invalid(tr::now)
		: type);
}

} // namespace

ComposeAiMode ComposeAiChatStyleMode(const Data::AiComposeStyle &style) {
	return !style.toLang.isEmpty()
		? ComposeAiMode::Translate
		: (style.tone || style.emojify)
		? ComposeAiMode::Style
		: ComposeAiMode::Fix;
}

LanguageId ComposeAiChatStyleLanguage(const QString &toLang) {
	if (toLang.isEmpty()) {
		return LanguageId();
	}
	const auto result = LanguageId::FromName(toLang);
	return (result.value == QLocale::C) ? LanguageId() : result;
}

std::optional<Data::AiComposeStyle> ComposeAiChatStyleChoice(
		ComposeAiMode mode,
		const Api::ComposeWithAi::Request &request) {
	auto result = Data::AiComposeStyle{
		.toLang = request.translateToLang,
		.emojify = request.emojify,
		.proofread = request.proofread,
	};
	if (request.tone) {
		result.tone = SavableTone(*request.tone);
		if (!result.tone) {
			return std::nullopt;
		}
	}
	if (mode == ComposeAiMode::Style && !result.tone && !result.emojify) {
		return std::nullopt;
	}
	return result;
}

bool ComposeAiSameTone(
		const Data::AiComposeTone &a,
		const Data::AiComposeTone &b) {
	return (a.isDefault == b.isDefault)
		&& (a.isDefault ? (a.defaultType == b.defaultType) : (a.id == b.id));
}

ComposeAiChatStyle::ComposeAiChatStyle(
	not_null<Main::Session*> session,
	not_null<PeerData*> peer)
: _session(session)
, _peer(peer)
, _initial(session->api().aiComposeStyles().lookup(peer))
, _initialTone(_initial
	? _initial->tone
	: std::optional<Data::AiComposeStyleTone>())
, _proofread(_initial && _initial->proofread) {
	_session->api().aiComposeStyles().value(
		peer
	) | rpl::on_next([=](const std::optional<Data::AiComposeStyle> &style) {
		if (style && style->tone) {
			resolve(*style->tone);
		}
	}, _lifetime);
}

not_null<PeerData*> ComposeAiChatStyle::peer() const {
	return _peer;
}

std::optional<Data::AiComposeStyle> ComposeAiChatStyle::initial() const {
	return _initial;
}

std::vector<Data::AiComposeTone> ComposeAiChatStyle::tones() const {
	auto result = _session->data().aiComposeTones().list();
	for (const auto &resolved : _resolved) {
		const auto known = ranges::any_of(result, [&](const auto &tone) {
			return ComposeAiSameTone(tone, resolved.tone);
		});
		if (!known) {
			result.push_back(resolved.tone);
		}
	}
	return result;
}

int ComposeAiChatStyle::takeInitialTone(
		const std::vector<Data::AiComposeTone> &tones) {
	if (!_initialTone) {
		return -1;
	}
	const auto reference = *_initialTone;
	if (const auto found = findTone(reference)) {
		const auto i = ranges::find_if(tones, [&](const auto &tone) {
			return ComposeAiSameTone(tone, *found);
		});
		if (i != end(tones)) {
			_initialTone = std::nullopt;
			return int(i - begin(tones));
		}
	} else if (IsCloudTone(reference)) {
		resolve(reference);
	} else if (!_session->data().aiComposeTones().list().empty()) {
		_initialTone = std::nullopt;
	}
	return -1;
}

rpl::producer<> ComposeAiChatStyle::tonesResolved() const {
	return _tonesResolved.events();
}

ComposeAiChatStyleName ComposeAiChatStyle::name(
		const Data::AiComposeStyle &style) const {
	auto result = ComposeAiChatStyleName{
		.emojify = style.emojify,
		.proofread = style.proofread,
	};
	if (style.tone) {
		if (const auto tone = findTone(*style.tone)) {
			result.tone = tone->title;
		}
	}
	if (!style.toLang.isEmpty()) {
		const auto language = ComposeAiChatStyleLanguage(style.toLang);
		result.language = language
			? Ui::LanguageName(language)
			: style.toLang;
	}
	return result;
}

void ComposeAiChatStyle::setChoice(
		std::optional<Data::AiComposeStyle> choice,
		bool byUser) {
	if (byUser) {
		_initialTone = std::nullopt;
	}
	if (_choice.current() == choice) {
		return;
	}
	_choice = choice;
	if (byUser && choice) {
		_userChoices.fire_copy(*choice);
	}
}

std::optional<Data::AiComposeStyle> ComposeAiChatStyle::choice() const {
	return _choice.current();
}

auto ComposeAiChatStyle::choiceValue() const
-> rpl::producer<std::optional<Data::AiComposeStyle>> {
	return _choice.value();
}

rpl::producer<Data::AiComposeStyle> ComposeAiChatStyle::userChoices() const {
	return _userChoices.events();
}

bool ComposeAiChatStyle::proofread() const {
	return _proofread;
}

rpl::producer<> ComposeAiChatStyle::proofreadChanges() const {
	return _proofreadChanges.events();
}

void ComposeAiChatStyle::saveStarted(const Data::AiComposeStyle &style) {
	_proofreadRollback = false;
	setProofread(style.proofread);
}

void ComposeAiChatStyle::saveRefused() {
	const auto actual = _session->api().aiComposeStyles().lookup(_peer);
	setProofread(actual && actual->proofread);
}

void ComposeAiChatStyle::clearStarted() {
	_proofreadRollback = _proofreadRollback || _proofread;
	setProofread(false);
}

void ComposeAiChatStyle::clearConfirmed() {
	_proofreadRollback = false;
}

void ComposeAiChatStyle::clearRefused() {
	if (base::take(_proofreadRollback)) {
		setProofread(true);
	}
}

const Data::AiComposeTone *ComposeAiChatStyle::findTone(
		const Data::AiComposeStyleTone &reference) const {
	const auto &list = _session->data().aiComposeTones().list();
	const auto i = ranges::find_if(list, [&](const auto &tone) {
		return ToneMatches(tone, reference);
	});
	if (i != end(list)) {
		return &*i;
	}
	const auto j = ranges::find_if(_resolved, [&](const auto &resolved) {
		return (resolved.reference == reference)
			|| ToneMatches(resolved.tone, reference);
	});
	return (j != end(_resolved)) ? &j->tone : nullptr;
}

void ComposeAiChatStyle::resolve(const Data::AiComposeStyleTone &reference) {
	if (!IsCloudTone(reference)
		|| findTone(reference)
		|| ranges::contains(_requested, reference)) {
		return;
	}
	_requested.push_back(reference);
	_session->data().aiComposeTones().resolve(
		Api::ComposeWithAi::SerializeTone(
			Api::ComposeWithAi::ToneFromStyle({ .tone = reference })),
		crl::guard(this, [=](Data::AiComposeTone tone) {
			_resolved.push_back({
				.reference = reference,
				.tone = std::move(tone),
			});
			_tonesResolved.fire({});
		}),
		crl::guard(this, [=](const MTP::Error &) {
			if (_initialTone == reference) {
				_initialTone = std::nullopt;
			}
		}));
}

void ComposeAiChatStyle::setProofread(bool proofread) {
	if (_proofread != proofread) {
		_proofread = proofread;
		_proofreadChanges.fire({});
	}
}

void AddComposeAiChatStyleRow(
		not_null<Ui::VerticalLayout*> container,
		std::shared_ptr<Ui::Show> show,
		not_null<ComposeAiChatStyle*> chatStyle) {
	const auto wrap = container->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			container,
			object_ptr<Ui::VerticalLayout>(container),
			st::aiComposeChatStylePadding),
		st::aiComposeContentMargin);
	const auto inner = wrap->entity();
	const auto row = wrap->lifetime().make_state<ChatStyleRow>(
		std::move(show),
		chatStyle);
	const auto button = inner->add(object_ptr<ChatStyleButton>(
		inner,
		row->subtitleValue(),
		row->toggledValue()));
	button->setClickedCallback([=] {
		row->toggle();
	});
	inner->add(
		object_ptr<Ui::FlatLabel>(
			inner,
			tr::lng_ai_compose_chat_style_about(),
			st::aiComposeChatStyleAbout),
		st::aiComposeChatStyleAboutMargin);
	wrap->toggleOn(
		chatStyle->choiceValue(
		) | rpl::map([](const std::optional<Data::AiComposeStyle> &choice) {
			return choice.has_value();
		}),
		anim::type::instant);
}

} // namespace HistoryView::Controls
