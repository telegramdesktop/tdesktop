/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_dictation.h"

#include "boxes/edit_privacy_box.h"
#include "boxes/premium_preview_box.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/sections/settings_dictation_header.h"
#include "settings/settings_common_session.h"
#include "speech/speech_catalog.h"
#include "speech/speech_settings.h"
#include "speech/speech_store.h"
#include "ui/boxes/confirm_box.h"
#include "ui/controls/feature_list.h"
#include "ui/layers/generic_box.h"
#include "ui/text/format_values.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/shadow.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/arc_angles.h"
#include "ui/painter.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_media_player.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

namespace Settings {
namespace {

constexpr auto kOnDevice = 0;
constexpr auto kCloud = 1;

using Languages = rpl::variable<std::vector<QString>>;

struct RowState {
	Speech::Progress progress;
	bool checked = false;
};

class LanguageButton final : public Ui::SettingsButton {
public:
	LanguageButton(
		QWidget *parent,
		rpl::producer<QString> text,
		const style::SettingsButton &st,
		bool selectable);

	[[nodiscard]] const RowState &state() const;
	[[nodiscard]] bool loading() const;
	void setProgress(Speech::Progress progress);
	void setChecked(bool checked);

	QAccessible::Role accessibilityRole() override;
	Ui::AccessibilityState accessibilityState() const override;

private:
	const bool _selectable = false;
	RowState _state;

};

class Dictation : public Section<Dictation> {
public:
	Dictation(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;

private:
	void setupContent();

};

LanguageButton::LanguageButton(
	QWidget *parent,
	rpl::producer<QString> text,
	const style::SettingsButton &st,
	bool selectable)
: SettingsButton(parent, std::move(text), st)
, _selectable(selectable) {
}

const RowState &LanguageButton::state() const {
	return _state;
}

bool LanguageButton::loading() const {
	return (_state.progress.total > 0);
}

void LanguageButton::setProgress(Speech::Progress progress) {
	_state.progress = progress;
}

void LanguageButton::setChecked(bool checked) {
	if (_state.checked == checked) {
		return;
	}
	_state.checked = checked;
	if (_selectable) {
		accessibilityStateChanged({ .checked = true });
	}
}

QAccessible::Role LanguageButton::accessibilityRole() {
	return _selectable ? QAccessible::CheckBox : QAccessible::Button;
}

Ui::AccessibilityState LanguageButton::accessibilityState() const {
	return {
		.checkable = _selectable,
		.checked = _selectable && _state.checked,
	};
}

[[nodiscard]] rpl::producer<> ChoicesChanged() {
	return rpl::single(rpl::empty) | rpl::then(
		Core::App().settings().saveDelayedRequests());
}

void DictationInfoBox(not_null<Ui::GenericBox*> box) {
	box->setWidth(st::boxWideWidth);
	box->setStyle(st::stakeBox);
	box->setNoContentMargin(true);
	box->addTopButton(st::boxTitleClose, [=] {
		box->closeBox();
	});

	box->addRow(MakeDictationHeader(box), style::margins());
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_dictation_info_title(),
			st::settingsAgeVerifyTitle),
		st::boxRowPadding + st::settingsAgeVerifyMargin,
		style::al_top);
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_dictation_info_text(),
			st::settingsAgeVerifyText),
		st::boxRowPadding + st::settingsAgeVerifyMargin,
		style::al_top);

	const auto features = std::vector<Ui::FeatureListEntry>{
		{
			st::menuIconLock,
			tr::lng_dictation_info_private_title(tr::now),
			tr::lng_dictation_info_private_text(tr::now, tr::marked),
		},
		{
			st::settingsIconChatAutomation,
			tr::lng_dictation_info_models_title(tr::now),
			tr::lng_dictation_info_models_text(tr::now, tr::marked),
		},
		{
			st::menuIconDownload,
			tr::lng_dictation_info_compact_title(tr::now),
			tr::lng_dictation_info_compact_text(tr::now, tr::marked),
		},
	};
	auto margin = QMargins(0, st::defaultVerticalListSkip, 0, 0);
	for (const auto &feature : features) {
		box->addRow(
			Ui::MakeFeatureListEntry(box, feature),
			st::boxRowPadding + margin);
		margin = {};
	}

	box->addButton(rpl::single(QString()), [=] {
		box->closeBox();
	})->setText(rpl::single(Ui::Text::IconEmoji(
		&st::infoStarsUnderstood
	).append(' ').append(tr::lng_translate_cocoon_done(tr::now))));
}

void AddCard(
		not_null<Ui::VerticalLayout*> content,
		not_null<Window::SessionController*> controller) {
	const auto &padding = st::settingsButtonNoIcon.padding;
	const auto margins = style::margins(padding.left(), 0, padding.right(), 0);
	const auto features = std::vector<Ui::FeatureListEntry>{
		{
			st::settingsIconDictation,
			tr::lng_settings_dictation(tr::now),
			tr::lng_dictation_about(tr::now, tr::marked),
		},
		{
			st::menuIconLock,
			tr::lng_dictation_private_title(tr::now),
			tr::lng_dictation_private_text(tr::now, tr::marked),
		},
	};
	for (const auto &feature : features) {
		content->add(Ui::MakeFeatureListEntry(content, feature), margins);
	}
	const auto more = content->add(
		object_ptr<Ui::FlatLabel>(
			content,
			tr::lng_dictation_learn_more(
				lt_emoji,
				rpl::single(Ui::Text::IconEmoji(&st::textMoreIconEmoji)),
				tr::rich
			) | rpl::map([](TextWithEntities text) {
				return tr::link(std::move(text), u"internal"_q);
			}),
			st::infoStarsFeatureAbout),
		margins + style::margins(
			st::infoStarsFeatureLabelLeft,
			0,
			0,
			st::infoStarsFeatureMargin.bottom()));
	more->setClickHandlerFilter([=](const auto &...) {
		controller->show(Box(DictationInfoBox));
		return false;
	});
}

void AddLiveText(not_null<Ui::VerticalLayout*> content) {
	const auto button = content->add(object_ptr<Ui::SettingsButton>(
		content,
		tr::lng_dictation_live_text(),
		st::settingsButtonNoIcon));
	button->toggleOn(ChoicesChanged() | rpl::map([] {
		return Speech::LiveTextEnabled();
	}) | rpl::distinct_until_changed())->toggledChanges(
	) | rpl::on_next([](bool enabled) {
		Speech::SetLiveTextEnabled(enabled);
	}, button->lifetime());
	Ui::AddSkip(content);
	Ui::AddDividerText(content, tr::lng_dictation_live_text_about());
}

void PaintProgress(QPainter &p, QRect outer, float64 progress) {
	const auto &st = st::defaultRadio;
	const auto half = st.thickness / 2.;
	const auto rect = QRectF(
		outer.x() + (outer.width() - st.diameter) / 2.,
		outer.y() + (outer.height() - st.diameter) / 2.,
		st.diameter,
		st.diameter
	).marginsRemoved({ half, half, half, half });
	auto hq = PainterHighQualityEnabler(p);
	auto pen = st.untoggledFg->p;
	pen.setWidth(st.thickness);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	p.drawEllipse(rect);
	pen.setColor(st.toggledFg->c);
	pen.setCapStyle(Qt::RoundCap);
	p.setPen(pen);
	p.drawArc(rect, arc::kQuarterLength, -int(arc::kFullLength * progress));
}

[[nodiscard]] Ui::RpWidget *CreateIndicator(
		not_null<QWidget*> parent,
		not_null<const RowState*> state) {
	const auto result = Ui::CreateChild<Ui::RpWidget>(parent.get());
	const auto diameter = st::defaultRadio.diameter;
	result->resize(st::mediaPlayerMenuCheck.size().expandedTo(
		{ diameter, diameter }));
	result->setAttribute(Qt::WA_TransparentForMouseEvents);
	result->show();
	result->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(result);
		const auto progress = state->progress;
		if (progress.total > 0) {
			PaintProgress(
				p,
				result->rect(),
				progress.ready / float64(progress.total));
		} else if (state->checked) {
			st::mediaPlayerMenuCheck.paintInCenter(p, result->rect());
		}
	}, result->lifetime());
	return result;
}

void LayoutRight(
		not_null<Ui::SettingsButton*> button,
		std::initializer_list<Ui::RpWidget*> widgets) {
	const auto &st = button->st();
	auto right = st.padding.right();
	for (const auto widget : widgets) {
		if (widget && !widget->isHidden()) {
			widget->moveToRight(
				right,
				(button->height() - widget->height()) / 2,
				button->width());
			right += widget->width();
		}
	}
	auto padding = st.padding;
	padding.setRight(right + st.padding.right());
	button->setPaddingOverride(padding);
	button->update();
}

void ToggleLanguage(const QString &base) {
	auto bases = Speech::EnabledLanguages();
	const auto i = ranges::find(bases, base);
	if (i != end(bases)) {
		bases.erase(i);
	} else {
		bases.push_back(base);
	}
	Speech::SetEnabledLanguages(bases);
}

[[nodiscard]] rpl::producer<QString> NameValue(
		const QString &base,
		bool variants) {
	if (!variants) {
		return rpl::single(Speech::LanguageName(base));
	}
	return ChoicesChanged() | rpl::map([=] {
		const auto &catalog = Core::App().speechCatalog();
		return Speech::VariantName(
			catalog.chooseVariant(base, Speech::PickedVariant(base)));
	}) | rpl::distinct_until_changed();
}

void ShowVariants(not_null<Ui::IconButton*> toggle, const QString &base) {
	const auto &catalog = Core::App().speechCatalog();
	const auto current = catalog.chooseVariant(
		base,
		Speech::PickedVariant(base));
	const auto popup = Ui::CreateChild<Ui::PopupMenu>(
		toggle.get(),
		st::popupMenuWithIcons);
	for (const auto &code : catalog.variants(base)) {
		popup->addAction(Speech::VariantName(code), [=] {
			Speech::SetPickedVariant(base, code);
		}, (code == current) ? &st::mediaPlayerMenuCheck : nullptr);
	}
	popup->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
	popup->popup(
		toggle->mapToGlobal(QPoint(toggle->width(), toggle->height())));
}

void AddSize(not_null<Ui::SettingsButton*> button, int64 size) {
	const auto label = Ui::CreateChild<Ui::FlatLabel>(
		button.get(),
		Ui::FormatSizeText(size),
		st::settingsUpdateState);
	label->setAttribute(Qt::WA_TransparentForMouseEvents);
	label->show();
	button->widthValue() | rpl::on_next([=] {
		label->moveToLeft(
			st::settingsUpdateStatePosition.x(),
			st::settingsUpdateStatePosition.y());
	}, label->lifetime());
}

void AddLanguageRow(
		not_null<Ui::VerticalLayout*> container,
		not_null<Main::Session*> session,
		const QString &base,
		const Speech::Model &model,
		rpl::producer<bool> checked) {
	const auto &catalog = Core::App().speechCatalog();
	const auto store = &catalog.store();
	const auto key = model.key;
	const auto downloaded = store->downloaded(key);
	const auto update = downloaded && store->updateAvailable(key);
	const auto variants = (catalog.variants(base).size() > 1);
	const auto button = container->add(object_ptr<LanguageButton>(
		container,
		NameValue(base, variants),
		st::settingsUpdateToggle,
		downloaded));
	AddSize(button, model.document.size);
	const auto indicator = CreateIndicator(button, &button->state());
	const auto action = (!downloaded || update)
		? Ui::CreateChild<Ui::RoundButton>(
			button,
			update ? tr::lng_menu_update() : tr::lng_media_download(),
			st::stickersTrendingAdd)
		: nullptr;
	const auto menu = variants
		? Ui::CreateChild<Ui::IconButton>(button, st::themesMenuToggle)
		: nullptr;
	const auto layout = [=] {
		LayoutRight(button, { action, indicator, menu });
	};
	const auto start = [=] {
		if (update) {
			store->update(session, key, [](bool) {});
		} else {
			store->download(session, key, [](bool) {});
		}
	};
	if (action) {
		action->setClickedCallback(start);
		action->widthValue() | rpl::on_next(layout, action->lifetime());
	}
	if (menu) {
		menu->setAccessibleName(tr::lng_dictation_variants(
			tr::now,
			lt_language,
			Speech::LanguageName(base)));
		menu->show();
		menu->setClickedCallback([=] {
			ShowVariants(menu, base);
		});
	}
	button->setClickedCallback([=] {
		if (button->loading()) {
			store->cancel(key);
		} else if (!downloaded) {
			start();
		} else {
			ToggleLanguage(base);
		}
	});
	const auto refresh = [=] {
		const auto loading = button->loading();
		button->setAccessibleDescription(loading
			? tr::lng_context_cancel_download(tr::now)
			: QString());
		if (action) {
			action->setVisible(!loading);
		}
		indicator->setVisible(loading || !action);
		layout();
	};
	refresh();
	store->progressValue(
		key
	) | rpl::on_next([=](Speech::Progress progress) {
		const auto was = button->loading();
		button->setProgress(progress);
		if (button->loading() != was) {
			refresh();
		}
		indicator->update();
	}, button->lifetime());
	std::move(checked) | rpl::on_next([=](bool selected) {
		button->setChecked(selected);
		indicator->update();
	}, button->lifetime());
	button->sizeValue() | rpl::on_next(layout, button->lifetime());
}

void AddAutoDetect(
		not_null<Ui::VerticalLayout*> content,
		not_null<Languages*> languages) {
	const auto button = content->add(object_ptr<LanguageButton>(
		content,
		tr::lng_dictation_auto_detect(),
		st::settingsButtonNoIcon,
		true));
	const auto indicator = CreateIndicator(button, &button->state());
	languages->value() | rpl::on_next([=](
			const std::vector<QString> &list) {
		button->setChecked(list.empty());
		indicator->update();
	}, button->lifetime());
	button->sizeValue() | rpl::on_next([=] {
		LayoutRight(button, { indicator });
	}, button->lifetime());
	button->setClickedCallback([] {
		Speech::SetEnabledLanguages({});
	});
}

void AddLanguageRows(
		not_null<Ui::VerticalLayout*> content,
		not_null<Main::Session*> session,
		not_null<Languages*> languages) {
	const auto rows = content->add(object_ptr<Ui::VerticalLayout>(content));
	const auto rebuild = [=] {
		rows->setMinimumHeight(rows->height());
		rows->clear();
		const auto &catalog = Core::App().speechCatalog();
		auto previous = QString();
		for (const auto &row : catalog.list().rows) {
			const auto model = catalog.model(row.base);
			if (!model) {
				continue;
			}
			const auto first = (model->key != previous);
			if (first && !previous.isEmpty()) {
				rows->add(
					object_ptr<Ui::PlainShadow>(rows),
					style::margins(
						st::settingsButtonNoIcon.padding.left(),
						0,
						0,
						0));
			}
			previous = model->key;
			const auto base = row.base;
			AddLanguageRow(
				rows,
				session,
				base,
				*model,
				languages->value() | rpl::map([=](
						const std::vector<QString> &list) {
					return ranges::contains(list, base);
				}));
		}
		rows->setMinimumHeight(0);
		rows->resizeToWidth(content->width());
	};
	Core::App().speechCatalog().updates(
	) | rpl::on_next(rebuild, rows->lifetime());
	rebuild();
}

void AddDeleteAll(
		not_null<Ui::VerticalLayout*> content,
		not_null<Window::SessionController*> controller) {
	const auto wrap = content->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			content,
			object_ptr<Ui::VerticalLayout>(content)));
	const auto inner = wrap->entity();
	const auto button = inner->add(object_ptr<Ui::SettingsButton>(
		inner,
		tr::lng_dictation_delete_all(),
		st::settingsAttentionButton));
	button->setClickedCallback([=] {
		controller->show(Ui::MakeConfirmBox({
			.text = tr::lng_dictation_delete_sure(),
			.confirmed = [](Fn<void()> close) {
				Speech::SetEnabledLanguages({});
				Core::App().speechCatalog().store().deleteAll([](bool) {});
				close();
			},
			.confirmText = tr::lng_box_delete(),
			.confirmStyle = &st::attentionBoxButton,
		}));
	});
	wrap->toggleOn(rpl::single(rpl::empty) | rpl::then(
		Core::App().speechCatalog().updates()
	) | rpl::map([] {
		return !Core::App().speechCatalog().store().installed().empty();
	}));
}

void AddVoiceMethod(
		not_null<Ui::VerticalLayout*> content,
		not_null<Window::SessionController*> controller) {
	const auto session = &controller->session();
	const auto effective = [=] {
		return Speech::VoiceOnDevice(session) ? kOnDevice : kCloud;
	};
	Ui::AddSubsectionTitle(content, tr::lng_dictation_voice_title());
	Ui::AddSkip(content, st::settingsSendTypeSkip);
	const auto group = std::make_shared<Ui::RadiobuttonGroup>(effective());
	const auto add = [&](int value, const QString &text) {
		return content->add(
			object_ptr<Ui::Radiobutton>(
				content,
				group,
				value,
				text,
				st::settingsSendType),
			st::settingsSendTypePadding);
	};
	add(kOnDevice, tr::lng_dictation_voice_on_device(tr::now));
	const auto cloud = add(kCloud, tr::lng_dictation_voice_cloud(tr::now));

	const auto raw = group.get();
	const auto refresh = [=] {
		raw->setValue(effective());
	};
	const auto showPremium = [=] {
		ShowPremiumPreviewBox(controller, PremiumFeature::VoiceToText);
	};
	raw->setChangedCallback([=](int value) {
		if (value == effective()) {
			return;
		} else if (value == kCloud && !session->premium()) {
			refresh();
			showPremium();
			return;
		}
		Speech::SetVoiceCloudChosen(value == kCloud);
	});
	AddPremiumRequiredRow(
		cloud,
		session,
		showPremium,
		refresh,
		st::settingsSendType);
	Speech::VoiceOnDeviceValue(
		session
	) | rpl::on_next([=](bool local) {
		raw->setValue(local ? kOnDevice : kCloud);
	}, cloud->lifetime());

	Ui::AddSkip(content, st::settingsSendTypeSkip);
	Ui::AddSkip(content);
	Ui::AddDividerText(content, tr::lng_dictation_voice_about());
}

Dictation::Dictation(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

rpl::producer<QString> Dictation::title() {
	return tr::lng_settings_transcription();
}

void Dictation::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	auto &catalog = Core::App().speechCatalog();
	catalog.refresh();

	const auto session = &controller()->session();
	const auto languages = content->lifetime().make_state<Languages>(
		rpl::merge(
			ChoicesChanged(),
			catalog.updates()
		) | rpl::map([] {
			return Speech::EnabledLanguages();
		}));

	Ui::AddSkip(content);
	AddCard(content, controller());
	Ui::AddSkip(content);
	Ui::AddDivider(content);
	Ui::AddSkip(content);
	AddLiveText(content);
	Ui::AddSkip(content);
	Ui::AddSubsectionTitle(content, tr::lng_dictation_languages());
	AddAutoDetect(content, languages);
	AddLanguageRows(content, session, languages);
	AddDeleteAll(content, controller());
	Ui::AddSkip(content);
	Ui::AddDivider(content);
	Ui::AddSkip(content);
	AddVoiceMethod(content, controller());

	content->showOn(catalog.supportedValue(session));

	Ui::ResizeFitChild(this, content);
}

} // namespace

Type DictationId() {
	return Dictation::Id();
}

} // namespace Settings
