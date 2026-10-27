/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/profile/info_profile_agent_connect_box.h"

#include "api/api_agent_providers.h"
#include "apiwrap.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "info/channel_statistics/boosts/giveaway/boost_badge.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text.h"
#include "ui/text/text_custom_emoji.h"
#include "ui/toast/toast.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/basic_click_handlers.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_info.h"
#include "styles/style_info_profile_actions.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtWidgets/QTextEdit>

namespace Info::Profile {
namespace {

constexpr auto kConnectedToastDuration = 5 * crl::time(1000);
constexpr auto kIconPlaceholderOpacity = 0.3;

struct State {
	rpl::variable<bool> keyStep;
	rpl::variable<bool> connecting;
	rpl::variable<bool> invalid;
	style::InputField keyField = st::infoAgentKeyField;
	bool closed = false;
};

class ProviderRow final : public Ui::RippleButton {
public:
	ProviderRow(
		QWidget *parent,
		not_null<Main::Session*> session,
		const Api::AgentProvider &provider,
		AgentProviderRowColumns columns);

	void setInteractive(bool interactive);

private:
	void paintEvent(QPaintEvent *e) override;

	const AgentProviderRowColumns _columns;
	std::unique_ptr<Ui::Text::CustomEmoji> _icon;
	Ui::Text::String _title;
	Ui::Text::String _vendor;
	bool _interactive = true;

};

ProviderRow::ProviderRow(
	QWidget *parent,
	not_null<Main::Session*> session,
	const Api::AgentProvider &provider,
	AgentProviderRowColumns columns)
: RippleButton(parent, st::defaultRippleAnimation)
, _columns(columns)
, _icon(provider.iconEmojiId
	? session->data().customEmojiManager().create(
		provider.iconEmojiId,
		[=] { update(); },
		Data::CustomEmojiSizeTag::Large)
	: nullptr)
, _title(st::peerListBoxItem.nameStyle, provider.title)
, _vendor(st::defaultTextStyle, provider.vendor) {
	resize(width(), st::peerListBoxItem.height);
	setAccessibleName(provider.title);
	setAccessibleDescription(provider.vendor);
}

void ProviderRow::setInteractive(bool interactive) {
	_interactive = interactive;
	setPointerCursor(interactive);
	setAttribute(Qt::WA_TransparentForMouseEvents, !interactive);
	update();
}

void ProviderRow::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	if (_interactive) {
		if (isOver() || isDown()) {
			p.fillRect(e->rect(), st::windowBgOver);
		}
		paintRipple(p, 0, 0);
	}

	const auto &st = st::peerListBoxItem;
	const auto size = st::infoAgentProviderIconSize;
	const auto icon = QRect(
		_columns.iconLeft,
		(height() - size) / 2,
		size,
		size);
	if (_icon && _icon->ready()) {
		// WHY: the manager shares one instance per tag and document, so a size
		// override is lost when another view created it first; the tag's own
		// frame is scaled into the icon rect instead.
		const auto frame = Data::FrameSizeFromTag(
			Data::CustomEmojiSizeTag::Large) / style::DevicePixelRatio();
		const auto scale = size / float64(frame);
		auto hq = PainterHighQualityEnabler(p);
		p.save();
		p.translate(icon.topLeft());
		p.scale(scale, scale);
		_icon->paint(p, {
			.textColor = st.nameFg->c,
			.now = crl::now(),
		});
		p.restore();
	} else {
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(anim::with_alpha(
			st::windowSubTextFg->c,
			kIconPlaceholderOpacity));
		p.drawRoundedRect(icon, st::roundRadiusLarge, st::roundRadiusLarge);
	}

	const auto textLeft = _columns.textLeft;
	const auto available = width() - textLeft - _columns.textRight;
	p.setPen(st.nameFg);
	_title.draw(p, {
		.position = { textLeft, st.namePosition.y() },
		.outerWidth = width(),
		.availableWidth = available,
		.elisionLines = 1,
	});
	p.setPen(st.statusFg);
	_vendor.draw(p, {
		.position = { textLeft, st.statusPosition.y() },
		.outerWidth = width(),
		.availableWidth = available,
		.elisionLines = 1,
	});
}

[[nodiscard]] AgentProviderRowColumns BoxRowColumns() {
	return {
		.iconLeft = st::settingsButton.iconLeft,
		.textLeft = st::settingsButton.padding.left(),
		.textRight = st::settingsButton.padding.right(),
	};
}

void ResetPage(not_null<Ui::GenericBox*> box, const style::Box &st) {
	box->setFocusCallback(nullptr);
	box->clearButtons();
	box->verticalLayout()->clear();
	box->addTopButton(st::boxTitleClose, [=] {
		box->closeBox();
	})->setAccessibleName(tr::lng_close(tr::now));
	box->setStyle(st);
	box->scrollToY(0);
}

void ShowConnectedToast(
		not_null<Window::SessionController*> window,
		not_null<UserData*> bot,
		const QString &title) {
	const auto &startSt = st::historyPremiumViewSet;
	const auto st = std::make_shared<style::Toast>(st::historyPremiumToast);
	st->padding.setRight(
		startSt.style.font->width(tr::lng_bot_start(tr::now))
		- startSt.width);
	const auto username = bot->username();
	const auto name = username.isEmpty()
		? bot->name()
		: (u"@"_q + username);
	const auto weak = window->showToast({
		.title = tr::lng_agent_connected_title(tr::now, lt_title, title),
		.text = tr::lng_agent_connected_text(
			tr::now,
			lt_bot,
			tr::bold(name),
			tr::marked),
		.icon = &st::toastCheckIcon,
		.st = st.get(),
		.attach = RectPart::Bottom,
		.acceptinput = true,
		.duration = kConnectedToastDuration,
	});
	const auto strong = weak.get();
	if (!strong) {
		return;
	}
	const auto widget = strong->widget();
	widget->lifetime().add([st] {});
	const auto start = Ui::CreateChild<Ui::RoundButton>(
		widget.get(),
		tr::lng_bot_start(),
		startSt);
	start->show();
	start->setClickedCallback([=, origin = base::make_weak(window)] {
		if (const auto strong = weak.get()) {
			strong->hideAnimated();
		}
		if (const auto strong = origin.get()) {
			if (&strong->session() == &bot->session()) {
				strong->showPeerHistory(bot);
			}
		}
	});
	rpl::combine(
		widget->sizeValue(),
		start->sizeValue()
	) | rpl::on_next([=](QSize outer, QSize inner) {
		start->moveToRight(
			0,
			(outer.height() - inner.height()) / 2,
			outer.width());
	}, widget->lifetime());
}

void AddKeyLabelRow(
		not_null<Ui::VerticalLayout*> content,
		not_null<State*> state) {
	const auto row = content->add(
		object_ptr<Ui::VerticalLayout>(content),
		style::margins(),
		style::al_justify);
	const auto label = Ui::AddSubsectionTitle(
		row,
		tr::lng_agent_key_label());
	const auto error = Ui::CreateChild<Ui::FlatLabel>(
		row,
		tr::lng_agent_key_invalid(),
		st::infoAgentKeyError);
	const auto shift = st::defaultSubsectionTitle.style.font->ascent
		- st::infoAgentKeyError.style.font->ascent;
	rpl::combine(
		row->widthValue(),
		label->geometryValue(),
		label->naturalWidthValue(),
		error->naturalWidthValue()
	) | rpl::on_next([=](int width, QRect title, int titleWidth, int) {
		const auto right = width
			- st::editPeerDescriptionMargins.right()
			- state->keyField.textMargins.right();
		const auto left = title.x() + titleWidth;
		error->resizeToNaturalWidth(std::max(right - left, 0));
		error->moveToLeft(right - error->width(), title.y() + shift);
	}, error->lifetime());
	error->showOn(state->invalid.value());
}

void AddKeyAbout(
		not_null<Ui::VerticalLayout*> content,
		const QString &url) {
	auto link = url.isEmpty()
		? tr::lng_agent_key_about_link(tr::marked)
		: tr::lng_agent_key_about_link(tr::url(url));
	const auto about = Ui::AddDividerText(
		content,
		tr::lng_agent_key_about(lt_link, std::move(link), tr::marked));
	if (url.isEmpty()) {
		return;
	}
	about->setClickHandlerFilter([=](const auto &...) {
		UrlClickHandler::Open(url);
		return false;
	});
}

void AddConnectingGroup(
		not_null<Ui::RoundButton*> button,
		rpl::producer<bool> shown) {
	const auto group = Ui::CreateChild<Ui::RpWidget>(button.get());
	group->setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto spinner = Info::Statistics::InfiniteRadialAnimationWidget(
		group,
		st::infoAgentConnectingSpinnerSize);
	const auto label = Ui::CreateChild<Ui::FlatLabel>(
		group,
		tr::lng_agent_connecting(),
		st::infoAgentConnectingLabel);
	label->show();
	label->sizeValue() | rpl::on_next([=](QSize size) {
		const auto skip = st::infoAgentConnectingSkip;
		const auto height = std::max(spinner->height(), size.height());
		group->resize(spinner->width() + skip + size.width(), height);
		spinner->moveToLeft(0, (height - spinner->height()) / 2);
		label->moveToLeft(
			spinner->width() + skip,
			(height - size.height()) / 2);
	}, group->lifetime());
	rpl::combine(
		button->sizeValue(),
		group->sizeValue()
	) | rpl::on_next([=](QSize outer, QSize inner) {
		group->moveToLeft(
			(outer.width() - inner.width()) / 2,
			(outer.height() - inner.height()) / 2);
	}, group->lifetime());
	spinner->showOn(rpl::duplicate(shown));
	group->showOn(std::move(shown));
}

void SetConnecting(
		not_null<State*> state,
		const QPointer<Ui::RoundButton> &button,
		not_null<Ui::InputField*> field,
		bool connecting) {
	state->connecting = connecting;
	field->rawTextEdit()->setReadOnly(connecting);
	if (!button) {
		return;
	} else if (connecting) {
		button->clearState();
	}
	button->setDisabled(connecting);
	button->setAttribute(Qt::WA_TransparentForMouseEvents, connecting);
}

void ShowConnectFailure(
		not_null<Ui::GenericBox*> box,
		not_null<State*> state,
		const QString &title,
		Api::AgentError reason,
		const MTP::Error &error) {
	using Reason = Api::AgentError;
	if (reason == Reason::KeyInvalid) {
		state->invalid = true;
	} else if (reason == Reason::NoAccess) {
		box->closeBox();
	} else if (reason == Reason::ProviderUnavailable) {
		if (!MTP::IgnoreError(error)) {
			box->uiShow()->showToast(tr::lng_agent_provider_unavailable(
				tr::now,
				lt_title,
				title));
		}
	} else {
		MTP::ShowErrorFallback(box->uiShow(), error);
	}
}

void SubmitKey(
		not_null<Ui::GenericBox*> box,
		not_null<State*> state,
		not_null<Window::SessionController*> window,
		not_null<UserData*> bot,
		const Api::AgentProvider &provider,
		not_null<Ui::InputField*> field,
		const QPointer<Ui::RoundButton> &button) {
	if (state->connecting.current() || state->closed) {
		return;
	}
	const auto key = field->getLastText().trimmed();
	if (key.isEmpty()) {
		field->showError();
		return;
	}
	state->invalid = false;
	SetConnecting(state, button, field, true);

	const auto title = provider.title;
	const auto weak = base::make_weak(window);
	const auto done = crl::guard(field, [=] {
		if (state->closed) {
			return;
		}
		box->closeBox();
		if (const auto strong = weak.get()) {
			if (&strong->session() == &bot->session()) {
				ShowConnectedToast(strong, bot, title);
			}
		}
	});
	const auto fail = crl::guard(field, [=](
			Api::AgentError reason,
			const MTP::Error &error) {
		if (state->closed) {
			return;
		}
		SetConnecting(state, button, field, false);
		ShowConnectFailure(box, state, title, reason, error);
	});
	bot->session().api().agentProviders().connectProvider(
		provider.id,
		key,
		done,
		fail);
}

void ShowKeyStep(
		not_null<Ui::GenericBox*> box,
		not_null<State*> state,
		not_null<Window::SessionController*> window,
		not_null<UserData*> bot,
		const Api::AgentProvider &provider) {
	ResetPage(box, st::infoAgentKeyBox);
	state->connecting = false;
	state->invalid = false;
	state->keyStep = true;

	const auto content = box->verticalLayout();
	Ui::AddSkip(content);
	content->add(
		object_ptr<ProviderRow>(
			content,
			&bot->session(),
			provider,
			BoxRowColumns()),
		style::margins(),
		style::al_justify
	)->setInteractive(false);
	Ui::AddSkip(content);
	Ui::AddDivider(content);
	Ui::AddSkip(content);
	AddKeyLabelRow(content, state);
	const auto field = content->add(
		object_ptr<Ui::InputField>(
			content,
			state->keyField,
			Ui::InputField::Mode::NoNewlines,
			tr::lng_agent_key_placeholder(
				lt_vendor,
				rpl::single(provider.vendor))),
		st::editPeerDescriptionMargins,
		style::al_justify);
	field->setInputMethodHints(Qt::ImhLatinOnly
		| Qt::ImhNoAutoUppercase
		| Qt::ImhNoPredictiveText
		| Qt::ImhSensitiveData);
	Ui::AddSkip(content);
	AddKeyAbout(content, provider.keyUrl);

	const auto button = box->addButton(rpl::conditional(
		state->connecting.value(),
		rpl::single(QString()),
		tr::lng_agent_connect_button(
			lt_title,
			rpl::single(provider.title))));
	button->setFullRadius(true);
	AddConnectingGroup(button.data(), state->connecting.value());

	const auto submit = [=] {
		SubmitKey(box, state, window, bot, provider, field, button);
	};
	button->setClickedCallback(submit);
	field->submits() | rpl::on_next(submit, field->lifetime());
	field->changes() | rpl::on_next([=] {
		state->invalid = false;
	}, field->lifetime());
	box->boxClosing() | rpl::on_next([=] {
		field->setTextWithTags({}, Ui::InputField::HistoryAction::Clear);
	}, field->lifetime());

	box->setFocusCallback([=] {
		field->setFocusFast();
	});
	field->setFocusFast();

	if (const auto width = content->widthNoMargins(); width > 0) {
		content->resizeToWidth(width);
	}
}

void ShowProviderStep(
		not_null<Ui::GenericBox*> box,
		not_null<State*> state,
		not_null<Window::SessionController*> window,
		not_null<UserData*> bot) {
	ResetPage(box, st::infoAgentProviderBox);
	state->keyStep = false;

	const auto session = &bot->session();
	const auto content = box->verticalLayout();
	Ui::AddSkip(content);
	Ui::AddSubsectionTitle(content, tr::lng_agent_provider_title());
	const auto list = content->add(
		object_ptr<Ui::VerticalLayout>(content),
		style::margins(),
		style::al_justify);
	Ui::AddSkip(content);
	Ui::AddDividerText(content, tr::lng_agent_provider_about());

	session->api().agentProviders().catalogValue(
	) | rpl::map([](const Api::AgentCatalog &catalog) {
		return catalog.providers;
	}) | rpl::distinct_until_changed(
	) | rpl::on_next([=](const std::vector<Api::AgentProvider> &providers) {
		list->clear();
		for (const auto &provider : providers) {
			const auto row = list->add(
				object_ptr<ProviderRow>(
					list,
					session,
					provider,
					BoxRowColumns()),
				style::margins(),
				style::al_justify);
			row->setClickedCallback([=] {
				Ui::PostponeCall(box, [=] {
					if (!state->closed && !state->keyStep.current()) {
						ShowKeyStep(box, state, window, bot, provider);
					}
				});
			});
		}
		list->resizeToWidth(list->widthNoMargins());
	}, list->lifetime());

	if (const auto width = content->widthNoMargins(); width > 0) {
		content->resizeToWidth(width);
	}
}

void SetupHeader(
		not_null<Ui::GenericBox*> box,
		not_null<State*> state,
		not_null<Window::SessionController*> window,
		not_null<UserData*> bot) {
	const auto header = box->setPinnedToTopContent(
		object_ptr<Ui::FixedHeightWidget>(box, st::boxTitleHeight));
	const auto title = Ui::CreateChild<Ui::FlatLabel>(
		header.get(),
		rpl::conditional(
			state->keyStep.value(),
			tr::lng_agent_key_title(),
			tr::lng_agent_connect_title()),
		st::boxTitle);
	title->setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto back = Ui::CreateChild<Ui::IconButton>(
		header.get(),
		st::infoAgentConnectBack);
	back->setAccessibleName(tr::lng_go_back(tr::now));
	back->setClickedCallback([=] {
		Ui::PostponeCall(box, [=] {
			if (state->keyStep.current()
				&& !state->connecting.current()
				&& !state->closed) {
				ShowProviderStep(box, state, window, bot);
			}
		});
	});
	back->moveToLeft(0, 0);

	rpl::combine(
		header->widthValue(),
		title->naturalWidthValue(),
		state->keyStep.value()
	) | rpl::on_next([=](int width, int, bool keyStep) {
		const auto left = keyStep
			? st::infoAgentConnectBack.width
			: st::boxTitlePosition.x();
		const auto right = st::boxTitlePosition.x() + st::boxTitleClose.width;
		title->resizeToNaturalWidth(width - left - right);
		title->moveToLeft(left, st::boxTitlePosition.y(), width);
		back->setVisible(keyStep);
	}, header->lifetime());

	header->show();
	title->show();
}

} // namespace

object_ptr<Ui::RippleButton> MakeAgentProviderRow(
		QWidget *parent,
		not_null<Main::Session*> session,
		const Api::AgentProvider &provider,
		AgentProviderRowColumns columns) {
	return object_ptr<ProviderRow>(parent, session, provider, columns);
}

void AgentConnectBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> window,
		not_null<UserData*> bot) {
	box->setWidth(st::boxWideWidth);
	box->setNoContentMargin(true);

	const auto state = box->lifetime().make_state<State>();
	state->keyField.style.font = state->keyField.style.font->monospace();
	box->boxClosing() | rpl::on_next([=] {
		state->closed = true;
	}, box->lifetime());

	SetupHeader(box, state, window, bot);
	bot->session().api().agentProviders().requestCatalog();
	ShowProviderStep(box, state, window, bot);
}

} // namespace Info::Profile
