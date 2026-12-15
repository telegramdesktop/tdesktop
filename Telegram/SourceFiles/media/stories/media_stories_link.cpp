/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "media/stories/media_stories_link.h"

#include "core/application.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/controls/userpic_button.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include "styles/style_api_chat_invite.h"
#include "styles/style_layers.h"
#include "styles/style_media_stories.h"

namespace Media::Stories {
namespace {

void ConfirmLinkViewBox(
		not_null<Ui::GenericBox*> box,
		not_null<PeerData*> viewer,
		not_null<PeerData*> author,
		Fn<void()> view) {
	box->setNoContentMargin(true);
	box->setWidth(st::boxWideWidth);

	const auto content = box->verticalLayout();
	Ui::AddSkip(content, st::confirmInvitePhotoTop);
	const auto userpic = box->addRow(
		object_ptr<Ui::UserpicButton>(box, viewer, st::storiesLinkUserpic),
		style::al_top);
	userpic->setAttribute(Qt::WA_TransparentForMouseEvents);

	Ui::AddSkip(content);
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_stories_link_view_as(
				lt_account,
				rpl::single(viewer->name())),
			st::storiesLinkTitle),
		style::al_top);
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_stories_link_view_about(
				lt_author,
				rpl::single(author->name())),
			st::storiesLinkAbout),
		st::confirmInviteAboutPadding,
		style::al_top);

	Ui::ConfirmBox(box, {
		.confirmed = [=](Fn<void()> close) { close(); view(); },
		.confirmText = tr::lng_view_button_story(),
	});
}

} // namespace

void ConfirmLinkView(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> author,
		Fn<void()> view) {
	if (Core::App().passcodeLocked()) {
		return;
	}
	controller->show(Box(
		ConfirmLinkViewBox,
		controller->session().user(),
		author,
		crl::guard(controller, std::move(view))));
}

} // namespace Media::Stories
