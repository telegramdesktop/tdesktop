/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_document_resolver.h"

#include "base/platform/base_platform_info.h"
#include "chat_helpers/compose/compose_show.h"
#include "chat_helpers/ttl_media_layer_widget.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "core/core_settings.h"
#include "core/mime_type.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_click_handler.h"
#include "data/data_session.h"
#include "history/view/media/history_view_gif.h"
#include "history/history.h"
#include "history/history_item.h"
#include "iv/iv_instance.h"
#include "lang/lang_keys.h"
#include "media/player/media_player_instance.h"
#include "platform/platform_file_utilities.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/chat_theme.h"
#include "ui/widgets/checkbox.h"
#include "ui/wrap/slide_wrap.h"
#include "window/window_session_controller.h"

#include "styles/style_calls.h" // groupCallBoxLabel
#include "styles/style_layers.h"

#include <QtCore/QBuffer>
#include <QtCore/QMimeType>
#include <QtCore/QMimeDatabase>

namespace Data {
namespace {

void ConfirmDontWarnBox(
		not_null<Ui::GenericBox*> box,
		rpl::producer<TextWithEntities> &&text,
		rpl::producer<QString> &&check,
		rpl::producer<QString> &&confirm,
		Fn<void(bool)> callback,
		bool dark) {
	const auto &labelSt = dark ? st::groupCallBoxLabel : st::boxLabel;
	if (!check) {
		Ui::ConfirmBox(box, {
			.text = std::move(text),
			.confirmed = [=] {
				box->closeBox();
				callback(false);
			},
			.confirmText = std::move(confirm),
			.labelStyle = &labelSt,
		});
		return;
	}
	auto checkbox = object_ptr<Ui::Checkbox>(
		box.get(),
		std::move(check),
		false,
		dark ? st::groupCallCheckbox : st::defaultBoxCheckbox);
	const auto weak = base::make_weak(checkbox.data());
	auto confirmed = crl::guard(weak, [=, callback = std::move(callback)] {
		const auto checked = weak->checked();
		box->closeBox();
		callback(checked);
	});
	Ui::ConfirmBox(box, {
		.text = std::move(text),
		.confirmed = std::move(confirmed),
		.confirmText = std::move(confirm),
		.labelStyle = &labelSt,
	});
	auto padding = st::boxPadding;
	padding.setTop(padding.bottom());
	box->addRow(std::move(checkbox), std::move(padding));
	box->addRow(object_ptr<Ui::SlideWrap<Ui::FlatLabel>>(
		box,
		object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_launch_dont_ask_settings(),
			labelSt)
	))->toggleOn(weak->checkedValue());
}

} // namespace

void LaunchWithWarning(
		std::shared_ptr<ChatHelpers::Show> show,
		const QString &name,
		HistoryItem *item,
		Fn<void()> launched,
		bool dark) {
	const auto type = Core::DetectLaunchType(name);
	const auto nameType = type.nameType;
	const auto extension = type.extension;

	auto &app = Core::App();
	auto &settings = app.settings();
	const auto isIpReveal = type.ipRevealing && settings.ipRevealWarning();
	const auto warn = LauncherWouldWarn(settings, type, item);
	if (extension.isEmpty()) {
		// If you launch a file without extension, like "test", in case
		// there is an executable file with the same name in this folder,
		// like "test.bat", the executable file will be launched.
		//
		// Now we always force an Open With dialog box for such files.
		//
		// Let's force it for all platforms for files without extension.
		crl::on_main([=] {
			if (launched) {
				launched();
			}
			Platform::File::UnsafeShowOpenWith(name);
		});
		return;
	} else if (!warn) {
		if (launched) {
			launched();
		}
		File::Launch(name);
		return;
	}
	const auto callback = [=, &app, &settings](bool checked) {
		if (checked) {
			if (isIpReveal) {
				settings.setIpRevealWarning(false);
			} else {
				auto copy = settings.noWarningExtensions();
				copy.emplace(extension);
				settings.setNoWarningExtensions(std::move(copy));
			}
			app.saveSettingsDelayed();
		}
		if (launched) {
			launched();
		}
		File::Launch(name);
	};
	auto text = isIpReveal
		? tr::lng_launch_svg_warning(tr::marked)
		: ((nameType == Core::NameType::Executable)
			? tr::lng_launch_exe_warning
			: tr::lng_launch_other_warning)(
				lt_extension,
				rpl::single(tr::bold('.' + extension)),
				tr::marked);
	const auto canRemember = isIpReveal || !type.byContent;
	auto check = !canRemember
		? rpl::producer<QString>()
		: isIpReveal
		? tr::lng_launch_exe_dont_ask()
		: tr::lng_launch_dont_ask();
	auto confirm = ((nameType == Core::NameType::Executable)
		? tr::lng_launch_exe_sure
		: tr::lng_launch_other_sure)();
	show->activate();
	show->showBox(Box(
		ConfirmDontWarnBox,
		std::move(text),
		std::move(check),
		std::move(confirm),
		callback,
		dark));
}

ImageOpenCheck CheckImageOpenInApp(
		not_null<DocumentData*> document,
		const std::shared_ptr<DocumentMedia> &media) {
	auto result = ImageOpenCheck();
	if (document->size >= Images::kReadBytesLimit) {
		result.sizeOverLimit = true;
		return result;
	}
	const auto &location = document->location(true);
	const auto mime = u"image/"_q;
	if (!location.isEmpty() && location.accessEnable()) {
		result.accessGuard.emplace(gsl::finally(Fn<void()>(
			[location = Core::FileLocation(location)] {
				location.accessDisable();
			})));
		const auto path = location.name();
		result.source = ImageOpenSource::Location;
		result.mime = Core::MimeTypeForFile(QFileInfo(path)).name();
		if (result.mime.startsWith(mime)) {
			result.readable = !Images::DetectFormat(path).isEmpty();
			result.openInApp = result.readable;
		}
		if (!result.openInApp) {
			result.accessGuard.reset();
		}
	} else if (document->mimeString().startsWith(mime)
		&& !media->bytes().isEmpty()) {
		auto bytes = media->bytes();
		auto buffer = QBuffer(&bytes);
		result.source = ImageOpenSource::Bytes;
		result.mime = document->mimeString();
		result.readable = !Images::DetectFormat(&buffer).isEmpty();
		result.openInApp = result.readable;
	}
	return result;
}

bool LauncherWouldWarn(
		const Core::Settings &settings,
		const Core::LaunchType &type,
		HistoryItem *item) {
	const auto peer = item ? item->history()->peer.get() : nullptr;
	if (peer && peer->isBroadcast() && peer->isVerified()) {
		return false;
	}
	return (type.ipRevealing && settings.ipRevealWarning())
		|| ((type.nameType == Core::NameType::Executable
			|| type.nameType == Core::NameType::Unknown)
			&& (type.byContent
				|| !settings.noWarningExtensions().contains(type.extension)));
}

base::binary_guard ReadBackgroundImageAsync(
		not_null<Data::DocumentMedia*> media,
		FnMut<QImage(QImage)> postprocess,
		FnMut<void(QImage&&)> done) {
	auto result = base::binary_guard();
	const auto gzipSvg = media->owner()->isPatternWallPaperSVG();
	crl::async([
		gzipSvg,
		bytes = media->bytes(),
		path = media->owner()->filepath(),
		postprocess = std::move(postprocess),
		guard = result.make_guard(),
		callback = std::move(done)
	]() mutable {
		auto image = Ui::ReadBackgroundImage(path, bytes, gzipSvg).image;
		if (image.isNull()) {
			image = QImage(1, 1, QImage::Format_ARGB32_Premultiplied);
			image.fill(Qt::black);
		}
		if (postprocess) {
			image = postprocess(std::move(image));
		}
		crl::on_main(std::move(guard), [
			image = std::move(image),
			callback = std::move(callback)
		]() mutable {
			callback(std::move(image));
		});
	});
	return result;
}

void ResolveDocument(
		Window::SessionController *controller,
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<DocumentData*> document,
		HistoryItem *item,
		MsgId topicRootId,
		PeerId monoforumPeerId,
		bool showDrawButton,
		Fn<void()> opened,
		bool dark) {
	if (document->isNull()) {
		return;
	}
	const auto msgId = item ? item->fullId() : FullMsgId();

	const auto showDocument = [&] {
		if (controller) {
			controller->openDocument(
				document,
				true,
				{ msgId, topicRootId, monoforumPeerId, showDrawButton });
		}
	};

	const auto media = document->createMediaView();
	const auto &location = document->location(true);
	if (document->isTheme() && media->loaded(true)) {
		showDocument();
		location.accessDisable();
	} else if (media->canBePlayed()) {
		if (document->isAudioFile()
			|| document->isVoiceMessage()
			|| document->isVideoMessage()) {
			::Media::Player::instance()->playPause(
				{ document, msgId },
				::Media::Player::PlaylistContext{
					topicRootId,
					monoforumPeerId,
				});
			if (controller
				&& item
				&& item->media()
				&& item->media()->ttlSeconds()) {
				ChatHelpers::ShowTTLMediaLayerWidget(controller, item);
			}
		} else {
			showDocument();
		}
	} else {
		document->saveFromDataSilent();
		const auto image = CheckImageOpenInApp(
			document,
			media);
		if (image.openInApp) {
			showDocument();
			return;
		}
		const auto path = document->filepath(true);
		if (!path.isEmpty()) {
			auto context = QVariant();
			if (item) {
				auto clickHandlerContext = ClickHandlerContext();
				clickHandlerContext.itemId = item->fullId();
				if (controller) {
					clickHandlerContext.sessionWindow = controller;
					clickHandlerContext.show = controller->uiShow();
				}
				context = QVariant::fromValue(clickHandlerContext);
			}
			if (!Core::App().iv().showMarkdown(path, context)) {
				LaunchWithWarning(
					std::move(show),
					path,
					item,
					std::move(opened),
					dark);
			} else if (opened) {
				opened();
			}
		} else if (document->status == FileReady
			|| document->status == FileDownloadFailed) {
			DocumentSaveClickHandler::Save(
				item ? item->fullId() : Data::FileOrigin(),
				document);
		}
	}
}

} // namespace Data
