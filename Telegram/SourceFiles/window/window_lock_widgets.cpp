/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/window_lock_widgets.h"

#include "api/api_text_entities.h"
#include "base/platform/base_platform_info.h"
#include "base/call_delayed.h"
#include "base/openssl_help.h"
#include "base/system_unlock.h"
#include "core/application.h"
#include "data/data_user.h"
#include "info/profile/info_profile_values.h"
#include "lang/lang_keys.h"
#include "lottie/lottie_icon.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "settings/settings_common.h"
#include "storage/storage_domain.h"
#include "ui/controls/userpic_button.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/menu/menu_action.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/ui_utility.h"
#include "ui/vertical_list.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"
#include "window/window_slide_animation.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_passcode_box.h"
#include "styles/style_settings.h"
#include "styles/style_window.h"
#include "styles/style_window_lock_widgets.h"

#include <QtCore/QThreadPool>

namespace Window {
namespace {

constexpr auto kSystemUnlockDelay = crl::time(1000);

void WarmUpChatListFonts(not_null<PasscodeLockWidget*> lock) {
	// Keep the worker alive when unlocking destroys the lock screen.
	const auto pool = lock->window()->lifetime().make_state<QThreadPool>();
	// Warm up font fallback for bidi controls before showing chats.
	const auto text = st::wrap_rtl(QString());
	const auto finish = crl::guard(lock, [=] {
		if (!lock->isVisible() || Core::App().domain().started()) {
			return;
		}
		auto sample = Ui::Text::String();
		sample.setText(st::defaultTextStyle, text);
		sample.setText(st::semiboldTextStyle, text);
	});
	pool->start([
		normal = QFont(st::normalFont),
		semibold = QFont(st::semiboldFont),
		text,
		finish
	] {
		QFontMetricsF(normal).horizontalAdvance(text);
		QFontMetricsF(semibold).horizontalAdvance(text);
		crl::on_main(finish);
	});
}

} // namespace

PasscodeAttempt TryPasscode(
		const QString &passcode,
		Fn<void(bool correct)> done) {
	if (passcode.isEmpty()) {
		return PasscodeAttempt::Empty;
	} else if (!passcodeCanTry()) {
		return PasscodeAttempt::Flood;
	}
	auto utf8 = passcode.toUtf8();
	const auto cleanse = gsl::finally([&] {
		OPENSSL_cleanse(utf8.data(), utf8.size());
	});
	auto counted = [done = std::move(done)](bool correct) {
		if (!correct && Core::App().passcodeLocked()) {
			cSetPasscodeBadTries(cPasscodeBadTries() + 1);
			cSetPasscodeLastTry(crl::now());
		}
		done(correct);
	};
	return Core::App().domain().tryPasscode(utf8, std::move(counted))
		? PasscodeAttempt::Started
		: PasscodeAttempt::Busy;
}

base::unique_qptr<Ui::PopupMenu> CreateAccountsMenu(
		not_null<QWidget*> parent,
		not_null<Main::Session*> current) {
	const auto &st = st::popupMenuWithIcons;

	auto result = base::make_unique_q<Ui::PopupMenu>(parent.get(), st);
	const auto raw = result.get();
	const auto accounts = current->domain().orderedAccounts();

	for (const auto &account : accounts) {
		if (!account->sessionExists()) {
			continue;
		}
		const auto session = &account->session();
		if (session == current) {
			continue;
		}
		const auto user = session->user();
		auto owned = base::make_unique_q<Ui::Menu::Action>(
			raw->menu(),
			raw->menu()->st(),
			user->name(),
			nullptr,
			nullptr,
			nullptr);
		owned->setActionTriggered(crl::guard(session, [=] {
			Core::App().domain().maybeActivate(account);
		}));
		const auto userpic = Ui::CreateChild<Ui::UserpicButton>(
			owned.get(),
			user,
			st::lockSetupEmailUserpicSmall);
		userpic->move(st.menu.itemIconPosition);
		userpic->setAttribute(Qt::WA_TransparentForMouseEvents);
		raw->addAction(std::move(owned));

		account->sessionChanges(
		) | rpl::on_next([=] {
			raw->hideMenu(true);
		}, raw->lifetime());
	}

	return result;
}

LockWidget::LockWidget(QWidget *parent, not_null<Controller*> window)
: RpWidget(parent)
, _window(window) {
	show();
}

LockWidget::~LockWidget() = default;

not_null<Controller*> LockWidget::window() const {
	return _window;
}

void LockWidget::setInnerFocus() {
	setFocus();
}

void LockWidget::showAnimated(QPixmap oldContentCache) {
	_showAnimation = nullptr;

	showChildren();
	setInnerFocus();
	auto newContentCache = Ui::GrabWidget(this);
	hideChildren();

	_showAnimation = std::make_unique<Window::SlideAnimation>();
	_showAnimation->setRepaintCallback([=] { update(); });
	_showAnimation->setFinishedCallback([=] { showFinished(); });
	_showAnimation->setPixmaps(oldContentCache, newContentCache);
	_showAnimation->start();

	show();
}

void LockWidget::showFinished() {
	showChildren();
	_window->widget()->setInnerFocus();
	_showAnimation = nullptr;
	if (const auto controller = _window->sessionController()) {
		controller->clearSectionStack();
	}
}

void LockWidget::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	if (_showAnimation) {
		_showAnimation->paintContents(p);
		return;
	}
	paintContent(p);
}

void LockWidget::paintContent(QPainter &p) {
	p.fillRect(rect(), st::windowBg);
}

PasscodeLockWidget::PasscodeLockWidget(
	QWidget *parent,
	not_null<Controller*> window)
: LockWidget(parent, window)
, _passcode(this, st::passcodeInput, tr::lng_passcode_ph())
, _submit(this, tr::lng_passcode_submit(), st::passcodeSubmit)
, _logout(this, tr::lng_passcode_logout(tr::now)) {
	connect(_passcode, &Ui::MaskedInputField::changed, [=] { changed(); });
	connect(_passcode, &Ui::MaskedInputField::submitted, [=] { submit(); });
	_submit->setClickedCallback([=] { submit(); });
	_logout->setClickedCallback([=] {
		window->showLogoutConfirmation();
	});

	if (!Core::App().domain().started()) {
		paintRequest() | rpl::take(1) | rpl::on_next([=] {
			crl::on_main(this, [=] { WarmUpChatListFonts(this); });
		}, lifetime());
	}

	using namespace rpl::mappers;
	if (Core::App().settings().systemUnlockEnabled()) {
		_systemUnlockAvailable = base::SystemUnlockStatus(
			true
		) | rpl::map([](base::SystemUnlockAvailability status) {
			return status.withBiometrics
				? SystemUnlockType::Biometrics
				: status.withCompanion
				? SystemUnlockType::Companion
				: status.available
				? SystemUnlockType::Default
				: SystemUnlockType::None;
		});
		if (Core::App().domain().started()) {
			_systemUnlockAllowed = _systemUnlockAvailable.value();
			setupSystemUnlock();
		} else {
			setupSystemUnlockInfo();
		}
	}
}

void PasscodeLockWidget::setupSystemUnlockInfo() {
	const auto macos = [&] {
		return _systemUnlockAvailable.value(
		) | rpl::map([](SystemUnlockType type) {
			return (type == SystemUnlockType::Biometrics)
				? tr::lng_passcode_touchid()
				: (type == SystemUnlockType::Companion)
				? tr::lng_passcode_applewatch()
				: tr::lng_passcode_systempwd();
		}) | rpl::flatten_latest();
	};
	auto text = Platform::IsWindows()
		? tr::lng_passcode_winhello()
		: macos();
	const auto info = Ui::CreateChild<Ui::FlatLabel>(
		this,
		std::move(text),
		st::passcodeSystemUnlockLater);
	_logout->geometryValue(
	) | rpl::on_next([=](QRect logout) {
		info->resizeToWidth(width()
			- st::boxRowPadding.left()
			- st::boxRowPadding.right());
		info->moveToLeft(
			st::boxRowPadding.left(),
			logout.y() + logout.height() + st::passcodeSystemUnlockSkip);
	}, info->lifetime());
	info->showOn(_systemUnlockAvailable.value(
	) | rpl::map(rpl::mappers::_1 != SystemUnlockType::None));
}

void PasscodeLockWidget::setupSystemUnlock() {
	windowActiveValue() | rpl::skip(1) | rpl::filter([=](bool active) {
		return active
			&& !_systemUnlockSuggested
			&& !_systemUnlockCooldown.isActive();
	}) | rpl::on_next([=](bool) {
		[[maybe_unused]] auto refresh = base::SystemUnlockStatus();
		suggestSystemUnlock();
	}, lifetime());

	const auto button = Ui::CreateChild<Ui::IconButton>(
		_passcode.data(),
		st::passcodeSystemUnlock);
	if (!Platform::IsWindows()) {
		using namespace base;
		_systemUnlockAllowed.value(
		) | rpl::on_next([=](SystemUnlockType type) {
			const auto icon = (type == SystemUnlockType::Biometrics)
				? &st::passcodeSystemTouchID
				: (type == SystemUnlockType::Companion)
				? &st::passcodeSystemAppleWatch
				: &st::passcodeSystemSystemPwd;
			button->setIconOverride(icon, icon);
		}, button->lifetime());
	}
	button->showOn(_systemUnlockAllowed.value(
	) | rpl::map(rpl::mappers::_1 != SystemUnlockType::None));
	_passcode->sizeValue() | rpl::on_next([=](QSize size) {
		button->moveToRight(0, size.height() - button->height());
	}, button->lifetime());
	button->setClickedCallback([=] {
		const auto delay = st::passcodeSystemUnlock.ripple.hideDuration;
		base::call_delayed(delay, this, [=] {
			suggestSystemUnlock();
		});
	});
}

void PasscodeLockWidget::suggestSystemUnlock() {
	InvokeQueued(this, [=] {
		if (_systemUnlockSuggested) {
			return;
		}
		_systemUnlockCooldown.cancel();

		using namespace base;
		_systemUnlockAllowed.value(
		) | rpl::filter(
			rpl::mappers::_1 != SystemUnlockType::None
		) | rpl::take(1) | rpl::on_next([=] {
			const auto weak = base::make_weak(this);
			const auto done = [weak](SystemUnlockResult result) {
				crl::on_main([=] {
					if (const auto strong = weak.get()) {
						strong->systemUnlockDone(result);
					}
				});
			};
			SuggestSystemUnlock(
				this,
				(::Platform::IsWindows()
					? tr::lng_passcode_winhello_unlock(tr::now)
					: tr::lng_passcode_touchid_unlock(tr::now)),
				done);
		}, _systemUnlockSuggested);
	});
}

void PasscodeLockWidget::systemUnlockDone(base::SystemUnlockResult result) {
	if (result == base::SystemUnlockResult::Success) {
		Core::App().unlockPasscode();
		return;
	}
	_systemUnlockCooldown.callOnce(kSystemUnlockDelay);
	_systemUnlockSuggested.destroy();
	if (result == base::SystemUnlockResult::FloodError) {
		_error = tr::lng_flood_error(tr::now);
		_passcode->setFocusFast();
		update();
	}
}

void PasscodeLockWidget::paintContent(QPainter &p) {
	LockWidget::paintContent(p);

	p.setFont(st::passcodeHeaderFont);
	p.setPen(st::windowFg);
	p.drawText(QRect(0, _passcode->y() - st::passcodeHeaderHeight, width(), st::passcodeHeaderHeight), tr::lng_passcode_enter(tr::now), style::al_center);

	if (!_error.isEmpty()) {
		p.setFont(st::boxTextFont);
		p.setPen(st::boxTextFgError);
		p.drawText(QRect(0, _passcode->y() + _passcode->height(), width(), st::passcodeSubmitSkip), _error, style::al_center);
	}
}

void PasscodeLockWidget::submit() {
	auto done = crl::guard(this, [=](bool correct) {
		setDeriving(false);
		if (correct) {
			Core::App().unlockPasscode(); // Destroys this widget.
		} else {
			error();
		}
	});
	switch (TryPasscode(_passcode->text(), std::move(done))) {
	case PasscodeAttempt::Empty:
		_passcode->showError();
		return;
	case PasscodeAttempt::Flood:
		_error = tr::lng_flood_error(tr::now);
		_passcode->showError();
		update();
		return;
	case PasscodeAttempt::Busy:
		return;
	case PasscodeAttempt::Started:
		setDeriving(true);
		return;
	}
}

void PasscodeLockWidget::error() {
	_error = tr::lng_passcode_wrong(tr::now);
	_passcode->selectAll();
	_passcode->showError();
	update();
}

void PasscodeLockWidget::setDeriving(bool deriving) {
	_passcode->setDisabled(deriving);
	_submit->setDisabled(deriving);
	_submit->setAttribute(Qt::WA_TransparentForMouseEvents, deriving);
	_submit->setTextFgOverride(deriving
		? std::make_optional(st::passcodeSubmit.numbersTextFg->c)
		: std::nullopt);
	if (!deriving) {
		_passcode->setFocusFast();
	}
}

void PasscodeLockWidget::changed() {
	if (!_error.isEmpty()) {
		_error = QString();
		update();
	}
}

void PasscodeLockWidget::resizeEvent(QResizeEvent *e) {
	_passcode->move((width() - _passcode->width()) / 2, (height() / 3));
	_submit->move(_passcode->x(), _passcode->y() + _passcode->height() + st::passcodeSubmitSkip);
	_logout->move(_passcode->x() + (_passcode->width() - _logout->width()) / 2, _submit->y() + _submit->height() + st::linkFont->ascent);
}

void PasscodeLockWidget::setInnerFocus() {
	LockWidget::setInnerFocus();
	_passcode->setFocusFast();
}

SimLockWidget::SimLockWidget(QWidget *parent, not_null<Controller*> window)
: LockWidget(parent, window)
, _session(&window->sessionController()->session())
, _layout(this) {
	auto icon = Settings::CreateLottieIcon(
		_layout,
		{
			.name = u"cloud_password/intro"_q,
			.sizeOverride = st::normalBoxLottieSize,
		},
		{});
	_layout->add(std::move(icon.widget));
	base::call_delayed(
		st::slideDuration,
		this,
		[animate = std::move(icon.animate)] {
			animate(anim::repeat::once);
		});

	Ui::AddSkip(_layout, 3 * st::defaultVerticalListSkip);

	_layout->add(
		object_ptr<Ui::FlatLabel>(
			_layout,
			tr::lng_sim_lock_title(),
			st::lockSetupEmailTitle),
		style::al_top);

	Ui::AddSkip(_layout, 2 * st::defaultVerticalListSkip);

	auto phone = Info::Profile::PhoneValue(
		_session->user()
	) | rpl::map([](TextWithEntities value) {
		return tr::bold(
			value.text.replace(QChar(' '), QChar(QChar::Nbsp)));
	});
	_layout->add(
		object_ptr<Ui::FlatLabel>(
			_layout,
			tr::lng_sim_lock_about(
				lt_phone,
				std::move(phone),
				tr::marked),
			st::settingLocalPasscodeDescription),
		st::boxRowPadding,
		style::al_top);

	Ui::AddSkip(_layout, 4 * st::defaultVerticalListSkip);

	if (_session->domain().accountsAuthedCount() > 1) {
		_switch = _layout->add(
			object_ptr<Ui::RoundButton>(
				_layout,
				tr::lng_sim_lock_switch(),
				st::defaultBoxButton),
			style::al_top);
		_switch->setClickedCallback([=] { showAccountsMenu(); });

		Ui::AddSkip(_layout);
	}

	const auto logout = _layout->add(
		object_ptr<Ui::RoundButton>(
			_layout,
			tr::lng_settings_logout(),
			st::attentionBoxButton),
		style::al_top);
	logout->setClickedCallback([=] {
		if (!Core::App().passcodeLocked()
			&& window->maybeSession() == _session) {
			window->showLogoutConfirmation();
		}
	});

	_layout->resizeToWidth(st::lockSetupEmailLabelMaxWidth);
	rpl::combine(
		sizeValue(),
		_layout->heightValue()
	) | rpl::on_next([=](QSize size, int height) {
		_layout->move(
			(size.width() - _layout->width()) / 2,
			std::max((size.height() - height) / 2, 0));
	}, lifetime());
}

void SimLockWidget::showAccountsMenu() {
	_accountsMenu = CreateAccountsMenu(this, _session);
	_accountsMenu->setForcedOrigin(Ui::PanelAnimation::Origin::TopLeft);
	_accountsMenu->popup(
		_switch->mapToGlobal(QPoint(0, _switch->height())));
}

TermsLock TermsLock::FromMTP(
		Main::Session *session,
		const MTPDhelp_termsOfService &data) {
	const auto minAge = data.vmin_age_confirm();
	return {
		bytes::make_vector(data.vid().c_dataJSON().vdata().v),
		TextWithEntities {
			qs(data.vtext()),
			Api::EntitiesFromMTP(session, data.ventities().v) },
		(minAge ? std::make_optional(minAge->v) : std::nullopt),
		data.is_popup()
	};
}

TermsBox::TermsBox(
	QWidget*,
	const TermsLock &data,
	rpl::producer<QString> agree,
	rpl::producer<QString> cancel)
: _data(data)
, _agree(std::move(agree))
, _cancel(std::move(cancel)) {
}

TermsBox::TermsBox(
	QWidget*,
	const TextWithEntities &text,
	rpl::producer<QString> agree,
	rpl::producer<QString> cancel,
	bool attentionAgree)
: _data{ {}, text, std::nullopt, false }
, _agree(std::move(agree))
, _cancel(std::move(cancel))
, _attentionAgree(attentionAgree) {
}

rpl::producer<> TermsBox::agreeClicks() const {
	return _agreeClicks.events();
}

rpl::producer<> TermsBox::cancelClicks() const {
	return _cancelClicks.events();
}

void TermsBox::prepare() {
	setTitle(tr::lng_terms_header());

	auto check = std::make_unique<Ui::CheckView>(st::defaultCheck, false);
	const auto ageCheck = check.get();
	const auto age = _data.minAge
		? Ui::CreateChild<Ui::PaddingWrap<Ui::Checkbox>>(
			this,
			object_ptr<Ui::Checkbox>(
				this,
				tr::lng_terms_age(tr::now, lt_count, *_data.minAge),
				st::defaultCheckbox,
				std::move(check)),
			st::termsAgePadding)
		: nullptr;
	if (age) {
		age->resizeToNaturalWidth(st::boxWideWidth);
	}

	const auto content = setInnerWidget(
		object_ptr<Ui::PaddingWrap<Ui::FlatLabel>>(
			this,
			object_ptr<Ui::FlatLabel> (
				this,
				rpl::single(_data.text),
				st::termsContent),
			st::termsPadding),
		0,
		age ? age->height() : 0);
	const auto show = uiShow();
	content->entity()->setClickHandlerFilter([=](
			const ClickHandlerPtr &handler,
			Qt::MouseButton button) {
		const auto link = handler
			? handler->copyToClipboardText()
			: QString();
		if (TextUtilities::RegExpMention().match(link).hasMatch()) {
			_lastClickedMention = link;
			show->showToast(
				tr::lng_terms_agree_to_proceed(tr::now, lt_bot, link));
			return false;
		}
		return true;
	});

	const auto errorAnimationCallback = [=] {
		const auto check = ageCheck;
		const auto error = _ageErrorAnimation.value(
			_ageErrorShown ? 1. : 0.);
		if (error == 0.) {
			check->setUntoggledOverride(std::nullopt);
		} else {
			const auto color = anim::color(
				st::defaultCheck.untoggledFg,
				st::boxTextFgError,
				error);
			check->setUntoggledOverride(color);
		}
	};
	const auto toggleAgeError = [=](bool shown) {
		if (_ageErrorShown != shown) {
			_ageErrorShown = shown;
			_ageErrorAnimation.start(
				[=] { errorAnimationCallback(); },
				_ageErrorShown ? 0. : 1.,
				_ageErrorShown ? 1. : 0.,
				st::defaultCheck.duration);
		}
	};

	const auto &agreeStyle = _attentionAgree
		? st::attentionBoxButton
		: st::defaultBoxButton;
	addButton(std::move(_agree), [=] {}, agreeStyle)->clicks(
	) | rpl::filter([=] {
		if (age && !age->entity()->checked()) {
			toggleAgeError(true);
			return false;
		}
		return true;
	}) | rpl::to_empty | rpl::start_to_stream(_agreeClicks, lifetime());

	if (_cancel) {
		addButton(std::move(_cancel), [] {})->clicks(
		) | rpl::to_empty | rpl::start_to_stream(_cancelClicks, lifetime());
	}

	if (age) {
		age->entity()->checkedChanges(
		) | rpl::on_next([=] {
			toggleAgeError(false);
		}, age->lifetime());

		heightValue(
		) | rpl::on_next([=](int height) {
			age->moveToLeft(0, height - age->height());
		}, age->lifetime());
	}

	content->resizeToWidth(st::boxWideWidth);

	using namespace rpl::mappers;
	rpl::combine(
		content->heightValue(),
		age ? age->heightValue() : rpl::single(0),
		_1 + _2
	) | rpl::on_next([=](int height) {
		setDimensions(st::boxWideWidth, height);
	}, content->lifetime());
}

void TermsBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Enter || e->key() == Qt::Key_Return) {
		if (!e->isAutoRepeat()) {
			triggerButton(0);
		}
	} else {
		BoxContent::keyPressEvent(e);
	}
}

QString TermsBox::lastClickedMention() const {
	return _lastClickedMention;
}

} // namespace Window
