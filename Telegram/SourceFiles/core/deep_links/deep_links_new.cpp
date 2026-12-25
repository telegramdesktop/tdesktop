/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "apiwrap.h"
#include "boxes/peers/create_managed_bot_box.h"
#include "boxes/peers/invite_to_bot_box.h"
#include "core/deep_links/deep_links_router.h"
#include "core/file_utilities.h"
#include "data/data_peer_id.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "media/stories/media_stories_post.h"
#include "ui/boxes/confirm_box.h"
#include "ui/toast/toast.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"

namespace Core::DeepLinks {
namespace {

Result ShowPostStory(const Context &ctx) {
	if (!ctx.controller) {
		return Result::NeedsAuth;
	}
	const auto self = ctx.controller->session().user();
	const auto filter = (ctx.path.toLower() == u"video"_q)
		? (u"Video Files (*.mp4 *.mov *.m4v);;"_q
			+ FileDialog::AllFilesFilter())
		: FileDialog::ImagesOrAllFilter();
	Media::Stories::PostStory(ctx.controller, self, {}, filter);
	return Result::Handled;
}

Result ShowNewGroup(const Context &ctx) {
	if (!ctx.controller) {
		return Result::NeedsAuth;
	}
	ctx.controller->showNewGroup();
	return Result::Handled;
}

Result ShowNewChannel(const Context &ctx) {
	if (!ctx.controller) {
		return Result::NeedsAuth;
	}
	ctx.controller->showNewChannel();
	return Result::Handled;
}

Result ShowAddContact(const Context &ctx) {
	if (!ctx.controller) {
		return Result::NeedsAuth;
	}
	ctx.controller->showAddContact();
	return Result::Handled;
}

Result ShowNewBot(const Context &ctx) {
	if (!ctx.controller) {
		return Result::NeedsAuth;
	}
	const auto manager = ctx.params.value(u"manager"_q);
	const auto username = ctx.params.value(u"username"_q);
	const auto title = ctx.params.value(u"name"_q);
	if (manager.isEmpty()) {
		return Result::Handled;
	}
	const auto session = &ctx.controller->session();
	const auto weak = base::make_weak(ctx.controller);
	session->api().request(MTPcontacts_ResolveUsername(
		MTP_flags(0),
		MTP_string(manager),
		MTP_string()
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		const auto strong = weak.get();
		if (!strong) {
			return;
		}
		result.match([&](const MTPDcontacts_resolvedPeer &data) {
			strong->session().data().processUsers(data.vusers());
			strong->session().data().processChats(data.vchats());
			const auto peerId = peerFromMTP(data.vpeer());
			if (const auto managerBot = strong->session().data().userLoaded(
					peerToUser(peerId))) {
				if (!managerBot->isBot()) {
					return;
				}
				if (!managerBot->botInfo->canManageBots) {
					strong->showToast(
						tr::lng_create_bot_no_manage(
							tr::now,
							lt_bot,
							u"@"_q + managerBot->username()));
					return;
				}
				ShowCreateManagedBotBox({
					.show = strong->uiShow(),
					.manager = managerBot,
					.suggestedName = title,
					.suggestedUsername = username,
					.viaDeeplink = true,
					.done = [weak, managerBot](not_null<UserData*> createdBot) {
						if (const auto strong = weak.get()) {
							strong->showPeerHistory(createdBot);
							strong->showToast({
								.title = tr::lng_managed_bot_created_title(
									tr::now,
									lt_name,
									createdBot->name()),
								.text = { tr::lng_managed_bot_created_text(
									tr::now,
									lt_parent_name,
									managerBot->name()) },
								.icon = &st::toastCheckIcon,
							});
						}
					},
				});
			}
		});
	}).send();
	return Result::Handled;
}

void ShowResolvedBotInvite(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	const auto user = peer->asUser();
	if (user && CanInviteToBot(user)) {
		ShowInviteToBotBox(controller->uiShow(), user);
	} else {
		controller->showPeerByLink(peer);
	}
}

Result ShowBotInvite(const Context &ctx) {
	if (!ctx.controller) {
		return Result::NeedsAuth;
	}
	const auto username = ctx.params.value(u"username"_q);
	if (username.isEmpty()) {
		return Result::Handled;
	}
	const auto session = &ctx.controller->session();
	const auto weak = base::make_weak(ctx.controller);
	session->api().request(MTPcontacts_ResolveUsername(
		MTP_flags(0),
		MTP_string(username),
		MTP_string()
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		const auto &data = result.data();
		session->data().processUsers(data.vusers());
		session->data().processChats(data.vchats());
		const auto strong = weak.get();
		const auto peerId = peerFromMTP(data.vpeer());
		if (strong && peerId) {
			ShowResolvedBotInvite(strong, session->data().peer(peerId));
		}
	}).fail([=](const MTP::Error &error) {
		const auto strong = weak.get();
		if (strong && error.code() == 400) {
			strong->show(
				Ui::MakeInformBox(
					tr::lng_username_not_found(tr::now, lt_user, username)),
				Ui::LayerOption::CloseOther);
		}
	}).send();
	return Result::Handled;
}

} // namespace

void RegisterNewHandlers(Router &router) {
	for (const auto &path : { QString(), u"photo"_q, u"video"_q }) {
		router.add(
			u"post"_q,
			{ .path = path, .action = CodeBlock{ ShowPostStory } });
	}

	router.add(u"new"_q, {
		.path = u"group"_q,
		.action = CodeBlock{ ShowNewGroup },
	});

	router.add(u"new"_q, {
		.path = u"channel"_q,
		.action = CodeBlock{ ShowNewChannel },
	});

	router.add(u"new"_q, {
		.path = u"contact"_q,
		.action = CodeBlock{ ShowAddContact },
	});

	router.add(u"newbot"_q, {
		.path = QString(),
		.action = CodeBlock{ ShowNewBot },
	});

	router.add(u"botinvite"_q, {
		.path = QString(),
		.action = CodeBlock{ ShowBotInvite },
	});
}

} // namespace Core::DeepLinks
