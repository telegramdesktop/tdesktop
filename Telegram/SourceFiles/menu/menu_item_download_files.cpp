/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "menu/menu_item_download_files.h"

#include "base/flat_set.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/file_utilities.h"
#include "data/data_document.h"
#include "data/data_download_manager.h"
#include "data/data_file_origin.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
// HistoryView::SelectedItem.
#include "history/view/history_view_list_widget.h"
#include "history/history_inner_widget.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "storage/storage_account.h"
#include "ui/toast/toast.h"
#include "ui/widgets/popup_menu.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"

namespace Menu {
namespace {

using Documents = std::vector<std::pair<not_null<DocumentData*>, FullMsgId>>;
using Photos = std::vector<std::pair<not_null<PhotoData*>, FullMsgId>>;

template <typename List>
[[nodiscard]] bool OriginsAvailable(const List &list) {
	for (const auto &[media, itemId] : list) {
		const auto item = media->owner().message(itemId);
		if (!item
			|| !item->computeUnavailableReason().isEmpty()
			|| !item->allowsMediaDownloadControls()) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] bool Collected(
		HistoryItem *item,
		Documents &documents,
		Photos &photos) {
	if (!item || !item->computeUnavailableReason().isEmpty()) {
		return false;
	} else if (!item->allowsMediaDownloadControls()) {
		return true;
	} else if (const auto media = item->media()) {
		if (const auto photo = media->photo()) {
			photos.emplace_back(photo, item->fullId());
			return true;
		} else if (const auto document = media->document()) {
			if (!document->isNull() && !document->forbidsFileSave()) {
				documents.emplace_back(document, item->fullId());
			}
			return true;
		}
	}
	return false;
}

[[nodiscard]] QString ResolveFolderPath(
		not_null<Main::Session*> session,
		const QString &folderPath) {
	const auto downloadPath = folderPath.isEmpty()
		? Core::App().settings().downloadPath()
		: folderPath;
	return downloadPath.isEmpty()
		? File::DefaultDownloadPath(session)
		: (downloadPath == FileDialog::Tmp())
		? session->local().tempDirectory()
		: downloadPath;
}

void TrackLoading(
		not_null<DocumentData*> document,
		FullMsgId origin) {
	if (document->loading()
		&& !document->loadingFilePath().isEmpty()) {
		if (const auto item = document->owner().message(origin)) {
			Core::App().downloadManager().addLoading({
				.item = item,
				.document = document,
			});
		}
	}
}

void AddAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<Window::SessionController*> controller,
		Documents &&documents,
		Photos &&photos,
		Fn<void()> callback) {
	const auto text = documents.empty()
		? tr::lng_context_save_images_selected(tr::now)
		: tr::lng_context_save_documents_selected(tr::now);
	const auto icon = documents.empty()
		? &st::menuIconSaveImage
		: &st::menuIconDownload;
	const auto shouldShowToast = documents.empty();

	const auto weak = base::make_weak(controller);
	const auto saveImages = [=](const QString &folderPath) {
		const auto controller = weak.get();
		if (!controller) {
			return;
		}
		const auto session = &controller->session();
		const auto path = ResolveFolderPath(session, folderPath);
		if (path.isEmpty()) {
			return;
		}
		QDir().mkpath(path);

		const auto showToast = !shouldShowToast
			? Fn<void(const QString &)>(nullptr)
			: [=](const QString &lastPath) {
				const auto controller = weak.get();
				if (!controller) {
					return;
				}
				const auto filter = [lastPath](const auto ...) {
					File::ShowInFolder(lastPath);
					return false;
				};
				controller->showToast({
					.text = (photos.size() > 1
							? tr::lng_mediaview_saved_images_to
							: tr::lng_mediaview_saved_to)(
						tr::now,
						lt_downloads,
						tr::link(
							tr::lng_mediaview_downloads(tr::now),
							"internal:show_saved_message"),
						tr::marked),
					.filter = filter,
					.iconLottie = u"toast/save_to_gallery"_q,
					.iconLottieSize = st::toastLottieIconSize,
					.st = &st::defaultToast,
				});
			};

		auto views = std::vector<std::shared_ptr<Data::PhotoMedia>>();
		auto dates = std::vector<TimeId>();
		for (const auto &[photo, fullId] : photos) {
			if (const auto view = photo->createMediaView()) {
				view->wanted(Data::PhotoSize::Large, fullId);
				views.push_back(view);
				const auto photoDate = photo->date();
				const auto item = session->data().message(fullId);
				dates.push_back(photoDate
					? photoDate
					: (item ? item->date() : TimeId(0)));
			}
		}

		const auto finalCheck = [=] {
			for (const auto &[photo, _] : photos) {
				if (photo->loading()) {
					return false;
				}
			}
			return true;
		};

		const auto saveToFiles = [=] {
			const auto fullPath = [&](int i) {
				return filedialogDefaultName(
					u"photo_"_q + QString::number(i),
					u".jpg"_q,
					path);
			};
			auto lastPath = QString();
			auto allSaved = true;
			for (auto i = 0; i < views.size(); i++) {
				lastPath = fullPath(i + 1);
				if (!views[i]->saveToFile(lastPath)) {
					allSaved = false;
				} else if (dates[i] > 0) {
					auto f = QFile(lastPath);
					if (f.open(QIODevice::ReadWrite)) {
						const auto when = base::unixtime::parse(dates[i]);
						f.setFileTime(
							when,
							QFileDevice::FileModificationTime);
						f.setFileTime(
							when,
							QFileDevice::FileAccessTime);
					}
				}
			}
			if (showToast && allSaved) {
				showToast(lastPath);
			}
		};

		if (finalCheck()) {
			saveToFiles();
		} else {
			auto lifetime = std::make_shared<rpl::lifetime>();
			session->downloaderTaskFinished(
			) | rpl::on_next([=]() mutable {
				if (finalCheck()) {
					saveToFiles();
					base::take(lifetime)->destroy();
				}
			}, *lifetime);
		}
	};
	const auto saveDocuments = [=](const QString &folderPath) {
		const auto controller = weak.get();
		if (!controller) {
			return;
		}
		const auto session = &controller->session();
		const auto targetPath = ResolveFolderPath(session, folderPath);
		if (targetPath.isEmpty()) {
			return;
		}
		QDir().mkpath(targetPath);

		const auto nameKey = [](const QString &path) {
			return QFileInfo(path).fileName().normalized(
				QString::NormalizationForm_C).toCaseFolded();
		};
		const auto directory = QDir(targetPath);
		auto usedNames = base::flat_set<QString>();
		for (const auto &[document, origin] : documents) {
			const auto path = document->loadingFilePath();
			if (!path.isEmpty()
				&& QFileInfo(path).absoluteDir() == directory) {
				usedNames.emplace(nameKey(path));
			}
		}
		auto savedDocuments = base::flat_set<not_null<DocumentData*>>();
		for (const auto &[document, origin] : documents) {
			if (!savedDocuments.emplace(document).second
				|| document->isNull()
				|| document->forbidsFileSave()) {
				continue;
			}
			const auto already = document->filepath(true);
			if (!already.isEmpty()
				&& QFileInfo(already).absoluteDir() == directory) {
				continue;
			}
			const auto loading = document->loadingFilePath();
			if (!loading.isEmpty()
				&& QFileInfo(loading).absoluteDir() == directory) {
				document->save(origin, loading);
				TrackLoading(document, origin);
				continue;
			}
			auto path = DocumentFileNameForSave(
				document,
				false,
				QString(),
				directory);
			if (path.isEmpty()) {
				continue;
			}
			if (usedNames.contains(nameKey(path))) {
				const auto info = QFileInfo(path);
				const auto suffix = info.suffix();
				const auto extension = suffix.isEmpty()
					? QString()
					: ('.' + suffix);
				const auto prefix = path.chopped(extension.size());
				for (auto i = 2;; ++i) {
					path = prefix + u" (%1)"_q.arg(i) + extension;
					if (!usedNames.contains(nameKey(path))
						&& !QFileInfo::exists(path)) {
						break;
					}
				}
			}
			usedNames.emplace(nameKey(path));
			document->save(origin, path);
			TrackLoading(document, origin);
		}
	};

	menu->addAction(text, [=] {
		const auto save = [=](const QString &folderPath) {
			const auto controller = weak.get();
			if (!controller
				|| !OriginsAvailable(documents)
				|| !OriginsAvailable(photos)) {
				return;
			}
			if (!photos.empty()) {
				saveImages(folderPath);
			}
			if (!documents.empty()) {
				saveDocuments(folderPath);
			}
			if (callback) {
				callback();
			}
		};
		const auto controller = weak.get();
		if (!controller
			|| !OriginsAvailable(documents)
			|| !OriginsAvailable(photos)) {
			return;
		}
		if (Core::App().settings().askDownloadPath()) {
			const auto initialPath = [] {
				const auto path = Core::App().settings().downloadPath();
				if (!path.isEmpty() && path != FileDialog::Tmp()) {
					return path.left(path.size()
						- (path.endsWith('/') ? 1 : 0));
				}
				return QString();
			}();
			const auto handleFolder = [=](const QString &result) {
				if (!result.isEmpty()) {
					const auto folderPath = result.endsWith('/')
						? result
						: (result + '/');
					save(folderPath);
				}
			};
			FileDialog::GetFolder(
				controller->window().widget().get(),
				tr::lng_download_path_choose(tr::now),
				initialPath,
				crl::guard(&controller->session(), handleFolder));
		} else {
			save(QString());
		}
	}, icon);
}

} // namespace

void AddDownloadFilesAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<Window::SessionController*> window,
		const std::vector<HistoryView::SelectedItem> &selectedItems,
		not_null<HistoryView::ListWidget*> list) {
	if (selectedItems.empty()) {
		return;
	}
	auto docs = Documents();
	auto photos = Photos();
	for (const auto &selectedItem : selectedItems) {
		const auto &id = selectedItem.msgId;
		const auto item = window->session().data().message(id);

		if (!Collected(item, docs, photos)) {
			return;
		}
	}
	if (docs.empty() && photos.empty()) {
		return;
	}
	const auto done = [weak = base::make_weak(list)] {
		if (const auto strong = weak.get()) {
			strong->cancelSelection();
		}
	};
	AddAction(menu, window, std::move(docs), std::move(photos), done);
}

void AddDownloadFilesAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<Window::SessionController*> window,
		const std::vector<not_null<HistoryItem*>> &items,
		Fn<void()> clearSelection) {
	if (items.empty()) {
		return;
	}
	auto docs = Documents();
	auto photos = Photos();
	for (const auto &item : items) {
		if (!Collected(item, docs, photos)) {
			return;
		}
	}
	if (docs.empty() && photos.empty()) {
		return;
	}
	AddAction(
		menu,
		window,
		std::move(docs),
		std::move(photos),
		std::move(clearSelection));
}

void AddDownloadFilesAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<Window::SessionController*> window,
		const std::vector<not_null<HistoryItem*>> &items,
		not_null<HistoryInner*> list) {
	const auto done = [weak = base::make_weak(list)] {
		if (const auto strong = weak.get()) {
			strong->clearSelected();
		}
	};
	AddDownloadFilesAction(menu, window, items, done);
}

} // namespace Menu
