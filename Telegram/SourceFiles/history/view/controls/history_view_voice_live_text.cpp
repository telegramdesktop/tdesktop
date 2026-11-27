/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_voice_live_text.h"

#include "chat_helpers/message_field.h"
#include "core/application.h"
#include "data/data_chat_participant_status.h"
#include "data/data_drafts.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "speech/speech_catalog.h"
#include "speech/speech_recognizer.h"
#include "speech/speech_settings.h"
#include "support/support_helper.h"
#include "ui/effects/animation_value.h"
#include "ui/text/format_values.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/popup_menu.h"
#include "ui/painter.h"
#include "ui/rect.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_history_view_voice_record_bar.h"
#include "styles/style_media_player.h"

#include <QtWidgets/QApplication>

namespace HistoryView::Controls {
namespace {

constexpr auto kMaxLines = 6;
constexpr auto kDraftOpacity = 0.5;

constexpr auto kTextOptions = TextParseOptions{
	TextParseMultiline | TextParseMarkdown | TextParseColorized,
	0,
	0,
	Qt::LayoutDirectionAuto,
};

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
	const style::RecordBar &st,
	not_null<Speech::Recognizer*> recognizer,
	Fn<void()> settings,
	Fn<void(QString)> send)
: RpWidget(parent)
, _st(st)
, _recognizer(recognizer)
, _settings(Ui::CreateChild<Ui::IconButton>(this, st.live.settings))
, _language(Ui::CreateChild<Ui::RoundButton>(
	this,
	rpl::single(QString()),
	st.live.language))
, _send(Ui::CreateChild<Ui::RoundButton>(
	this,
	rpl::single(QString()),
	st.live.send)) {
	_settings->setAccessibleName(tr::lng_settings_dictation(tr::now));
	_settings->setClickedCallback(std::move(settings));
	_language->setClickedCallback([=] {
		showMenu();
	});
	_send->setAccessibleName(tr::lng_send_button(tr::now));
	_send->setClickedCallback([=, send = std::move(send)] {
		crl::on_main(this, [=, text = _shown] {
			send(text);
		});
	});
	tr::lng_send_button() | rpl::on_next([=](QString text) {
		_sendText = std::move(text);
		layout();
	}, lifetime());
	_recognizer->updates() | rpl::on_next([=] {
		refresh();
	}, lifetime());
	refresh();
}

void VoiceLiveText::place(QRect bar, int trailing) {
	_bar = bar;
	_trailing = trailing;
	layout();
}

bool VoiceLiveText::handlesKeys() const {
	return _menu || isAncestorOf(QApplication::focusWidget());
}

void VoiceLiveText::refresh() {
	using State = Speech::Recognizer::State;
	const auto state = _recognizer->state();
	if (state == State::Unavailable) {
		_menu = nullptr;
		hide();
		return;
	}
	const auto downloading = (state == State::Downloading);
	_shown = downloading ? QString() : _recognizer->text();
	if (!_shown.isEmpty()) {
		const auto stable = _recognizer->stableLength();
		_text.setMarkedText(
			st::historyTextStyle,
			tr::marked(_shown.left(stable)).append(
				Ui::Text::Colorized(_shown.mid(stable), 1)),
			kTextOptions);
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
	const auto base = _recognizer->language();
	_languageName = base.isEmpty()
		? tr::lng_dictation_detecting(tr::now)
		: (Core::App().speechCatalog().variants(base).size() > 1)
		? Speech::VariantName(_recognizer->variant())
		: Speech::LanguageName(base);
	_send->setVisible(!_shown.isEmpty());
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
	setRowText(width - left);
	_textHeight = _text.countHeight(width - 2 * skip);
	const auto field = std::clamp(_textHeight, line, kMaxLines * line);
	resize(width, row + skip + field + 2 * padding);
	moveToRight(
		parentWidget()->width() - rect::right(_bar) + _trailing + skip,
		_bar.y() - skip - height());
	_settings->moveToLeft(0, 0);
	_language->moveToLeft(left, 0);
	_send->moveToLeft(left + _language->width() + buttonSkip, 0);
	update();
}

void VoiceLiveText::setRowText(int available) {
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
	menu->setForcedOrigin(Ui::PanelAnimation::Origin::BottomLeft);
	if (menu->prepareGeometryFor(_language->mapToGlobal(QPoint()))) {
		const auto shadow = Ui::BoxShadow::ExtendFor(menu->st().shadow);
		menu->move(menu->pos() - QPoint(shadow.left(), shadow.bottom()));
		menu->popupPrepared();
	}
}

void VoiceLiveText::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto skip = st::historyRecordLiveSkip;
	const auto top = _settings->height() + skip;
	const auto field = QRect(0, top, width(), height() - top);
	const auto radius = _st.live.radius;
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(_st.bg);
		p.drawEllipse(_settings->geometry());
		p.drawRoundedRect(field, radius, radius);
	}
	const auto line = st::historyTextStyle.font->height;
	const auto padding = (_bar.height() - line) / 2;
	const auto inner = field.marginsRemoved(
		{ skip, padding, skip, padding });
	const auto draft = QPen(anim::with_alpha(_st.durationFg->c, kDraftOpacity));
	auto colors = std::array{ Ui::Text::SpecialColor{ &draft, &draft } };
	p.setPen(_shown.isEmpty() ? _st.cancel : _st.durationFg);
	p.setClipRect(inner);
	_text.draw(p, {
		.position = QPoint(
			inner.x(),
			inner.y() - std::max(_textHeight - inner.height(), 0)),
		.outerWidth = width(),
		.availableWidth = inner.width(),
		.colors = colors,
	});
}

} // namespace HistoryView::Controls
