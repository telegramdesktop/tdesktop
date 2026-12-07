/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_version_preview.h"

#include "api/api_common.h"
#include "apiwrap.h"
#include "base/platform/base_platform_info.h"
#include "boxes/about_box.h"
#include "core/application.h"
#include "data/data_chat_participant_status.h"
#include "data/data_peer_values.h"
#include "data/data_thread.h"
#include "history/view/history_view_link_preview.h"
#include "history/view/history_view_preview_tooltip.h"
#include "history/history.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/tooltip.h"
#include "ui/qt_object_factory.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_history_view_settings_preview.h"
#include "styles/style_menu_icons.h"

#include <QtCore/QSysInfo>
#include <QtGui/QClipboard>

#include <ksandbox.h>

namespace HistoryView {
namespace {

QStringList VersionDetails() {
	const auto platform = Platform::IsMac()
		? u"macOS"_q
		: Platform::IsWindows()
		? u"Windows"_q
		: QSysInfo::prettyProductName();
	auto parts = QStringList{
		currentVersionText(false),
		platform,
		QSysInfo::buildCpuArchitecture(),
	};
	if (Platform::IsMacStoreBuild()) {
		parts.push_back(u"Mac App Store"_q);
	} else if (Platform::IsWindowsStoreBuild()) {
		parts.push_back(u"Microsoft Store"_q);
	} else if (KSandbox::isFlatpak()) {
		parts.push_back(u"Flatpak"_q);
	} else if (KSandbox::isSnap()) {
		parts.push_back(u"Snap"_q);
	}
	return parts;
}

class VersionRow final : public Ui::RpWidget {
public:
	VersionRow(
		QWidget *parent,
		Window::SessionController *controller,
		PreviewDestination destination,
		QMargins padding = {});

	Fn<void()> closePreview;

private:
	void send(int starsApproved);

	QString _description;
	const base::weak_ptr<Window::SessionController> _controller;
	const base::weak_ptr<Data::Thread> _thread;
	const MsgId _rootId;
	SendPaymentHelper _payment;
	bool _sent = false;

};

VersionRow::VersionRow(
	QWidget *parent,
	Window::SessionController *controller,
	PreviewDestination destination,
	QMargins padding)
: RpWidget(parent)
, _controller(base::make_weak(controller))
, _thread(base::make_weak(destination.thread))
, _rootId(destination.repliesRootId) {
	const auto name = u"Telegram Desktop"_q;
	const auto parts = VersionDetails();
	const auto details = parts.join(u" \u00B7 "_q);
	_description = name
		+ u' '
		+ parts.join(u' ').replace(u" \u00B7 "_q, u" "_q);
	const auto title = Ui::CreateChild<Ui::FlatLabel>(
		this,
		name,
		st::historySettingsPreviewTitle);
	const auto version = Ui::CreateChild<Ui::FlatLabel>(this, details);
	const auto button = [&](const style::icon &icon, QString name) {
		const auto result = Ui::CreateChild<Ui::IconButton>(
			this,
			st::historyVersionPreviewButton);
		result->setIconOverride(&icon, &icon);
		result->setAccessibleName(name);
		Ui::InstallTooltip(result, [=] { return name; });
		return result;
	};
	const auto copy = button(
		st::menuIconCopy,
		tr::lng_mediaview_copy(tr::now));
	copy->setClickedCallback([=] {
		QGuiApplication::clipboard()->setText(_description);
		closePreview();
	});
	const auto send = button(st::menuIconSend, tr::lng_send_button(tr::now));
	send->setClickedCallback([=] { this->send(0); });
	auto allowed = _thread
		? Data::CanSendTextsValue(_thread.get())
		: rpl::single(false) | rpl::type_erased;
	std::move(allowed) | rpl::on_next([=](bool canSend) {
		send->setDisabled(!canSend);
		send->setPointerCursor(canSend);
		send->setIconColorOverride(canSend
			? std::nullopt
			: std::optional<QColor>(st::windowSubTextFg->c));
	}, lifetime());
	const auto inset = st::historySettingsPreviewInset;
	const auto gap = st::historySettingsPreviewActionsGap;
	const auto left = inset + st::historySettingsPreviewTitleOffset;
	const auto reserved = left + gap + copy->width() + send->width() + inset;
	const auto limit = st::historySettingsPreviewMaxWidth;
	const auto column = std::clamp(
		std::max(title->textMaxWidth(), version->textMaxWidth()),
		limit - reserved,
		limit);
	title->resizeToWidth(column);
	version->resizeToWidth(column);
	const auto textHeight = title->height() + gap + version->height();
	const auto extraBelow = padding.bottom() - padding.top();
	setFixedSize(
		column + reserved,
		std::max(textHeight, copy->height() + std::abs(extraBelow)));
	const auto textTop = (height() - textHeight) / 2;
	title->moveToLeft(left, textTop);
	version->moveToLeft(left, textTop + title->height() + gap);
	const auto freeHeight = height() + extraBelow - copy->height();
	const auto buttonTop = (freeHeight + 1) / 2;
	copy->moveToRight(inset + send->width(), buttonTop);
	send->moveToRight(inset, buttonTop);
}

void VersionRow::send(int starsApproved) {
	const auto controller = _controller.get();
	const auto thread = _thread.get();
	if (_sent || !controller || !thread || !Data::CanSendTexts(thread)) {
		return;
	}
	auto action = Api::SendAction(thread);
	action.clearDraft = false;
	action.replyTo.monoforumPeerId = thread->monoforumPeerId();
	if (_rootId) {
		action.replyTo.topicRootId = _rootId;
		action.replyTo.messageId = { thread->peer()->id, _rootId };
	}
	action.options.starsApproved = starsApproved;
	auto message = Api::MessageToSend(std::move(action));
	message.textWithTags.text = _description;
	const auto request = SendingErrorRequest{
		.topicRootId = message.action.replyTo.topicRootId,
		.text = &message.textWithTags,
		.messagesCount = 1,
	};
	if (const auto error = GetErrorForSending(thread->peer(), request)) {
		Data::ShowSendErrorToast(controller, thread->peer(), error);
		return;
	}
	const auto checked = _payment.check(
		controller,
		thread->peer(),
		message.action.options,
		1,
		crl::guard(this, [=](int approved) { send(approved); }));
	if (!checked) {
		return;
	}
	_sent = true;
	thread->peer()->session().api().sendMessage(std::move(message));
	closePreview();
}

bool ShowBox(Window::SessionController *controller, PreviewDestination to) {
	const auto window = controller
		? &controller->window()
		: Core::App().activePrimaryWindow();
	if (!window) {
		return false;
	}
	window->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_settings_version_info());
		const auto row = box->addRow(
			object_ptr<VersionRow>(box, controller, to));
		row->closePreview = [=] { box->closeBox(); };
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	}));
	return true;
}

} // namespace

void LinkPreview::showVersion(
		not_null<QWidget*> source,
		not_null<Ui::ElasticScroll*> scroll,
		not_null<Window::SessionController*> controller,
		PreviewDestination destination,
		QPoint globalPoint) {
	if (suppressRepeat(Version())) {
		return;
	}
	const auto point = scroll->mapFromGlobal(globalPoint);
	const auto row = Ui::CreateChild<VersionRow>(
		scroll,
		controller,
		destination,
		PreviewTooltip::Style().padding);
	const auto tooltip = Ui::CreateChild<PreviewTooltip>(
		scroll,
		row,
		crl::guard(source, [=, this] { remember(Version()); }));
	const auto gap = st::historySettingsPreviewAnchorGap;
	const auto anchor = QRect(point - QPoint(0, gap), QSize(1, gap * 2));
	if (!scroll->rect().contains(point)
		|| !tooltip->setAnchor(anchor)
		|| tooltip->width() > scroll->width()) {
		delete tooltip;
		ShowBox(controller, destination);
		return;
	}
	row->closePreview = crl::guard(source, [=, this] {
		tooltip->setShownAnimated(false);
		_changedAt = 0;
	});
	showTooltip(source, tooltip, Version());
}

bool ShowVersionBox(Window::SessionController *controller) {
	return ShowBox(controller, {});
}

} // namespace HistoryView
