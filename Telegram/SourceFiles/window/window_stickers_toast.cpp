/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/window_stickers_toast.h"

#include "boxes/premium_limits_box.h"
#include "boxes/stickers_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_premium_limits.h"
#include "data/data_session.h"
#include "data/stickers/data_stickers.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "settings/sections/settings_premium.h"
#include "settings/sections/settings_stickers.h"
#include "ui/controls/custom_emoji_toast_icon.h"
#include "ui/dynamic_image.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/image/image_prepare.h"
#include "ui/painter.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "window/section_widget.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"

namespace Window {
namespace {

constexpr auto kToastDuration = 5 * crl::time(1000);

struct ToastState {
	base::weak_ptr<Ui::Toast::Instance> toast;
	bool boxShown = false;
};

struct InChatToastArgs {
	TextWithEntities text;
	const style::icon *icon = nullptr;
	QString iconLottie;
	object_ptr<Ui::RpWidget> iconContent = { nullptr };
	QString buttonText;
	Fn<void()> buttonCallback;
	Ui::Toast::ClickHandlerFilter filter;
};

[[nodiscard]] object_ptr<Ui::RpWidget> MakeGifToastIcon(
		not_null<DocumentData*> document,
		int size) {
	auto result = object_ptr<Ui::RpWidget>((QWidget*)nullptr);
	const auto raw = result.data();
	raw->resize(size, size);
	raw->setAttribute(Qt::WA_TransparentForMouseEvents);

	struct State {
		std::shared_ptr<Ui::DynamicImage> image;
		QImage rounded;
	};
	const auto state = raw->lifetime().make_state<State>();
	state->image = Ui::MakeDocumentThumbnailCenterCrop(
		document,
		Data::FileOriginSavedGifs());
	state->image->subscribeToUpdates([=] {
		state->rounded = QImage();
		raw->update();
	});

	raw->paintRequest() | rpl::on_next([=] {
		if (state->rounded.isNull()) {
			auto frame = state->image->image(size);
			if (!frame.isNull()) {
				state->rounded = Images::Round(
					std::move(frame),
					ImageRoundRadius::Small);
			}
		}
		if (!state->rounded.isNull()) {
			QPainter(raw).drawImage(
				QRect(0, 0, size, size),
				state->rounded);
		}
	}, raw->lifetime());

	return result;
}

[[nodiscard]] TextWithEntities LimitToastText(
		const Data::PremiumLimits &limits,
		bool isGifs,
		bool canIncrease) {
	const auto current = isGifs
		? limits.gifsCurrent()
		: limits.stickersFavedCurrent();
	const auto premium = isGifs
		? limits.gifsPremium()
		: limits.stickersFavedPremium();
	auto result = tr::bold((isGifs
		? tr::lng_saved_gif_limit_title
		: tr::lng_fave_sticker_limit_title)(tr::now, lt_count, current)
	).append('\n');
	if (canIncrease) {
		result.append((isGifs
			? tr::lng_saved_gif_limit_more
			: tr::lng_fave_sticker_limit_more)(
				tr::now,
				lt_count,
				premium,
				lt_link,
				tr::link(tr::bold((isGifs
					? tr::lng_saved_gif_limit_link
					: tr::lng_fave_sticker_limit_link)(tr::now))),
				tr::marked));
	} else {
		result.append((isGifs
			? tr::lng_saved_gif_limit_final
			: tr::lng_fave_sticker_limit_final)(tr::now));
	}
	return result;
}

[[nodiscard]] SessionController *ResolveTargetWindow(
		not_null<Main::Session*> session,
		const std::shared_ptr<ChatHelpers::Show> &show = nullptr) {
	if (show && show->valid() && (&show->session() == session)) {
		if (const auto window = show->resolveWindow()) {
			return window;
		}
	}
	auto fallback = (SessionController*)nullptr;
	for (const auto &controller : session->windows()) {
		if (controller->widget()->isActiveWindow()) {
			return controller;
		} else if (!fallback || controller->isPrimary()) {
			fallback = controller;
		}
	}
	return fallback;
}

[[nodiscard]] not_null<SessionController*> ResolvePrimaryWindow(
		not_null<SessionController*> controller) {
	if (controller->isPrimary()) {
		return controller;
	}
	for (const auto &window : controller->session().windows()) {
		if (window->isPrimary()) {
			return window;
		}
	}
	return controller;
}

void ShowInChatToast(
		not_null<SessionController*> controller,
		not_null<ToastState*> state,
		const std::shared_ptr<ChatHelpers::Show> &show,
		InChatToastArgs &&args) {
	const auto session = &controller->session();
	auto parent = (QWidget*)nullptr;
	auto chat = (AbstractSectionWidget*)nullptr;
	const auto externalParent = (show
		&& show->valid()
		&& (&show->session() == session)
		&& (show->toastParent()->window() != controller->widget()))
		? show->toastParent().get()
		: nullptr;
	const auto content = controller->widget()->sessionContent();
	if (!externalParent
		&& content
		&& (content->controller() == controller)
		&& !controller->activeLayerSection()
		&& !state->boxShown) {
		if (const auto column = content->chatColumn()) {
			if (!column->isHidden()) {
				chat = column;
				parent = column;
			}
		}
	}
	if (!parent) {
		parent = externalParent
			? externalParent
			: (show && show->valid() && (&show->session() == session))
			? show->toastParent().get()
			: controller->widget()->bodyWidget();
	}

	const auto &st = st::historyPremiumToast;
	const auto &viewSt = st::historyPremiumViewSet;
	const auto hasButton = !args.buttonText.isEmpty();
	const auto rightSkip = hasButton
		? (viewSt.style.font->width(args.buttonText)
			- viewSt.width
			- st.padding.right())
		: 0;
	const auto computeOffset = [weak = QPointer<AbstractSectionWidget>(chat)] {
		if (!weak) {
			return 0;
		}
		const auto rect = weak->mapFromGlobal(weak->floatPlayerAvailableRect());
		return std::max(weak->height() - rect.y() - rect.height(), 0);
	};
	const auto offset = chat
		? std::make_shared<rpl::variable<int>>(computeOffset())
		: nullptr;
	const auto hasFilter = bool(args.filter);
	const auto toast = std::make_shared<base::weak_ptr<Ui::Toast::Instance>>();
	auto filter = hasFilter
		? Ui::Toast::ClickHandlerFilter([=, inner = std::move(args.filter)](
				const ClickHandlerPtr &handler,
				Qt::MouseButton button) {
			if (button == Qt::LeftButton) {
				if (const auto strong = toast->get()) {
					strong->hideAnimated();
					(*toast) = nullptr;
				}
			}
			return inner(handler, button);
		})
		: Ui::Toast::ClickHandlerFilter();

	if (const auto previous = state->toast.get()) {
		previous->hideAnimated();
	}
	const auto hasIconContent = bool(args.iconContent);
	auto config = Ui::Toast::Config{
		.text = std::move(args.text),
		.filter = std::move(filter),
		.similarLines = true,
		.icon = hasIconContent ? nullptr : args.icon,
		.iconLottie = hasIconContent ? QString() : std::move(args.iconLottie),
		.iconLottieSize = st::toastLottieIconSize,
		.iconContent = std::move(args.iconContent),
		.st = &st,
		.attach = externalParent ? RectPart::None : RectPart::Bottom,
		.addToAttachSide = offset ? offset->value() : rpl::producer<int>(),
		.acceptinput = hasButton || hasFilter,
		.duration = kToastDuration,
	};
	if (rightSkip > 0) {
		config.padding = rpl::single(QMargins(0, 0, rightSkip, 0));
	}
	const auto weak = Ui::Toast::Show(parent, std::move(config));
	const auto strong = weak.get();
	if (!strong) {
		state->toast = nullptr;
		return;
	}
	(*toast) = weak;
	state->toast = weak;
	const auto widget = strong->widget();
	if (parent == controller->widget()->bodyWidget()) {
		rpl::merge(
			controller->widget()->ui_layerShownValue(),
			controller->boxShownValue()
		) | rpl::on_next([=](bool shown) {
			if (shown) {
				if (const auto strong = weak.get()) {
					strong->widget()->raise();
				}
			}
		}, widget->lifetime());
	}
	if (chat && offset) {
		const auto update = [computeOffset, offset] {
			*offset = computeOffset();
		};
		rpl::merge(
			chat->sizeValue() | rpl::to_empty,
			content->floatPlayerAreaUpdates()
		) | rpl::on_next([=] {
			crl::on_main(widget.get(), update);
		}, widget->lifetime());
		const auto initial = controller->activeChatCurrent();
		controller->activeChatChanges(
		) | rpl::on_next([=](Dialogs::Key key) {
			if (key != initial) {
				if (const auto strong = weak.get()) {
					strong->hideAnimated();
				}
			}
		}, widget->lifetime());
	}
	if (!hasButton) {
		return;
	}
	const auto button = Ui::CreateChild<Ui::RoundButton>(
		widget.get(),
		rpl::single(args.buttonText),
		viewSt);
	button->show();
	button->setClickedCallback([
		=,
		callback = std::move(args.buttonCallback)
	] {
		if (const auto strong = weak.get()) {
			strong->hideAnimated();
		}
		if (callback) {
			callback();
		}
	});
	rpl::combine(
		widget->sizeValue(),
		button->sizeValue()
	) | rpl::on_next([=](QSize outer, QSize inner) {
		button->moveToRight(
			0,
			(outer.height() - inner.height()) / 2,
			outer.width());
	}, widget->lifetime());
}

void ShowLimitToast(
		not_null<SessionController*> controller,
		not_null<ToastState*> state,
		const Data::SavedMediaLimitEvent &event) {
	const auto session = &controller->session();
	const auto limits = Data::PremiumLimits(session);
	const auto isGifs = (event.type == Data::SavedMediaLimitEvent::Type::SavedGifs);
	const auto canIncrease = !session->premium()
		&& session->premiumPossible()
		&& (isGifs
			? (limits.gifsCurrent() < limits.gifsPremium())
			: (limits.stickersFavedCurrent() < limits.stickersFavedPremium()));
	auto text = LimitToastText(limits, isGifs, canIncrease);
	const auto ref = LimitsPremiumRef(isGifs ? "saved_gifs" : "stickers_faved");
	auto filter = Ui::Toast::ClickHandlerFilter();
	if (canIncrease) {
		filter = crl::guard(controller, [=](
				const ClickHandlerPtr &,
				Qt::MouseButton button) {
			if (button == Qt::LeftButton) {
				Settings::ShowPremium(controller, ref);
			}
			return false;
		});
	}
	const auto side = Ui::Emoji::GetCustomSizeLarge();
	const auto hasGifThumb = isGifs
		&& event.document
		&& (event.document->hasThumbnail()
			|| !event.document->inlineThumbnailBytes().isEmpty());
	auto iconContent = hasGifThumb
		? MakeGifToastIcon(event.document, side)
		: (!isGifs && event.document && event.document->sticker())
		? Ui::MakeCustomEmojiToastIcon(
			session,
			event.document->id,
			QSize(side, side))
		: object_ptr<Ui::RpWidget>{ nullptr };
	ShowInChatToast(controller, state, event.show, {
		.text = std::move(text),
		.icon = canIncrease ? nullptr : &st::historyInfoToastIcon,
		.iconLottie = canIncrease ? u"toast/star_premium_2"_q : QString(),
		.iconContent = std::move(iconContent),
		.filter = std::move(filter),
	});
}

void ShowArchivedToast(
		not_null<SessionController*> controller,
		not_null<ToastState*> state,
		const Data::StickersArchivedEvent &event) {
	auto text = ((event.count == 1) && !event.firstTitle.isEmpty())
		? tr::bold(tr::lng_undo_pack_archived(
			tr::now,
			lt_name,
			tr::marked(event.firstTitle),
			tr::rich).text)
		: tr::bold(tr::lng_undo_packs_archived(
			tr::now,
			lt_count,
			event.count));
	text.append('\n').append((event.type == Data::StickersType::Emoji)
		? tr::lng_emoji_packs_archived(tr::now)
		: tr::lng_stickers_packs_archived(tr::now));
	ShowInChatToast(controller, state, nullptr, {
		.text = std::move(text),
		.iconLottie = u"toast/chats_archived"_q,
		.buttonText = tr::lng_menu_settings(tr::now),
		.buttonCallback = crl::guard(controller, [=, type = event.type] {
			const auto target = ResolvePrimaryWindow(controller);
			target->window().activate();
			if (type == Data::StickersType::Masks) {
				target->show(Box<StickersBox>(
					target->uiShow(),
					StickersBox::Section::Archived,
					true));
			} else {
				target->showSettings((type == Data::StickersType::Emoji)
					? Settings::ArchivedEmojiPacksId()
					: Settings::ArchivedStickersId());
			}
		}),
	});
}

} // namespace

void SetupStickersToasts(not_null<SessionController*> controller) {
	const auto state = controller->lifetime().make_state<ToastState>();
	controller->boxShownValue(
	) | rpl::on_next([=](bool shown) {
		state->boxShown = shown;
	}, controller->lifetime());
	const auto &stickers = controller->session().data().stickers();
	stickers.setsArchived(
	) | rpl::on_next([=](const Data::StickersArchivedEvent &event) {
		crl::on_main(controller.get(), [=] {
			if (ResolveTargetWindow(&controller->session()) == controller) {
				ShowArchivedToast(controller, state, event);
			}
		});
	}, controller->lifetime());
	stickers.savedMediaLimitReached(
	) | rpl::on_next([=](const Data::SavedMediaLimitEvent &event) {
		if (ResolveTargetWindow(&controller->session(), event.show)
			== controller) {
			ShowLimitToast(controller, state, event);
		}
	}, controller->lifetime());
}

} // namespace Window
