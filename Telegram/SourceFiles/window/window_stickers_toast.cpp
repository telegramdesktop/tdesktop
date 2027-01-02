/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/window_stickers_toast.h"

#include "base/event_filter.h"
#include "boxes/premium_limits_box.h"
#include "boxes/stickers_box.h"
#include "boxes/transfer_gift_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "chat_helpers/tabbed_selector.h"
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
#include "window/section_widget.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"

namespace Window {
namespace {

constexpr auto kToastDuration = 5 * crl::time(1000);

using LastToasts = base::flat_map<
	not_null<QWidget*>,
	base::weak_ptr<Ui::Toast::Instance>>;

struct ToastPlacement {
	not_null<QWidget*> parent;
	AbstractSectionWidget *chat = nullptr;
	bool external = false;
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

[[nodiscard]] bool IsBoxShown(not_null<SessionController*> controller) {
	auto shown = false;
	auto lifetime = rpl::lifetime();
	controller->boxShownValue(
	) | rpl::take(1) | rpl::on_next([&](bool value) {
		shown = value;
	}, lifetime);
	return shown;
}

[[nodiscard]] SessionController *ResolveTargetWindow(
		not_null<Main::Session*> session) {
	for (const auto &controller : session->windows()) {
		if (controller->widget()->isActiveWindow()) {
			return controller;
		}
	}
	return session->windows().empty()
		? nullptr
		: session->tryResolveWindow();
}

[[nodiscard]] SessionController *ResolveWindowForShow(
		not_null<Main::Session*> session,
		const std::shared_ptr<ChatHelpers::Show> &show) {
	if (!show || !show->valid() || (&show->session() != session)) {
		return nullptr;
	}
	const auto parentWindow = show->toastParent()->window();
	for (const auto &controller : session->windows()) {
		if (controller->widget() == parentWindow) {
			return controller;
		}
	}
	return show->resolveWindow();
}

[[nodiscard]] SessionController *ResolveWindowForPeer(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer) {
	auto fallback = (SessionController*)nullptr;
	for (const auto &controller : session->windows()) {
		if (controller->activeChatCurrent().peer() == peer) {
			if (controller->widget()->isActiveWindow()) {
				return controller;
			} else if (!fallback) {
				fallback = controller;
			}
		}
	}
	return fallback ? fallback : ResolveTargetWindow(session);
}

void KeepToastAboveTabbedPanel(
		not_null<SessionController*> controller,
		not_null<AbstractSectionWidget*> chat,
		base::weak_ptr<Ui::Toast::Instance> weak) {
	const auto strong = weak.get();
	if (!strong) {
		return;
	}
	const auto widget = strong->widget();
	const auto weakChat = QPointer<AbstractSectionWidget>(chat);
	const auto weakController = base::make_weak(controller);
	const auto raiseAbovePanel = [=] {
		const auto strong = weak.get();
		const auto strongController = weakController.get();
		if (!strong || !weakChat || !strongController) {
			return;
		}
		const auto panel = strongController->tabbedSelector()->parentWidget();
		if (!panel || panel->parentWidget() != weakChat) {
			return;
		}
		const auto &children = weakChat->children();
		const auto toastIndex = children.indexOf(strong->widget().get());
		const auto panelIndex = children.indexOf(panel);
		if (toastIndex >= 0 && panelIndex > toastIndex) {
			strong->widget()->raise();
		}
	};
	const auto panelLifetime = widget->lifetime().make_state<rpl::lifetime>();
	const auto watchPanel = [=] {
		panelLifetime->destroy();
		const auto strongController = weakController.get();
		if (!strongController || !weakChat) {
			return;
		}
		const auto panel = strongController->tabbedSelector()->parentWidget();
		if (!panel || panel->parentWidget() != weakChat) {
			return;
		}
		base::install_event_filter(panel, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::Show
				|| e->type() == QEvent::ZOrderChange) {
				crl::on_main(widget.get(), raiseAbovePanel);
			}
			return base::EventFilterResult::Continue;
		}, *panelLifetime);
	};
	watchPanel();
	raiseAbovePanel();
	controller->tabbedSelector()->shownValue(
	) | rpl::on_next([=](bool shown) {
		if (shown) {
			watchPanel();
			crl::on_main(widget.get(), raiseAbovePanel);
		}
	}, widget->lifetime());
}

[[nodiscard]] ToastPlacement ResolveToastPlacement(
		not_null<SessionController*> controller,
		const std::shared_ptr<ChatHelpers::Show> &show) {
	const auto session = &controller->session();
	const auto validShow = show
		&& show->valid()
		&& (&show->session() == session);
	if (validShow && (show->toastParent()->window() != controller->widget())) {
		return {
			.parent = show->toastParent(),
			.external = true,
		};
	}
	const auto content = controller->widget()->sessionContent();
	if (content
		&& (content->controller() == controller)
		&& !controller->activeLayerSection()
		&& !IsBoxShown(controller)) {
		if (const auto column = content->chatColumn()) {
			if (!column->isHidden()) {
				return {
					.parent = column,
					.chat = column,
				};
			}
		}
	}
	return {
		.parent = validShow
			? show->toastParent()
			: controller->widget()->bodyWidget(),
	};
}

void ShowInChatToast(
		not_null<SessionController*> controller,
		const std::shared_ptr<LastToasts> &lastToasts,
		const std::shared_ptr<ChatHelpers::Show> &show,
		Ui::Toast::Config &&config,
		rpl::producer<QString> action = nullptr,
		Fn<void()> actionCallback = nullptr) {
	const auto placement = ResolveToastPlacement(controller, show);
	const auto chat = placement.chat;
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
	const auto toast = std::make_shared<base::weak_ptr<Ui::Toast::Instance>>();
	if (auto inner = base::take(config.filter)) {
		config.acceptinput = true;
		config.filter = [=, inner = std::move(inner)](
				const ClickHandlerPtr &handler,
				Qt::MouseButton button) {
			if (button == Qt::LeftButton) {
				if (const auto strong = toast->get()) {
					strong->hideAnimated();
					(*toast) = nullptr;
				}
			}
			return inner(handler, button);
		};
	}

	const auto hostWindow = not_null(placement.parent->window());
	const auto existing = lastToasts->find(hostWindow);
	if (existing != lastToasts->end()) {
		const auto previous = base::take(existing->second);
		lastToasts->erase(existing);
		if (const auto strong = previous.get()) {
			strong->hideAnimated();
		}
	}
	config.similarLines = true;
	config.iconLottieSize = st::toastLottieIconSize;
	config.st = &st::historyPremiumToast;
	config.attach = placement.external ? RectPart::None : RectPart::Bottom;
	config.addToAttachSide = offset ? offset->value() : rpl::producer<int>();
	config.duration = kToastDuration;

	const auto weak = actionCallback
		? ::ShowToastWithAction(
			placement.parent,
			std::move(config),
			std::move(action),
			std::move(actionCallback))
		: Ui::Toast::Show(placement.parent, std::move(config));
	const auto strong = weak.get();
	if (!strong) {
		return;
	}
	(*toast) = weak;
	(*lastToasts)[hostWindow] = weak;
	const auto widget = strong->widget();
	widget->lifetime().add([
		weakToasts = std::weak_ptr<LastToasts>(lastToasts),
		hostWindow,
		raw = strong
	] {
		if (const auto map = weakToasts.lock()) {
			const auto i = map->find(hostWindow);
			if (i != map->end()
				&& (!i->second.get() || i->second.get() == raw)) {
				map->erase(i);
			}
		}
	});
	if (placement.parent == controller->widget()->bodyWidget()) {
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
		const auto content = controller->widget()->sessionContent();
		const auto update = [computeOffset, offset] {
			*offset = computeOffset();
		};
		rpl::merge(
			chat->sizeValue() | rpl::to_empty,
			content->floatPlayerAreaUpdates()
		) | rpl::on_next([=] {
			crl::on_main(widget.get(), update);
		}, widget->lifetime());
		KeepToastAboveTabbedPanel(controller, chat, weak);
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
}

void ShowLimitToast(
		not_null<SessionController*> controller,
		const std::shared_ptr<LastToasts> &lastToasts,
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
	const auto hasIconContent = bool(iconContent);
	ShowInChatToast(
		controller,
		lastToasts,
		event.show,
		{
			.text = std::move(text),
			.filter = std::move(filter),
			.icon = (hasIconContent || canIncrease)
				? nullptr
				: &st::historyInfoToastIcon,
			.iconLottie = (!hasIconContent && canIncrease)
				? u"toast/star_premium_2"_q
				: QString(),
			.iconContent = std::move(iconContent),
		});
}

void ShowArchivedToast(
		not_null<SessionController*> controller,
		const std::shared_ptr<LastToasts> &lastToasts,
		const Data::StickersArchivedEvent &event) {
	const auto session = &controller->session();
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
		: (event.type == Data::StickersType::Masks)
		? tr::lng_masks_packs_archived(tr::now)
		: tr::lng_stickers_packs_archived(tr::now));
	ShowInChatToast(
		controller,
		lastToasts,
		nullptr,
		{
			.text = std::move(text),
			.iconLottie = u"toast/chats_archived"_q,
		},
		tr::lng_menu_settings(),
		crl::guard(session, [=, type = event.type] {
			const auto target = session->tryResolveWindow();
			if (!target) {
				return;
			}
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
		}));
}

} // namespace

void SetupStickersToasts(not_null<Main::Session*> session) {
	const auto lastToasts = std::make_shared<LastToasts>();
	const auto &stickers = session->data().stickers();
	stickers.setsArchived(
	) | rpl::on_next([=](const Data::StickersArchivedEvent &event) {
		crl::on_main(session.get(), [=] {
			if (const auto controller = ResolveTargetWindow(session)) {
				ShowArchivedToast(controller, lastToasts, event);
			}
		});
	}, session->lifetime());
	stickers.savedMediaLimitReached(
	) | rpl::on_next([=](const Data::SavedMediaLimitEvent &event) {
		const auto controller = event.show
			? ResolveWindowForShow(session, event.show)
			: event.peer
			? ResolveWindowForPeer(session, event.peer)
			: nullptr;
		if (controller) {
			ShowLimitToast(controller, lastToasts, event);
		}
	}, session->lifetime());
}

} // namespace Window
